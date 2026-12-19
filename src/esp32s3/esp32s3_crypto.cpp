#include "esp32s3/esp32s3_crypto.h"
#include "crypto_prims.h"
#include <string.h>
#include <algorithm>

namespace {
typedef esp32s3_crypto::Registers Registers;

/* Internal register-map shadow keys for GDMA active descriptors & raw IRQ flags. */
const u32 S3_GDMA_DESC_BASE = 0xff840000u; /* +ch*8: RX head, +ch*8+4: TX head */
const u32 S3_AES_INT_RAW    = 0xff840100u;
const u32 S3_SHA_INT_RAW    = 0xff840104u;
const u32 S3_RSA_INT_RAW    = 0xff840108u;

u32 stored(const Registers &regs, u32 address, u32 initial = 0)
{
    Registers::const_iterator it = regs.find(address);
    return it == regs.end() ? initial : it->second;
}

u32 bswap32_word(u32 x)
{
    return ((x & 0xffu) << 24) | ((x & 0xff00u) << 8) | ((x >> 8) & 0xff00u) | ((x >> 24) & 0xffu);
}

bool gdma_find_channel(const Registers &regs, bool is_rx, unsigned peri_sel, unsigned &ch_out)
{
    const u32 peri_off = is_rx ? 0x48u : 0xa8u;
    const u32 head_off = is_rx ? 0u : 4u;
    /* Prefer a channel that has an active descriptor armed for this peripheral. */
    for (unsigned ch = 0; ch < 5u; ++ch) {
        const u32 cbase = 0x6003f000u + ch * 0xc0u;
        if ((stored(regs, cbase + peri_off, 0x3fu) & 0x3fu) == peri_sel &&
            stored(regs, S3_GDMA_DESC_BASE + ch * 8u + head_off, 0) != 0) {
            ch_out = ch;
            return true;
        }
    }
    for (unsigned ch = 0; ch < 5u; ++ch) {
        const u32 cbase = 0x6003f000u + ch * 0xc0u;
        if ((stored(regs, cbase + peri_off, 0x3fu) & 0x3fu) == peri_sel) {
            ch_out = ch;
            return true;
        }
    }
    return false;
}

bool gdma_read_stream(XtensaBus &bus, Registers &regs, Esp32s3Interrupts &irq,
                      unsigned ch, size_t needed, Bytes &out, std::string &diag)
{
    const u32 cbase = 0x6003f000u + ch * 0xc0u;
    u32 desc = stored(regs, S3_GDMA_DESC_BASE + ch * 8u + 4u, 0);
    if (!desc) {
        const u32 link = stored(regs, cbase + 0x80u, 0) & 0xfffffu;
        if (link) desc = 0x3fc00000u | link;
    }
    out.clear();
    out.reserve(needed);
    u32 last_desc = desc;
    unsigned nodes = 0;
    while (out.size() < needed && desc) {
        if (++nodes > 512u) {
            diag = "ESP32-S3 crypto GDMA TX descriptor chain cycles or exceeds 512 nodes";
            return false;
        }
        u32 dw0 = 0, buf = 0, next = 0;
        if (!bus.read(desc, 4, dw0, false) || !bus.read(desc + 4u, 4, buf, false) ||
            !bus.read(desc + 8u, 4, next, false)) {
            diag = "ESP32-S3 crypto GDMA TX descriptor read fault";
            return false;
        }
        const unsigned len = (dw0 >> 12) & 0xfffu;
        for (unsigned i = 0; i < len && out.size() < needed;) {
            const unsigned chunk = ((buf + i) & 3u) || (len - i < 4u) || (needed - out.size() < 4u) ? 1u : 4u;
            u32 word = 0;
            if (!bus.read(buf + i, chunk, word, false)) {
                diag = "ESP32-S3 crypto GDMA TX buffer read fault";
                return false;
            }
            for (unsigned b = 0; b < chunk; ++b) out += char((word >> (b * 8)) & 0xffu);
            i += chunk;
        }
        last_desc = desc;
        desc = (dw0 & 0x40000000u) ? 0u : next;
    }
    if (out.size() < needed) out.append(needed - out.size(), '\0');
    regs[S3_GDMA_DESC_BASE + ch * 8u + 4u] = desc;
    if (last_desc) regs[cbase + 0x88u] = last_desc;
    regs[cbase + 0x68u] |= 0x0bu; /* OUT_DONE | OUT_EOF | OUT_TOTAL_EOF */
    irq.set_source(71u + ch, (stored(regs, cbase + 0x68u) & stored(regs, cbase + 0x70u)) != 0);
    return true;
}

bool gdma_write_stream(XtensaBus &bus, Registers &regs, Esp32s3Interrupts &irq,
                       unsigned ch, const Bytes &data, std::string &diag)
{
    const u32 cbase = 0x6003f000u + ch * 0xc0u;
    u32 desc = stored(regs, S3_GDMA_DESC_BASE + ch * 8u, 0);
    if (!desc) {
        const u32 link = stored(regs, cbase + 0x20u, 0) & 0xfffffu;
        if (link) desc = 0x3fc00000u | link;
    }
    size_t offset = 0;
    u32 last_desc = desc;
    unsigned nodes = 0;
    while (offset < data.size() && desc) {
        if (++nodes > 512u) {
            diag = "ESP32-S3 crypto GDMA RX descriptor chain cycles or exceeds 512 nodes";
            return false;
        }
        u32 dw0 = 0, buf = 0, next = 0;
        if (!bus.read(desc, 4, dw0, false) || !bus.read(desc + 4u, 4, buf, false) ||
            !bus.read(desc + 8u, 4, next, false)) {
            diag = "ESP32-S3 crypto GDMA RX descriptor read fault";
            return false;
        }
        const unsigned size = dw0 & 0xfffu;
        const unsigned take = (unsigned)std::min<size_t>(size, data.size() - offset);
        for (unsigned i = 0; i < take;) {
            const unsigned chunk = ((buf + i) & 3u) || (take - i < 4u) ? 1u : 4u;
            u32 word = 0;
            for (unsigned b = 0; b < chunk; ++b)
                word |= u32(u8(data[offset + i + b])) << (b * 8);
            if (!bus.write(buf + i, chunk, word)) {
                diag = "ESP32-S3 crypto GDMA RX buffer write fault";
                return false;
            }
            i += chunk;
        }
        offset += take;
        const bool is_last = (offset >= data.size()) || (next == 0u);
        const u32 new_dw0 = (dw0 & 0x00000fffu) | ((take & 0xfffu) << 12) | (is_last ? 0x40000000u : 0u);
        if (!bus.write(desc, 4, new_dw0)) {
            diag = "ESP32-S3 crypto GDMA RX descriptor write fault";
            return false;
        }
        last_desc = desc;
        desc = is_last ? next : next;
        if (is_last) break;
    }
    regs[S3_GDMA_DESC_BASE + ch * 8u] = desc;
    if (last_desc) regs[cbase + 0x28u] = last_desc;
    regs[cbase + 0x08u] |= 0x03u; /* IN_DONE | IN_SUC_EOF */
    irq.set_source(66u + ch, (stored(regs, cbase + 0x08u) & stored(regs, cbase + 0x10u)) != 0);
    return true;
}

/* ===================================================================== AES */
bool aes_setup_cipher(const Registers &regs, Aes &aes, bool &encrypt, std::string &diag)
{
    const unsigned mode = stored(regs, 0x6003a040u, 0) & 7u;
    encrypt = (mode & 4u) == 0;
    const unsigned idx = mode & 3u;
    if (idx > 2u) {
        diag = "unsupported ESP32-S3 AES key length mode";
        return false;
    }
    const unsigned key_bytes = 16u + idx * 8u;
    u8 key_raw[32];
    for (unsigned i = 0; i < key_bytes / 4u; ++i)
        wr32le(key_raw + i * 4u, stored(regs, 0x6003a000u + i * 4u, 0));
    return aes.set_key(Bytes((const char *)key_raw, key_bytes));
}

bool aes_trigger(XtensaBus &bus, Registers &regs, Esp32s3Interrupts &irq, std::string &diag)
{
    Aes aes;
    bool encrypt = true;
    if (!aes_setup_cipher(regs, aes, encrypt, diag)) return false;

    if (!(stored(regs, 0x6003a090u, 0) & 1u)) {
        /* PIO single-block mode: synchronous completion, STATE remains IDLE (0). */
        u8 in[16], out[16];
        for (unsigned i = 0; i < 4u; ++i)
            wr32le(in + i * 4u, stored(regs, 0x6003a020u + i * 4u, 0));
        if (encrypt) aes.encrypt_block(in, out);
        else aes.decrypt_block(in, out);
        for (unsigned i = 0; i < 4u; ++i)
            regs[0x6003a030u + i * 4u] = rd32le(out + i * 4u);
        regs[0x6003a04cu] = 0u;
        return true;
    }

    /* GDMA block-stream mode (PERI_SEL == 6). */
    const unsigned blocks = stored(regs, 0x6003a098u, 0);
    const unsigned block_mode = stored(regs, 0x6003a094u, 0) & 7u;
    if (block_mode > 5u) {
        diag = "unsupported ESP32-S3 AES DMA block cipher mode";
        return false;
    }
    unsigned tx_ch = 0, rx_ch = 0;
    if (!gdma_find_channel(regs, false, 6u, tx_ch) || !gdma_find_channel(regs, true, 6u, rx_ch)) {
        diag = "ESP32-S3 AES DMA triggered without connected GDMA channels";
        return false;
    }

    const size_t total_bytes = size_t(blocks) * 16u;
    Bytes input;
    if (total_bytes > 0 && !gdma_read_stream(bus, regs, irq, tx_ch, total_bytes, input, diag))
        return false;

    u8 iv[16];
    for (unsigned i = 0; i < 4u; ++i)
        wr32le(iv + i * 4u, stored(regs, 0x6003a050u + i * 4u, 0));
    const bool inc128 = (stored(regs, 0x6003a09cu, 0) & 1u) != 0;

    Bytes output(total_bytes, '\0');
    for (unsigned b = 0; b < blocks; ++b) {
        const u8 *in_blk = (const u8 *)input.data() + size_t(b) * 16u;
        u8 *out_blk = (u8 *)&output[size_t(b) * 16u];
        u8 tmp[16], ks[16];
        switch (block_mode) {
        case 0: /* ECB */
            if (encrypt) aes.encrypt_block(in_blk, out_blk);
            else aes.decrypt_block(in_blk, out_blk);
            break;
        case 1: /* CBC */
            if (encrypt) {
                for (unsigned j = 0; j < 16u; ++j) tmp[j] = in_blk[j] ^ iv[j];
                aes.encrypt_block(tmp, out_blk);
                memcpy(iv, out_blk, 16);
            } else {
                aes.decrypt_block(in_blk, tmp);
                for (unsigned j = 0; j < 16u; ++j) out_blk[j] = tmp[j] ^ iv[j];
                memcpy(iv, in_blk, 16);
            }
            break;
        case 2: /* OFB */
            aes.encrypt_block(iv, ks);
            memcpy(iv, ks, 16);
            for (unsigned j = 0; j < 16u; ++j) out_blk[j] = in_blk[j] ^ ks[j];
            break;
        case 3: /* CTR */
            aes.encrypt_block(iv, ks);
            for (unsigned j = 0; j < 16u; ++j) out_blk[j] = in_blk[j] ^ ks[j];
            for (int k = 15; k >= (inc128 ? 0 : 12); --k) {
                if (++iv[k]) break;
            }
            break;
        case 4: /* CFB8 */
            for (unsigned j = 0; j < 16u; ++j) {
                aes.encrypt_block(iv, ks);
                const u8 in_byte = in_blk[j];
                const u8 out_byte = in_byte ^ ks[0];
                memmove(iv, iv + 1, 15);
                iv[15] = encrypt ? out_byte : in_byte;
                out_blk[j] = out_byte;
            }
            break;
        case 5: /* CFB128 */
            aes.encrypt_block(iv, ks);
            for (unsigned j = 0; j < 16u; ++j) out_blk[j] = in_blk[j] ^ ks[j];
            memcpy(iv, encrypt ? out_blk : in_blk, 16);
            break;
        }
    }

    for (unsigned i = 0; i < 4u; ++i)
        regs[0x6003a050u + i * 4u] = rd32le(iv + i * 4u);

    if (total_bytes > 0 && !gdma_write_stream(bus, regs, irq, rx_ch, output, diag))
        return false;

    regs[0x6003a04cu] = 2u; /* ESP_AES_STATE_DONE */
    regs[S3_AES_INT_RAW] = 1u;
    irq.set_source(77u, (stored(regs, S3_AES_INT_RAW) & stored(regs, 0x6003a0b0u)) != 0);
    return true;
}

/* ===================================================================== SHA */
void sha_load_iv32(unsigned mode, u32 state[8])
{
    static const u32 iv[3][8] = {
        {0x67452301u, 0xefcdab89u, 0x98badcfeu, 0x10325476u, 0xc3d2e1f0u, 0, 0, 0},
        {0xc1059ed8u, 0x367cd507u, 0x3070dd17u, 0xf70e5939u, 0xffc00b31u, 0x68581511u, 0x64f98fa7u, 0xbefa4fa4u},
        {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au, 0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u}
    };
    memcpy(state, iv[mode], 8 * sizeof(u32));
}

void sha_load_iv64(unsigned mode, u64 state[8])
{
    static const u64 iv384[8] = {
        0xcbbb9d5dc1059ed8ULL, 0x629a292a367cd507ULL, 0x9159015a3070dd17ULL, 0x152fecd8f70e5939ULL,
        0x67332667ffc00b31ULL, 0x8eb44a8768581511ULL, 0xdb0c2e0d64f98fa7ULL, 0x47b5481dbefa4fa4ULL
    };
    static const u64 iv512[8] = {
        0x6a09e667f3bcc908ULL, 0xbb67ae8584caa73bULL, 0x3c6ef372fe94f82bULL, 0xa54ff53a5f1d36f1ULL,
        0x510e527fade682d1ULL, 0x9b05688c2b3e6c1fULL, 0x1f83d9abfb41bd6bULL, 0x5be0cd19137e2179ULL
    };
    static const u64 iv512_224[8] = {
        0x8c3d37c819544da2ULL, 0x73e1996689dcd4d6ULL, 0x1dfab7ae32ff9c82ULL, 0x679dd514582f9fcfULL,
        0x0f6d2b697bd44da8ULL, 0x77e36f7304c48942ULL, 0x3f9d85a86a1d36c8ULL, 0x1112e6ad91d692a1ULL
    };
    static const u64 iv512_256[8] = {
        0x22312194fc2bf72cULL, 0x9f555fa3c84c64c2ULL, 0x2393b86b6f53b151ULL, 0x963877195940eabdULL,
        0x96283ee2a88effe3ULL, 0xbe5e1e2553863992ULL, 0x2b0199fc2c85b8aaULL, 0x0eb72ddc81c52ca2ULL
    };
    const u64 *src = mode == 3u ? iv384 : mode == 5u ? iv512_224 : mode == 6u ? iv512_256 : iv512;
    memcpy(state, src, 8 * sizeof(u64));
}

void sha_read_state64(const Registers &regs, u64 state[8])
{
    for (unsigned i = 0; i < 8u; ++i) {
        const u32 hi = bswap32_word(stored(regs, 0x6003b040u + i * 8u));
        const u32 lo = bswap32_word(stored(regs, 0x6003b044u + i * 8u));
        state[i] = (u64(hi) << 32) | u64(lo);
    }
}

void sha_write_state64(Registers &regs, const u64 state[8])
{
    for (unsigned i = 0; i < 8u; ++i) {
        regs[0x6003b040u + i * 8u] = bswap32_word(u32(state[i] >> 32));
        regs[0x6003b044u + i * 8u] = bswap32_word(u32(state[i]));
    }
}

void sha_pio_block(Registers &regs, bool first_block)
{
    const unsigned mode = stored(regs, 0x6003b000u, 0) & 7u;
    if (mode <= 2u) {
        const unsigned words = mode == 0u ? 5u : 8u;
        u32 state[8] = {0};
        if (first_block) sha_load_iv32(mode, state);
        else {
            for (unsigned i = 0; i < words; ++i)
                state[i] = bswap32_word(stored(regs, 0x6003b040u + i * 4u));
        }
        u8 block[64];
        for (unsigned i = 0; i < 16u; ++i)
            wr32le(block + i * 4u, stored(regs, 0x6003b080u + i * 4u));
        if (mode == 0u) sha1_compress(state, block);
        else sha256_compress(state, block);
        for (unsigned i = 0; i < words; ++i)
            regs[0x6003b040u + i * 4u] = bswap32_word(state[i]);
        return;
    }

    u64 state[8];
    if (first_block && mode == 7u) {
        /* SHA-512/t hardware IV generation from SHA_T_STRING_REG & SHA_T_LENGTH_REG. */
        sha_load_iv64(4u, state);
        for (unsigned i = 0; i < 8u; ++i) state[i] ^= 0xa5a5a5a5a5a5a5a5ULL;
        u8 init_blk[128];
        memset(init_blk, 0, sizeof(init_blk));
        memcpy(init_blk, "SHA-512/", 8);
        wr32be(init_blk + 8u, stored(regs, 0x6003b004u, 0));
        init_blk[127] = u8(stored(regs, 0x6003b008u, 0) & 0xffu);
        sha512_compress(state, init_blk);
        sha_write_state64(regs, state);
        return;
    }

    if (first_block) sha_load_iv64(mode, state);
    else sha_read_state64(regs, state);

    u8 block[128];
    for (unsigned i = 0; i < 32u; ++i)
        wr32le(block + i * 4u, stored(regs, 0x6003b080u + i * 4u));
    sha512_compress(state, block);
    sha_write_state64(regs, state);
}

bool sha_dma_blocks(XtensaBus &bus, Registers &regs, Esp32s3Interrupts &irq,
                    bool first_block, std::string &diag)
{
    const unsigned mode = stored(regs, 0x6003b000u, 0) & 7u;
    const unsigned num_blocks = stored(regs, 0x6003b00cu, 0);
    const unsigned block_bytes = mode <= 2u ? 64u : 128u;
    unsigned tx_ch = 0;
    if (!gdma_find_channel(regs, false, 7u, tx_ch)) {
        diag = "ESP32-S3 SHA DMA triggered without connected GDMA TX channel";
        return false;
    }

    const size_t total_bytes = size_t(num_blocks) * block_bytes;
    Bytes input;
    if (total_bytes > 0 && !gdma_read_stream(bus, regs, irq, tx_ch, total_bytes, input, diag))
        return false;

    if (mode <= 2u) {
        const unsigned words = mode == 0u ? 5u : 8u;
        u32 state[8] = {0};
        if (first_block) sha_load_iv32(mode, state);
        else {
            for (unsigned i = 0; i < words; ++i)
                state[i] = bswap32_word(stored(regs, 0x6003b040u + i * 4u));
        }
        for (unsigned b = 0; b < num_blocks; ++b) {
            const u8 *blk = (const u8 *)input.data() + size_t(b) * 64u;
            if (mode == 0u) sha1_compress(state, blk);
            else sha256_compress(state, blk);
        }
        for (unsigned i = 0; i < words; ++i)
            regs[0x6003b040u + i * 4u] = bswap32_word(state[i]);
    } else {
        u64 state[8];
        if (first_block) sha_load_iv64(mode, state);
        else sha_read_state64(regs, state);
        for (unsigned b = 0; b < num_blocks; ++b) {
            const u8 *blk = (const u8 *)input.data() + size_t(b) * 128u;
            sha512_compress(state, blk);
        }
        sha_write_state64(regs, state);
    }

    regs[S3_SHA_INT_RAW] = 1u;
    irq.set_source(78u, (stored(regs, S3_SHA_INT_RAW) & stored(regs, 0x6003b028u)) != 0);
    return true;
}

/* =============================================================== RSA / MPI */
void rsa_read_limbs(const Registers &regs, u32 base, unsigned n, u32 out[128])
{
    memset(out, 0, 128 * sizeof(u32));
    for (unsigned i = 0; i < n && i < 128u; ++i)
        out[i] = stored(regs, base + i * 4u, 0);
}

void rsa_write_limbs(Registers &regs, u32 base, unsigned n, const u32 in[128])
{
    for (unsigned i = 0; i < n && i < 128u; ++i)
        regs[base + i * 4u] = in[i];
}

void mont_mul(u32 out[128], const u32 a[128], const u32 b[128],
              const u32 m[128], u32 m_prime, unsigned n)
{
    u32 t[130];
    memset(t, 0, (n + 2u) * sizeof(u32));
    for (unsigned i = 0; i < n; ++i) {
        u64 carry = 0;
        for (unsigned j = 0; j < n; ++j) {
            const u64 sum = u64(t[j]) + u64(a[j]) * u64(b[i]) + carry;
            t[j] = u32(sum);
            carry = sum >> 32;
        }
        u64 sum = u64(t[n]) + carry;
        t[n] = u32(sum);
        t[n + 1] = u32(sum >> 32);

        const u32 q = u32(u64(t[0]) * u64(m_prime));
        carry = (u64(t[0]) + u64(q) * u64(m[0])) >> 32;
        for (unsigned j = 1u; j < n; ++j) {
            const u64 s = u64(t[j]) + u64(q) * u64(m[j]) + carry;
            t[j - 1u] = u32(s);
            carry = s >> 32;
        }
        sum = u64(t[n]) + carry;
        t[n - 1u] = u32(sum);
        t[n] = t[n + 1u] + u32(sum >> 32);
        t[n + 1u] = 0u;
    }

    bool ge = (t[n] != 0u);
    if (!ge) {
        /* Equal limbs still need reduction: the canonical residue is zero. */
        ge = true;
        for (int i = (int)n - 1; i >= 0; --i) {
            if (t[i] != m[i]) {
                ge = (t[i] > m[i]);
                break;
            }
        }
    }
    if (ge) {
        u64 borrow = 0;
        for (unsigned i = 0; i < n; ++i) {
            const u64 sub = u64(m[i]) + borrow;
            const u32 res = t[i] - u32(sub);
            borrow = (u64(t[i]) < sub) ? 1ull : 0ull;
            out[i] = res;
        }
    } else {
        memcpy(out, t, n * sizeof(u32));
    }
}

void rsa_modexp(Registers &regs)
{
    const unsigned n = (stored(regs, 0x6003c804u, 0) & 0x7fu) + 1u;
    const u32 m_prime = stored(regs, 0x6003c800u, 0);
    u32 m[128], rb[128], y[128], x[128], one[128];
    rsa_read_limbs(regs, 0x6003c000u, n, m);
    rsa_read_limbs(regs, 0x6003c200u, n, rb);
    rsa_read_limbs(regs, 0x6003c400u, n, y);
    rsa_read_limbs(regs, 0x6003c600u, n, x);
    memset(one, 0, sizeof(one));
    one[0] = 1u;

    int top_bit = -1;
    for (int i = (int)n * 32 - 1; i >= 0; --i) {
        if ((y[i >> 5] >> (i & 31)) & 1u) {
            top_bit = i;
            break;
        }
    }

    u32 z[128];
    memset(z, 0, sizeof(z));
    if (top_bit < 0) {
        z[0] = 1u;
        rsa_write_limbs(regs, 0x6003c200u, n, z);
        return;
    }

    u32 x_mont[128], acc[128];
    mont_mul(x_mont, x, rb, m, m_prime, n);
    mont_mul(acc, rb, one, m, m_prime, n);
    for (int bit = top_bit; bit >= 0; --bit) {
        if (bit != top_bit) mont_mul(acc, acc, acc, m, m_prime, n);
        if ((y[bit >> 5] >> (bit & 31)) & 1u)
            mont_mul(acc, acc, x_mont, m, m_prime, n);
    }
    mont_mul(z, acc, one, m, m_prime, n);
    rsa_write_limbs(regs, 0x6003c200u, n, z);
}

void rsa_mod_mult(Registers &regs)
{
    const unsigned n = (stored(regs, 0x6003c804u, 0) & 0x7fu) + 1u;
    const u32 m_prime = stored(regs, 0x6003c800u, 0);
    u32 m[128], rb[128], y[128], x[128], x_mont[128], z[128];
    rsa_read_limbs(regs, 0x6003c000u, n, m);
    rsa_read_limbs(regs, 0x6003c200u, n, rb);
    rsa_read_limbs(regs, 0x6003c400u, n, y);
    rsa_read_limbs(regs, 0x6003c600u, n, x);
    mont_mul(x_mont, x, rb, m, m_prime, n);
    mont_mul(z, y, x_mont, m, m_prime, n);
    rsa_write_limbs(regs, 0x6003c200u, n, z);
}

void rsa_mult(Registers &regs)
{
    const unsigned total = (stored(regs, 0x6003c804u, 0) & 0x7fu) + 1u;
    const unsigned half = total / 2u;
    u32 x[128], z_in[128], prod[128];
    rsa_read_limbs(regs, 0x6003c600u, half, x);
    rsa_read_limbs(regs, 0x6003c200u, total, z_in);
    memset(prod, 0, sizeof(prod));
    for (unsigned i = 0; i < half; ++i) {
        u64 carry = 0;
        const u64 xi = x[i];
        for (unsigned j = 0; j < half && i + j < 128u; ++j) {
            const u64 sum = u64(prod[i + j]) + xi * u64(z_in[half + j]) + carry;
            prod[i + j] = u32(sum);
            carry = sum >> 32;
        }
        if (i + half < 128u) prod[i + half] += u32(carry);
    }
    rsa_write_limbs(regs, 0x6003c200u, total, prod);
}
} // namespace

