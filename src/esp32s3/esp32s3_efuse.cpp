#include "esp32s3/esp32s3_efuse.h"
#include <string.h>

namespace {
const u32 PGM_DATA = 0x000, PGM_CHECK = 0x020, RD_BLOCK0 = 0x02c, RD_BLOCK1 = 0x044, RD_BLOCK2 = 0x05c;
const u32 RD_END = 0x17c, CLK = 0x1c8, CONF = 0x1cc, STATUS = 0x1d0, CMD = 0x1d4;
const u32 INT_RAW = 0x1d8, INT_ST = 0x1dc, INT_ENA = 0x1e0, INT_CLR = 0x1e4;
const u32 DAC_CONF = 0x1e8, RD_TIM = 0x1ec, WR_TIM1 = 0x1f4, WR_TIM2 = 0x1f8, DATE = 0x1fc;
const u32 OP_PROGRAM = 0x5a5a, OP_READ = 0x5aa5;
}

Esp32s3Efuse::Esp32s3Efuse() { factory_reset(); }

void Esp32s3Efuse::factory_reset()
{
    memset(blocks_, 0, sizeof(blocks_));
    /* Factory data in BLOCK1/BLOCK2: MAC, block version and calibration. */
    blocks_[1][0] = 0x00000053u;      /* MAC low word */
    blocks_[1][1] = 0x00000200u;      /* MAC high half-word, default SPI pads */
    blocks_[1][3] = 2u << 24;         /* BLK_VERSION_MINOR = 2 */
    blocks_[1][5] = 25u << 11;        /* DIG_DBIAS_HVT = 25 */
    blocks_[2][4] = 1u | (80u << 13); /* BLK_VERSION_MAJOR = 1, OCODE = 80 */
    memset(pgm_, 0, sizeof(pgm_));
    memset(check_, 0, sizeof(check_));
    clk_ = 0x00000002u; conf_ = 0; dac_ = 0x0001fe1fu; rd_tim_ = 0x12000000u;
    wr_tim1_ = 0x00c8d000u; wr_tim2_ = 0x00000190u;
    raw_ = int_ena_ = 0;
    load();
    changed_ = false;
}

void Esp32s3Efuse::load()
{
    const bool before_crypt = flash_encryption();
    const Bytes before_key = xts_key();
    memcpy(loaded_, blocks_, sizeof(loaded_));
    if (before_crypt != flash_encryption() || before_key != xts_key()) changed_ = true;
}

u32 Esp32s3Efuse::field(unsigned block, unsigned bit, unsigned width) const
{
    u32 value = 0;
    for (unsigned i = 0; i < width; ++i) {
        const unsigned b = bit + i;
        if (block >= BLOCKS || b / 32 >= words(block)) break;
        value |= ((loaded_[block][b / 32] >> (b % 32)) & 1u) << i;
    }
    return value;
}

bool Esp32s3Efuse::flash_encryption() const
{
    const u32 cnt = field(0, 82, 3);
    return ((cnt & 1u) ^ ((cnt >> 1) & 1u) ^ ((cnt >> 2) & 1u)) != 0;
}

unsigned Esp32s3Efuse::key_purpose(unsigned key) const
{
    return key < 6 ? field(0, 88 + 4 * key, 4) : 0;
}

Bytes Esp32s3Efuse::xts_key() const
{
    int k1 = -1, k2 = -1, k128 = -1;
    for (unsigned key = 0; key < 6; ++key) {
        const unsigned purpose = key_purpose(key);
        if (purpose == XTS_AES_256_KEY_1 && k1 < 0) k1 = (int)key;
        if (purpose == XTS_AES_256_KEY_2 && k2 < 0) k2 = (int)key;
        if (purpose == XTS_AES_128_KEY && k128 < 0) k128 = (int)key;
    }
    /* espefuse burns XTS key files byte-reversed into the key block, so the
     * key a file holds is the block read backwards. */
    Bytes key;
    const int order[2] = { k1, k2 };
    if (k1 >= 0 && k2 >= 0) {
        for (unsigned part = 0; part < 2; ++part)
            for (int i = 31; i >= 0; --i)
                key += (char)(loaded_[4 + order[part]][i / 4] >> ((i % 4) * 8));
    } else if (k128 >= 0) {
        for (int i = 31; i >= 0; --i)
            key += (char)(loaded_[4 + k128][i / 4] >> ((i % 4) * 8));
    }
    return key;
}

bool Esp32s3Efuse::block_write_protected(unsigned block) const
{
    if (block < 1 || block >= BLOCKS) return false;
    return ((blocks_[0][0] >> (19 + block)) & 1u) != 0; /* BLK1 bit 20 .. BLOCK10 bit 29 */
}

void Esp32s3Efuse::program(unsigned block)
{
    if (block >= BLOCKS || block_write_protected(block)) return;
    for (unsigned w = 0; w < words(block); ++w) blocks_[block][w] |= pgm_[w];
}

bool Esp32s3Efuse::read(u32 offset, u32 &value) const
{
    value = 0;
    if (offset & 3u) return true;
    if (offset < PGM_CHECK) { value = pgm_[(offset - PGM_DATA) / 4]; return true; }
    if (offset < RD_BLOCK0) { value = check_[(offset - PGM_CHECK) / 4]; return true; }
    if (offset < RD_BLOCK1) { value = loaded_[0][(offset - RD_BLOCK0) / 4]; return true; }
    if (offset < RD_BLOCK2) { value = loaded_[1][(offset - RD_BLOCK1) / 4]; return true; }
    if (offset < RD_END) {
        const unsigned block = 2 + (offset - RD_BLOCK2) / 0x20, word = ((offset - RD_BLOCK2) % 0x20) / 4;
        const bool hidden = block >= 4 && ((loaded_[0][1] >> (block - 4)) & 1u);
        value = hidden ? 0u : loaded_[block][word];
        return true;
    }
    switch (offset) {
    case CLK: value = clk_; break;
    case CONF: value = conf_; break;
    case STATUS: value = 0; break;  /* idle */
    case CMD: value = 0; break;     /* commands complete at once */
    case INT_RAW: value = raw_; break;
    case INT_ST: value = raw_ & int_ena_; break;
    case INT_ENA: value = int_ena_; break;
    case DAC_CONF: value = dac_; break;
    case RD_TIM: value = rd_tim_; break;
    case WR_TIM1: value = wr_tim1_; break;
    case WR_TIM2: value = wr_tim2_; break;
    case DATE: value = 0x02101180u; break;
    default: value = 0; break; /* REPEAT_ERR, RS_ERR: no coding errors */
    }
    return true;
}

bool Esp32s3Efuse::write(u32 offset, u32 value)
{
    if (offset & 3u) return true;
    if (offset < PGM_CHECK) { pgm_[(offset - PGM_DATA) / 4] = value; return true; }
    if (offset < RD_BLOCK0) { check_[(offset - PGM_CHECK) / 4] = value; return true; }
    switch (offset) {
    case CLK: clk_ = value; break;
    case CONF: conf_ = value & 0xffffu; break;
    case CMD:
        if ((value & 2u) && conf_ == OP_PROGRAM) {
            program((value >> 2) & 0xfu);
            raw_ |= 2u; /* PGM_DONE */
        } else if ((value & 1u) && conf_ == OP_READ) {
            load();
            raw_ |= 1u; /* READ_DONE */
        }
        break;
    case INT_ENA: int_ena_ = value & 3u; break;
    case INT_CLR: raw_ &= ~(value & 3u); break;
    case DAC_CONF: dac_ = value; break;
    case RD_TIM: rd_tim_ = value; break;
    case WR_TIM1: wr_tim1_ = value; break;
    case WR_TIM2: wr_tim2_ = value; break;
    default: break; /* read-only registers */
    }
    return true;
}

Bytes Esp32s3Efuse::image() const
{
    Bytes out;
    for (unsigned b = 0; b < BLOCKS; ++b)
        for (unsigned w = 0; w < WORDS; ++w)
            for (unsigned i = 0; i < 4; ++i) out += (char)(blocks_[b][w] >> (8 * i));
    return out;
}

bool Esp32s3Efuse::set_image(const Bytes &image)
{
    if (image.size() != IMAGE_BYTES) return false;
    for (unsigned b = 0; b < BLOCKS; ++b)
        for (unsigned w = 0; w < WORDS; ++w) {
            const size_t at = (b * WORDS + w) * 4;
            blocks_[b][w] = w < words(b) ? ((u32)(u8)image[at] | ((u32)(u8)image[at + 1] << 8) |
                ((u32)(u8)image[at + 2] << 16) | ((u32)(u8)image[at + 3] << 24)) : 0u;
        }
    load();
    return true;
}