namespace esp32s3_crypto {

bool handles(u32 address)
{
    return (address >= 0x6003a000u && address < 0x6003a0c0u) ||
           (address >= 0x6003b000u && address < 0x6003b100u) ||
           (address >= 0x6003c000u && address <= 0x6003c830u);
}

bool read(const Registers &regs, u32 address, u32 &value)
{
    if (address >= 0x6003a000u && address < 0x6003a0c0u) {
        const u32 off = address - 0x6003a000u;
        if (off == 0x48u || off == 0xa8u || off == 0xacu || off == 0xb8u) {
            value = 0u;
            return true;
        }
        if (off == 0xb4u) {
            value = stored(regs, address, 0x20200623u);
            return true;
        }
        value = stored(regs, address, 0u);
        return true;
    }

    if (address >= 0x6003b000u && address < 0x6003b100u) {
        const u32 off = address - 0x6003b000u;
        if (off == 0x10u || off == 0x14u || off == 0x18u ||
            off == 0x1cu || off == 0x20u || off == 0x24u) {
            value = 0u; /* synchronous completion: BUSY = 0 */
            return true;
        }
        if (off == 0x2cu) {
            value = stored(regs, address, 0x20190402u);
            return true;
        }
        value = stored(regs, address, 0u);
        return true;
    }

    if (address >= 0x6003c000u && address <= 0x6003c830u) {
        if (address < 0x6003c800u) {
            value = stored(regs, address, 0u);
            return true;
        }
        const u32 off = address - 0x6003c800u;
        switch (off) {
        case 0x08u: value = 1u; return true; /* RSA_QUERY_CLEAN_REG: memory ready */
        case 0x0cu: case 0x10u: case 0x14u: case 0x1cu: value = 0u; return true;
        /* RSA_QUERY_INTERRUPT / RSA_IDLE: 0 busy, 1 idle. An operation is computed when it is
           started, so the accelerator is never busy; the interrupt is a separate flag
           (S3_RSA_INT_RAW, cleared through 0x81c) and clearing it leaves this at 1. */
        case 0x18u: value = 1u; return true;
        case 0x2cu: value = stored(regs, address, 1u) & 1u; return true;
        case 0x30u: value = stored(regs, address, 0x20190425u); return true;
        default: value = stored(regs, address, 0u); return true;
        }
    }

    return false;
}

bool write(XtensaBus &bus, Registers &regs, Esp32s3Interrupts &irq,
           u32 address, u32 value, std::string &diag)
{
    if (address >= 0x6003a000u && address < 0x6003a0c0u) {
        const u32 off = address - 0x6003a000u;
        if (off == 0x48u) {
            if (value & 1u) return aes_trigger(bus, regs, irq, diag);
            return true;
        }
        if (off == 0x4cu) return true;
        if (off == 0xacu) {
            if (value & 1u) regs[S3_AES_INT_RAW] = 0u;
            irq.set_source(77u, (stored(regs, S3_AES_INT_RAW) & stored(regs, 0x6003a0b0u)) != 0);
            return true;
        }
        if (off == 0xb0u) {
            regs[address] = value & 1u;
            irq.set_source(77u, (stored(regs, S3_AES_INT_RAW) & (value & 1u)) != 0);
            return true;
        }
        if (off == 0xb8u) {
            regs[0x6003a04cu] = 0u; /* DMA_EXIT returns AES_STATE to IDLE */
            return true;
        }
        regs[address] = value;
        return true;
    }

    if (address >= 0x6003b000u && address < 0x6003b100u) {
        const u32 off = address - 0x6003b000u;
        if (off == 0x10u || off == 0x14u) {
            if (value & 1u) sha_pio_block(regs, off == 0x10u);
            return true;
        }
        if (off == 0x18u) return true;
        if (off == 0x1cu || off == 0x20u) {
            if (value & 1u) return sha_dma_blocks(bus, regs, irq, off == 0x1cu, diag);
            return true;
        }
        if (off == 0x24u) {
            if (value & 1u) regs[S3_SHA_INT_RAW] = 0u;
            irq.set_source(78u, (stored(regs, S3_SHA_INT_RAW) & stored(regs, 0x6003b028u)) != 0);
            return true;
        }
        if (off == 0x28u) {
            regs[address] = value & 1u;
            irq.set_source(78u, (stored(regs, S3_SHA_INT_RAW) & (value & 1u)) != 0);
            return true;
        }
        regs[address] = value;
        return true;
    }

    if (address >= 0x6003c000u && address <= 0x6003c830u) {
        if (address < 0x6003c800u) {
            regs[address] = value;
            return true;
        }
        const u32 off = address - 0x6003c800u;
        switch (off) {
        case 0x08u: case 0x18u:
            return true;
        case 0x0cu:
            if (value & 1u) {
                rsa_modexp(regs);
                regs[S3_RSA_INT_RAW] = 1u;
                irq.set_source(76u, (stored(regs, 0x6003c82cu, 1u) & 1u) != 0);
            }
            return true;
        case 0x10u:
            if (value & 1u) {
                rsa_mod_mult(regs);
                regs[S3_RSA_INT_RAW] = 1u;
                irq.set_source(76u, (stored(regs, 0x6003c82cu, 1u) & 1u) != 0);
            }
            return true;
        case 0x14u:
            if (value & 1u) {
                rsa_mult(regs);
                regs[S3_RSA_INT_RAW] = 1u;
                irq.set_source(76u, (stored(regs, 0x6003c82cu, 1u) & 1u) != 0);
            }
            return true;
        case 0x1cu:
            if (value & 1u) regs[S3_RSA_INT_RAW] = 0u;
            irq.set_source(76u, (stored(regs, S3_RSA_INT_RAW) & stored(regs, 0x6003c82cu, 1u) & 1u) != 0);
            return true;
        case 0x2cu:
            regs[address] = value & 1u;
            irq.set_source(76u, (stored(regs, S3_RSA_INT_RAW) & (value & 1u)) != 0);
            return true;
        default:
            regs[address] = value;
            return true;
        }
    }

    return false;
}

void reset_aes(Registers &regs, Esp32s3Interrupts &irq)
{
    for (u32 a = 0x6003a000u; a < 0x6003a0c0u; a += 4u) regs.erase(a);
    regs.erase(S3_AES_INT_RAW);
    irq.set_source(77u, false);
}

void reset_sha(Registers &regs, Esp32s3Interrupts &irq)
{
    for (u32 a = 0x6003b000u; a < 0x6003b100u; a += 4u) regs.erase(a);
    regs.erase(S3_SHA_INT_RAW);
    irq.set_source(78u, false);
}

void reset_rsa(Registers &regs, Esp32s3Interrupts &irq)
{
    regs.erase(regs.lower_bound(0x6003c000u), regs.upper_bound(0x6003c830u));
    regs.erase(S3_RSA_INT_RAW);
    irq.set_source(76u, false);
}

bool gdma_link_start(Registers &regs, unsigned channel, bool is_rx, u32 desc)
{
    if (channel >= 5u) return false;
    regs[S3_GDMA_DESC_BASE + channel * 8u + (is_rx ? 0u : 4u)] = desc;
    const u32 cbase = 0x6003f000u + channel * 0xc0u;
    const unsigned peri = stored(regs, cbase + (is_rx ? 0x48u : 0xa8u), 0x3fu) & 0x3fu;
    return peri == 6u || peri == 7u;
}

} // namespace esp32s3_crypto
