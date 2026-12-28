#include "esp/esp_machine.h"
#include "esp32s3/esp32s3_crypto.h"
#include "esp32s3/esp32s3_tsf.h"
#include "crypto_prims.h"
#include <stdio.h>

/* ESP32-S3 system, cache/MMU, SPIMEM0/1, RTC_CNTL, EFUSE, SHA, RNG, and
 * USB_SERIAL_JTAG peripherals. Register addresses and bitfields follow
 * ESP-IDF components/soc/esp32s3/include/soc headers. */
namespace {
const u32 S3_SPI_STATUS = 0xff810000u, S3_SPI_STATUS2 = 0xff810004u, S3_SPI_POWER_DOWN = 0xff810008u;
const u32 S3_RTC_WDT_DEADLINE = 0xffff2200u, S3_RTC_WDT_STAGE = 0xffff2208u;
const u32 S3_TIMG_WDT_STATE = 0xffff2240u;
const u32 S3_MMU_ABSENT = 0x10000u, S3_MMU_UNQUERIED = 0x20000u;
const u32 S3_USB_SOF_CLEARED = 0xff810200u; /* private: ms of the last SOF clear */

u32 stored(const std::map<u32, u32> &regs, u32 address, u32 initial = 0)
{
    std::map<u32, u32>::const_iterator it = regs.find(address);
    return it == regs.end() ? initial : it->second;
}

u32 s3_rtc_slow_hz(const std::map<u32, u32> &regs)
{
    const unsigned src = (stored(regs, 0x60008074u, 0x11583218u) >> 30) & 3u;
    return src == 1 ? 32768u : src == 2 ? 68359u : 136000u;
}

u64 deadline_at(const std::map<u32, u32> &regs, u32 key)
{
    return stored(regs, key) | (u64(stored(regs, key + 4)) << 32);
}

void arm_s3_timg_wdt(std::map<u32, u32> &regs, unsigned group, u64 now_apb, unsigned stage)
{
    static const u32 hold_defaults[4] = {26000000u, 0x7ffffffu, 0xfffffu, 0xfffffu};
    const u32 base = 0x6001f000u + group * 0x1000u;
    const u32 state = S3_TIMG_WDT_STATE + group * 16u;
    const u32 hold = stored(regs, base + 0x50u + stage * 4u, hold_defaults[stage]);
    unsigned prescale = stored(regs, base + 0x4cu, 0x00010000u) >> 16;
    if (!prescale) prescale = 1;
    const u64 deadline = now_apb + u64(hold ? hold : 1u) * prescale;
    regs[state] = u32(deadline);
    regs[state + 4] = u32(deadline >> 32);
    regs[state + 8] = stage;
}

void arm_s3_rtc_wdt(std::map<u32, u32> &regs, u64 now_us, unsigned stage)
{
    static const u32 hold_defaults[4] = {200000u, 80000u, 0xfffu, 0xfffu};
    const u32 hold = stored(regs, 0x6000809cu + stage * 4u, hold_defaults[stage]);
    const u32 hz = s3_rtc_slow_hz(regs);
    const u64 deadline = now_us + (u64(hold ? hold : 1u) * 1000000ull + hz - 1) / hz;
    regs[S3_RTC_WDT_DEADLINE] = u32(deadline);
    regs[S3_RTC_WDT_DEADLINE + 4] = u32(deadline >> 32);
    regs[S3_RTC_WDT_STAGE] = stage;
}

u8 spimem_buf_byte(const std::map<u32, u32> &regs, u32 buf_base, unsigned idx)
{
    return u8(stored(regs, buf_base + (idx & ~3u)) >> ((idx & 3u) * 8));
}

void spimem_set_byte(std::map<u32, u32> &regs, u32 buf_base, unsigned idx, u8 val)
{
    const unsigned shift = (idx & 3u) * 8;
    u32 &w = regs[buf_base + (idx & ~3u)];
    w = (w & ~(0xffu << shift)) | (u32(val) << shift);
}

/* Octal (OPI DTR) PSRAM on CS1, AP Memory APS6408L/APS12808L command set:
 * 16-bit commands, 32-bit byte addresses and mode registers MR0..MR8. */
const u32 S3_OPI_PSRAM_MR = 0xff810100u; /* private: written mode registers */

u8 opi_psram_mode_register(const std::map<u32, u32> &regs, size_t size, unsigned index)
{
    std::map<u32, u32>::const_iterator it = regs.find(S3_OPI_PSRAM_MR + index * 4u);
    if (it != regs.end()) return u8(it->second);
    switch (index) {
    case 1: return 0x0du; /* vendor: AP Memory */
    case 2: {
        /* density code, generation 1, good-die bit */
        const u8 density = size <= 0x400000u ? 0x1u : size <= 0x800000u ? 0x3u
                         : size <= 0x1000000u ? 0x5u : 0x7u;
        return u8(0x80u | 0x08u | density);
    }
    default: return 0;
    }
}

bool opi_psram_command(std::map<u32, u32> &regs, Bytes &psram, u32 buf_base,
                       u32 command, u32 address, bool miso, unsigned rx, unsigned rx_offset,
                       bool mosi, unsigned tx, unsigned tx_offset, std::string &diag)
{
    switch (command) {
    case 0x4040u: /* mode register read: MR[a], MR[a+1], ... */
        if (miso)
            for (unsigned i = 0; i < rx; ++i)
                spimem_set_byte(regs, buf_base, rx_offset + i,
                                opi_psram_mode_register(regs, psram.size(), (address + i) & 0xffu));
        return true;
    case 0xc0c0u: { /* mode register write: first data byte, MR1..MR3 are read-only */
        const unsigned index = address & 0xffu;
        if (mosi && tx && index != 1u && index != 2u && index != 3u)
            regs[S3_OPI_PSRAM_MR + index * 4u] = spimem_buf_byte(regs, buf_base, tx_offset);
        return true;
    }
    case 0x0000u: case 0x2020u: /* sync / linear burst read */
        if (!miso) return true;
        if (address > psram.size() || rx > psram.size() - address) {
            diag = "ESP32-S3 octal PSRAM read exceeds PSRAM bounds";
            return false;
        }
        for (unsigned i = 0; i < rx; ++i)
            spimem_set_byte(regs, buf_base, rx_offset + i, (u8)psram[address + i]);
        return true;
    case 0x8080u: case 0xa0a0u: /* sync / linear burst write */
        if (!mosi) return true;
        if (address > psram.size() || tx > psram.size() - address) {
            diag = "ESP32-S3 octal PSRAM write exceeds PSRAM bounds";
            return false;
        }
        for (unsigned i = 0; i < tx; ++i)
            psram[address + i] = (char)spimem_buf_byte(regs, buf_base, tx_offset + i);
        return true;
    case 0xffffu: /* global reset */
        for (unsigned i = 0; i < 9u; ++i) regs.erase(S3_OPI_PSRAM_MR + i * 4u);
        return true;
    default: {
        char msg[96];
        snprintf(msg, sizeof(msg), "unsupported ESP32-S3 octal PSRAM command 0x%04x", (unsigned)command);
        diag = msg;
        return false;
    }
    }
}

/* The address a flash chip latches for a user-mode command: the bits clocked
 * in the address phase (USER1.USR_ADDR_BITLEN + 1), continued by the data
 * phase when the address phase is shorter than the command needs. ESP-IDF's
 * S3 driver erases this way: a 16-bit address phase and the low address byte
 * in a one-byte MOSI phase, so that the flash write-protection check applies. */
size_t spimem_wire_address(const std::map<u32, u32> &regs, u32 base, u32 user_reg,
                           unsigned tx, unsigned tx_offset, unsigned bits_needed)
{
    const u32 addr_reg = stored(regs, base + 0x04u, 0);
    const unsigned addr_bits = (user_reg & (1u << 30))
        ? ((stored(regs, base + 0x1cu, 0x5c000007u) >> 26) & 0x3fu) + 1u : 0u;
    u64 wire = addr_bits >= 32u ? u64(addr_reg) : (u64(addr_reg) & ((u64(1) << addr_bits) - 1u));
    unsigned bits = addr_bits;
    for (unsigned i = 0; bits < bits_needed && (user_reg & (1u << 27)) && i < tx; ++i, bits += 8u)
        wire = (wire << 8) | spimem_buf_byte(regs, base + 0x58u, tx_offset + i);
    if (bits > bits_needed) wire >>= bits - bits_needed;
    return size_t(wire);
}

bool spimem_command(std::map<u32, u32> &regs, Bytes &flash, Bytes &psram,
                    u32 base, u32 trigger, std::string &diag,
                    const Esp32s3FlashCrypt *xts, size_t &dirty_from, size_t &dirty_to)
{
    if (!trigger) return true;
    const u32 cmd_bits = trigger & 0xfffc0000u;
    if (!cmd_bits || (cmd_bits & (cmd_bits - 1))) {
        diag = "unsupported simultaneous ESP32-S3 SPIMEM command bits";
        return false;
    }
    const bool user = cmd_bits == (1u << 18);
    const u32 user_reg = stored(regs, base + 0x18u, 0x80000000u);
    const u32 user2_reg = stored(regs, base + 0x20u, 0x70000000u);
    const u32 addr_reg = stored(regs, base + 0x04u, 0);
    const u32 misc_reg = stored(regs, base + 0x34u, 2u);
    const u32 buf_base = base + 0x58u;
    const unsigned rx_offset = user && (user_reg & (1u << 24)) ? 32u : 0u;
    const unsigned tx_offset = user && (user_reg & (1u << 25)) ? 32u : 0u;
    unsigned rx = (stored(regs, base + 0x28u, 0) & 0x3ffu) / 8u + 1u;
    unsigned tx = (stored(regs, base + 0x24u, 0) & 0x3ffu) / 8u + 1u;
    if (!user) {
        const unsigned len = addr_reg >> 24;
        rx = tx = len ? len : 4u;
    }
    if (rx > 64u - rx_offset || tx > 64u - tx_offset) {
        diag = "ESP32-S3 SPIMEM transfer exceeds 64-byte buffer";
        return false;
    }

    u32 opcode = 0;
    if (user) {
        opcode = user2_reg & 0xffu;
    } else {
        switch (cmd_bits) {
        case 1u << 31: opcode = 0x03; break;
        case 1u << 30: opcode = 0x06; break;
        case 1u << 29: opcode = 0x04; break;
        case 1u << 28: opcode = 0x9f; rx = 3; break;
        case 1u << 27: opcode = 0x05; rx = 1; break;
        case 1u << 26: opcode = 0x01; break;
        case 1u << 25: opcode = 0x02; break;
        case 1u << 24: opcode = 0x20; break;
        case 1u << 23: opcode = 0xd8; break;
        case 1u << 22: opcode = 0xc7; break;
        case 1u << 21: opcode = 0xb9; break;
        case 1u << 20: opcode = 0xab; rx = 3; break;
        case 1u << 19: opcode = 0xa3; break;
        default:
            diag = "unsupported ESP32-S3 SPIMEM hardware command";
            return false;
        }
    }

    /* CS0 is onboard NOR flash; CS1 is optional external PSRAM. */
    if (misc_reg & 1u) {
        /* A 16-bit command phase addresses octal PSRAM; 8-bit is quad PSRAM. */
        if (!(misc_reg & 2u) && !psram.empty() && user && (user_reg & (1u << 31)) &&
            ((user2_reg >> 28) & 0xfu) == 15u)
            return opi_psram_command(regs, psram, buf_base, user2_reg & 0xffffu,
                                     (user_reg & (1u << 30)) ? addr_reg : 0u,
                                     (user_reg & (1u << 28)) != 0, rx, rx_offset,
                                     (user_reg & (1u << 27)) != 0, tx, tx_offset, diag);
        if (!(misc_reg & 2u) && !psram.empty() && opcode == 0x9f) {
            /* Espressif ESP-PSRAM64 / AP Memory JEDEC ID */
            const u8 id[6] = {0x0du, 0x5du, 0x50u, 0x01u, 0x00u, 0x00u};
            for (unsigned i = 0; i < rx; ++i)
                spimem_set_byte(regs, buf_base, rx_offset + i, i < 6 ? id[i] : 0u);
            return true;
        }
        if (!user || (user_reg & (1u << 28))) {
            for (unsigned i = 0; i < rx; ++i)
                spimem_set_byte(regs, buf_base, rx_offset + i, 0xffu);
        }
        return true;
    }

    const size_t physical = user ? size_t(addr_reg) : size_t(addr_reg & 0xffffffu);
    if (stored(regs, S3_SPI_POWER_DOWN) && opcode != 0xab) {
        for (unsigned i = 0; i < rx; ++i) spimem_set_byte(regs, buf_base, rx_offset + i, 0xffu);
        return true;
    }

    switch (opcode) {
    case 0x03: case 0x0b: case 0x3b: case 0x6b: case 0xbb: case 0xeb:
    case 0x13: case 0x0c: case 0x3c: case 0x6c: case 0xbc: case 0xec:
        if (physical > flash.size() || rx > flash.size() - physical) {
            diag = "ESP32-S3 SPIMEM read exceeds flash bounds";
            return false;
        }
        for (unsigned i = 0; i < rx; ++i)
            spimem_set_byte(regs, buf_base, rx_offset + i, (u8)flash[physical + i]);
        return true;
    case 0x06: case 0x50:
        regs[S3_SPI_STATUS] |= 2u;
        return true;
    case 0x04:
        regs[S3_SPI_STATUS] &= ~2u;
        return true;
    case 0x9f: case 0x90: case 0xab: {
        unsigned cap = 0;
        for (size_t b = flash.size(); b > 1; b >>= 1) ++cap;
        regs[S3_SPI_POWER_DOWN] = 0;
        const u32 id = opcode == 0x9f ? (0x40efu | (cap << 16))
                     : opcode == 0x90 ? (0xefu | ((cap ? cap - 1 : 0) << 8))
                                      : (cap ? cap - 1 : 0);
        if (!user && opcode == 0xab) regs[base + 0x2cu] = id;
        regs[buf_base + rx_offset] = id;
        return true;
    }
    case 0x05:
        regs[base + 0x2cu] = stored(regs, S3_SPI_STATUS) & 0xfeu;
        if (user) {
            for (unsigned i = 0; i < rx; ++i)
                spimem_set_byte(regs, buf_base, rx_offset + i, (u8)stored(regs, S3_SPI_STATUS));
        }
        return true;
    case 0x35:
        for (unsigned i = 0; i < rx; ++i)
            spimem_set_byte(regs, buf_base, rx_offset + i, (u8)stored(regs, S3_SPI_STATUS2));
        return true;
    case 0x15:
        for (unsigned i = 0; i < rx; ++i)
            spimem_set_byte(regs, buf_base, rx_offset + i, 0u);
        return true;
    case 0x01: case 0x31: case 0x11:
        if (!(stored(regs, S3_SPI_STATUS) & 2u)) return true;
        if (opcode == 0x31) regs[S3_SPI_STATUS2] = spimem_buf_byte(regs, buf_base, tx_offset);
        else if (opcode == 0x01) {
            if (user) {
                regs[S3_SPI_STATUS] = spimem_buf_byte(regs, buf_base, tx_offset) & 0xfcu;
                if (tx > 1) regs[S3_SPI_STATUS2] = spimem_buf_byte(regs, buf_base, tx_offset + 1);
            } else {
                regs[S3_SPI_STATUS] = stored(regs, base + 0x2cu) & 0xfcu;
                regs[S3_SPI_STATUS2] = (stored(regs, base + 0x2cu) >> 8) & 0xffu;
            }
        }
        regs[S3_SPI_STATUS] &= ~2u;
        return true;
    case 0x02: case 0x32: case 0x12: case 0x34:
        if (!(stored(regs, S3_SPI_STATUS) & 2u)) return true;
        if (xts) {
            /* Manual flash encryption: the released ciphertext goes to the
             * address the engine latched, whatever the SPI registers say. */
            const size_t at = xts->released_address();
            const Bytes &data = xts->released_data();
            if (at > flash.size() || data.size() > flash.size() - at) {
                diag = "ESP32-S3 encrypted program exceeds flash bounds";
                return false;
            }
            for (size_t i = 0; i < data.size(); ++i) flash[at + i] = (char)((u8)flash[at + i] & (u8)data[i]);
            dirty_from = at; dirty_to = at + data.size();
            regs[S3_SPI_STATUS] &= ~2u;
            return true;
        }
        dirty_from = physical & ~size_t(255); dirty_to = dirty_from + 256;
        for (unsigned i = 0; i < tx; ++i) {
            const size_t at = (physical & ~size_t(255)) | ((physical + i) & 255);
            if (at >= flash.size()) {
                diag = "ESP32-S3 SPIMEM program exceeds flash bounds";
                return false;
            }
        }
        for (unsigned i = 0; i < tx; ++i) {
            const size_t at = (physical & ~size_t(255)) | ((physical + i) & 255);
            flash[at] = (char)((u8)flash[at] & spimem_buf_byte(regs, buf_base, tx_offset + i));
        }
        regs[S3_SPI_STATUS] &= ~2u;
        return true;
    case 0x20: case 0x21: case 0x52: case 0xd8: case 0xdc: case 0xc7: case 0x60: {
        if (!(stored(regs, S3_SPI_STATUS) & 2u)) return true;
        const size_t len = (opcode == 0x20 || opcode == 0x21) ? 0x1000u
                         : opcode == 0x52 ? 0x8000u
                         : (opcode == 0xd8 || opcode == 0xdc) ? 0x10000u
                         : flash.size();
        const size_t at = user ? spimem_wire_address(regs, base, user_reg, tx, tx_offset,
                                                     (opcode == 0x21 || opcode == 0xdc) ? 32u : 24u)
                               : physical;
        const size_t start = (opcode == 0xc7 || opcode == 0x60) ? 0u : (at & ~(len - 1));
        if (start > flash.size() || len > flash.size() - start) {
            diag = "ESP32-S3 SPIMEM erase exceeds flash bounds";
            return false;
        }
        flash.replace(start, len, len, '\xff');
        dirty_from = start; dirty_to = start + len;
        regs[S3_SPI_STATUS] &= ~2u;
        return true;
    }
    case 0x4b:
        for (unsigned i = 0; i < rx; ++i)
            spimem_set_byte(regs, buf_base, rx_offset + i, u8(0x53u + i * 0x11u));
        return true;
    case 0x5a:
        for (unsigned i = 0; i < rx; ++i) spimem_set_byte(regs, buf_base, rx_offset + i, 0xffu);
        return true;
    case 0xb9:
        regs[S3_SPI_POWER_DOWN] = 1u;
        return true;
    case 0x38: case 0x66: case 0x75: case 0x77: case 0x7a: case 0x81:
    case 0x99: case 0xa3: case 0xb7: case 0xc0: case 0xe9: case 0xff:
        return true;
    default: {
        char msg[128];
        snprintf(msg, sizeof(msg), "unsupported ESP32-S3 SPI NOR opcode 0x%02x", (unsigned)opcode);
        diag = msg;
        return false;
    }
    }
}

bool s3_emi_hw_bits(u32 address, u32 &hw_bits)
{
    unsigned idx = 56u;
    if (address >= 0x60031204u && address <= 0x600312c0u) idx = (address - 0x60031204u) / 4u;
    else if (address >= 0x600312e0u && address <= 0x600312fcu) idx = 48u + (address - 0x600312e0u) / 4u;
    if (idx >= 56u) return false;
    static const u16 head[7] = { 0x0000u, 0x0400u, 0x0c00u, 0x1000u, 0x1400u, 0x1c00u, 0x2000u };
    const u32 em_offset = idx < 7u ? u32(head[idx])
                        : idx <= 17u ? (0x2400u + (idx - 7u) * 0x0800u)
                        : (0x7800u + (idx - 18u) * 0x0400u);
    hw_bits = ((em_offset >> 2) & 0x3fffu) << 18;
    return true;
}
} // namespace

u64 EspMachine::esp32s3_systimer_ticks() const
{
    /* 16 MHz monotonic counter derived from guest instruction/skipped cycles. */
    const u64 cycles = elapsed_cycles();
    /* Normal PLL clocks are integer multiples of 16 MHz. These divisions
     * preserve floor(16 * cycles / MHz) without the generic div/mod pair. */
    switch (cpu_mhz_) {
    case 80u: return delay_us_ * 16ull + cycles / 5u;
    case 160u: return delay_us_ * 16ull + cycles / 10u;
    case 240u: return delay_us_ * 16ull + cycles / 15u;
    }
    return delay_us_ * 16ull + (cycles / cpu_mhz_) * 16ull + ((cycles % cpu_mhz_) * 16ull) / cpu_mhz_;
}

bool EspMachine::cycles_for_systimer_ticks(u64 ticks, u64 &cycles) const
{
    if (!ticks) { cycles = 1; return true; }
    if (ticks / 16ull > ~u64(0) / cpu_mhz_) return false;
    cycles = (ticks / 16ull) * cpu_mhz_ + ((ticks % 16ull) * cpu_mhz_ + 15ull) / 16ull;
    if (!cycles) cycles = 1;
    return true;
}

void EspMachine::invalidate_esp32s3_mmu()
{
    for (unsigned i = 0; i < 512u; ++i) s3_mmu_cache_[i] = S3_MMU_UNQUERIED;
    s3_cache_control_ = 4u;
}

u32 EspMachine::esp32s3_mmu_mapping(unsigned entry)
{
    u32 &mapping = s3_mmu_cache_[entry];
    if (mapping & S3_MMU_UNQUERIED) {
        const std::map<u32, u32>::const_iterator cell = registers_.find(0x600c5000u + entry * 4u);
        mapping = cell == registers_.end() ? (S3_MMU_ABSENT | 0x4000u) : cell->second;
    }
    return mapping;
}

u32 EspMachine::esp32s3_cache_controls()
{
    if (s3_cache_control_ & 4u)
        s3_cache_control_ = (stored(registers_, 0x600c4000u, 1u) & 1u) |
                           ((stored(registers_, 0x600c4060u, 1u) & 1u) << 1);
    return s3_cache_control_;
}

const u8 *EspMachine::esp32s3_mmu_fetch(u32 address)
{
    if (address < 0x42000000u || address >= 0x44000000u || (address & 0xffffu) > 0xfffdu) return 0;
    if (!(esp32s3_cache_controls() & 2u)) return 0;
    const unsigned entry = (address & 0x01ffffffu) >> 16;
    const u32 mapping = esp32s3_mmu_mapping(entry);
    if (mapping & 0x4000u) return 0;
    const size_t physical = (size_t(mapping & 0x3fffu) << 16) | (address & 0xffffu);
    if (s3_decrypt_ && !(mapping & 0x8000u)) return s3_crypt_.view(physical, 3);
    const Bytes &backing = (mapping & 0x8000u) ? psram_ : flash_;
    if (physical + 3 > backing.size()) return 0;
    return (const u8 *)backing.data() + physical;
}

bool EspMachine::esp32s3_mmu_read(u32 address, unsigned size, u32 &value,
                                  bool instruction, bool &handled)
{
    const bool dcache = address >= 0x3c000000u && address < 0x3e000000u;
    const bool icache = address >= 0x42000000u && address < 0x44000000u;
    if (!dcache && !icache) { handled = false; return false; }
    if (instruction && dcache) {
        handled = true;
        return fault("ESP32-S3 DROM/DCache window is not executable", address);
    }
    if (!(esp32s3_cache_controls() & (icache ? 2u : 1u))) {
        handled = true;
        return fault(icache ? "ESP32-S3 instruction cache disabled" : "ESP32-S3 data cache disabled", address);
    }
    const unsigned first_entry = (address & 0x01ffffffu) >> 16;
    const u32 first_mapping = esp32s3_mmu_mapping(first_entry);
    if (first_mapping & S3_MMU_ABSENT) {
        Region *r = region(address, size);
        if (r && (!instruction || r->executable)) {
            handled = false;
            return false;
        }
    }
    handled = true;
    value = 0;
    /* Most reads stay on one page. Keep the byte-wise path below for boundary
     * faults, including its precise failing address and partial read value. */
    if (!(first_mapping & 0x4000u) && size <= 0x10000u - (address & 0xffffu)) {
        const size_t physical = (size_t(first_mapping & 0x3fffu) << 16) | (address & 0xffffu);
        const Bytes &backing = (first_mapping & 0x8000u) ? psram_ : flash_;
        if (physical <= backing.size() && size <= backing.size() - physical) {
            const u8 *bytes = (s3_decrypt_ && !(first_mapping & 0x8000u))
                ? s3_crypt_.view(physical, size) : (const u8 *)backing.data() + physical;
            for (unsigned i = 0; i < size; ++i) value |= u32(bytes[i]) << (i * 8);
            return true;
        }
    }
    for (unsigned i = 0; i < size; ++i) {
        const u32 cur = address + i;
        const bool cur_d = cur >= 0x3c000000u && cur < 0x3e000000u;
        const bool cur_i = cur >= 0x42000000u && cur < 0x44000000u;
        if (cur_d != dcache || cur_i != icache)
            return fault("ESP32-S3 MMU read crosses cache window", cur);
        const unsigned entry = (cur & 0x01ffffffu) >> 16;
        const u32 mapping = esp32s3_mmu_mapping(entry);
        if (mapping & 0x4000u) return fault("invalid ESP32-S3 cache MMU entry", cur);
        const size_t physical = (size_t(mapping & 0x3fffu) << 16) | (cur & 0xffffu);
        if (mapping & 0x8000u) {
            if (physical >= psram_.size()) return fault("ESP32-S3 MMU mapping exceeds PSRAM", cur);
            value |= u32((u8)psram_[physical]) << (i * 8);
        } else {
            if (physical >= flash_.size()) return fault("ESP32-S3 MMU mapping exceeds flash", cur);
            const u8 *plain = s3_decrypt_ ? s3_crypt_.view(physical, 1) : 0;
            value |= u32(plain ? *plain : (u8)flash_[physical]) << (i * 8);
        }
    }
    return true;
}

bool EspMachine::esp32s3_mmu_write(u32 address, unsigned size, u32 value, bool &handled)
{
    if (address < 0x3c000000u || address >= 0x3e000000u) { handled = false; return false; }
    handled = true;
    if (!(esp32s3_cache_controls() & 1u))
        return fault("ESP32-S3 data cache disabled", address);
    size_t targets[4];
    for (unsigned i = 0; i < size; ++i) {
        const u32 cur = address + i;
        if (cur < 0x3c000000u || cur >= 0x3e000000u)
            return fault("ESP32-S3 PSRAM write crosses cache window", cur);
        const unsigned entry = (cur & 0x01ffffffu) >> 16;
        const u32 mapping = esp32s3_mmu_mapping(entry);
        if (mapping & 0x4000u) return fault("invalid ESP32-S3 cache MMU entry", cur);
        if (!(mapping & 0x8000u)) return fault("ESP32-S3 flash DROM is read-only", cur);
        targets[i] = (size_t(mapping & 0x3fffu) << 16) | (cur & 0xffffu);
        if (targets[i] >= psram_.size()) return fault("ESP32-S3 MMU mapping exceeds PSRAM", cur);
    }
    for (unsigned i = 0; i < size; ++i)
        psram_[targets[i]] = (char)(value >> (i * 8));
    return true;
}

bool EspMachine::update_esp32s3_rtc()
{
    if (chip_ != esp::CHIP_ESP32S3) return true;
    if (rtc_check_apb_ticks_ == ~u64(0) && rtc_check_us_ == ~u64(0)) return true;
    const u64 apb_now = esp32_apb_ticks(), us_now = elapsed_us();
    if (apb_now < rtc_check_apb_ticks_ && us_now < rtc_check_us_) return true;
    rtc_check_apb_ticks_ = rtc_check_us_ = ~u64(0);

    for (unsigned group = 0; group < 2; ++group) {
        const u32 base = 0x6001f000u + group * 0x1000u;
        const u32 state = S3_TIMG_WDT_STATE + group * 16u;
        const u32 config = stored(registers_, base + 0x48u, 0x0004c000u);
        if (!(config & 0x80000000u)) continue;
        u64 deadline = deadline_at(registers_, state);
        for (unsigned n = 0; deadline && apb_now >= deadline && n < 4; ++n) {
            const unsigned stage = stored(registers_, state + 8) & 3u;
            const unsigned action = (config >> (29 - stage * 2)) & 3u;
            arm_s3_timg_wdt(registers_, group, deadline, (stage + 1) & 3u);
            if (action == 1) s3_interrupts_.raise_timg_wdt(group);
            else if (action >= 2) {
                request_reset(action == 2 ? RESET_CPU : RESET_DIGITAL, action == 2 ? (1u << group) : 3u,
                              action == 2 ? 11u : 7u + group);
                return true;
            }
            deadline = deadline_at(registers_, state);
        }
        if (deadline && deadline < rtc_check_apb_ticks_) rtc_check_apb_ticks_ = deadline;
    }

    const u32 rwdt = stored(registers_, 0x60008098u, 0x00023214u);
    if (rwdt & 0x80000000u) {
        u64 deadline = deadline_at(registers_, S3_RTC_WDT_DEADLINE);
        for (unsigned n = 0; deadline && us_now >= deadline && n < 4; ++n) {
            const unsigned stage = stored(registers_, S3_RTC_WDT_STAGE) & 3u;
            const unsigned action = (rwdt >> (28 - stage * 3)) & 7u;
            arm_s3_rtc_wdt(registers_, deadline, (stage + 1) & 3u);
            if (action == 1) registers_[0x60008044u] |= 8u;
            else if (action == 2) {
                const unsigned targets = ((rwdt >> 11) & 1u) | (((rwdt >> 10) & 1u) << 1);
                if (targets) { request_reset(RESET_CPU, targets, 13u); return true; }
            } else if (action == 3 || action == 4) {
                request_reset(action == 3 ? RESET_DIGITAL : RESET_RTC, 3u, action == 3 ? 9u : 16u);
                return true;
            }
            deadline = deadline_at(registers_, S3_RTC_WDT_DEADLINE);
        }
        if (deadline) rtc_check_us_ = deadline;
    }

    s3_interrupts_.set_source(39u, (stored(registers_, 0x60008044u) & stored(registers_, 0x60008040u)) != 0);
    return true;
}

bool EspMachine::cycles_to_esp32s3_rtc(u64 &cycles) const
{
    if (chip_ != esp::CHIP_ESP32S3) return false;
    bool found = false;
    const u64 fraction = (elapsed_cycles()) % cpu_mhz_;
    if (stored(registers_, 0x60008098u, 0x00023214u) & 0x80000000u) {
        const u64 deadline = deadline_at(registers_, S3_RTC_WDT_DEADLINE);
        const u64 rem = deadline > elapsed_us() ? deadline - elapsed_us() : 0;
        if (deadline && rem <= ~u64(0) / cpu_mhz_) {
            cycles = rem * cpu_mhz_;
            cycles = cycles > fraction ? cycles - fraction : 1;
            found = true;
        }
    }
    for (unsigned group = 0; group < 2; ++group) {
        const u32 base = 0x6001f000u + group * 0x1000u;
        if (!(stored(registers_, base + 0x48u, 0x0004c000u) & 0x80000000u)) continue;
        const u64 deadline = deadline_at(registers_, S3_TIMG_WDT_STATE + group * 16u);
        if (!deadline) continue;
        const u64 now = esp32_apb_ticks();
        const u64 ticks = deadline > now ? deadline - now : 0;
        u64 candidate;
        if (cycles_for_apb_ticks(ticks, candidate) && (!found || candidate < cycles)) {
            cycles = candidate;
            found = true;
        }
    }
    return found;
}

void EspMachine::update_esp32s3_tsf()
{
    esp32s3_tsf::advance(registers_, elapsed_us());
    s3_tsf_event_us_ = ~u64(0);
    esp32s3_tsf::next_event(registers_, s3_tsf_event_us_);
    /* ESP-IDF ic_enable routes WIFI_PWR_INTR_SOURCE (2) and WIFI_MAC (0)
     * to the same CPU ISR, which reads both WDEV interrupt-status blocks. */
    s3_interrupts_.set_source(2u, esp32s3_tsf::interrupt_pending(registers_));
}

void EspMachine::update_esp32s3_interrupts()
{
    if (chip_ != esp::CHIP_ESP32S3) return;
    s3_interrupts_.advance(esp32_apb_ticks(), esp32s3_systimer_ticks(), xtal_mhz_, apb_frequency());
    if (s3_tsf_event_us_ != ~u64(0) && s3_tsf_event_us_ <= elapsed_us()) update_esp32s3_tsf();
    if (s3_wifi_tx_.pending() && s3_wifi_tx_.due(elapsed_us()) &&
        s3_wifi_tx_.advance(registers_, wifi_air_if_ready(), elapsed_us())) {
        s3_interrupts_.set_source(0u, (register_value(0x60033c3cu) & register_value(0x60033c34u)) != 0);
    }
}

void EspMachine::close_esp32s3_gate()
{
    /* Every deadline the per-step S3 bookkeeping tests, in CPU cycles. Ticks
     * convert with the same helpers the idle skip uses. They ignore the
     * current sub-tick phase, so a margin of one microsecond (longer than one
     * APB or SYSTIMER tick) keeps the gate opening early, never late. */
    u64 best = ~u64(0), candidate;
    const u64 apb_now = esp32_apb_ticks(), sys_now = esp32s3_systimer_ticks(), us_now = elapsed_us();
    u64 next_apb, next_sys;
    s3_interrupts_.next_sync(next_apb, next_sys);
    if (rtc_check_apb_ticks_ < next_apb) next_apb = rtc_check_apb_ticks_;
    if (next_apb != ~u64(0) &&
        cycles_for_apb_ticks(next_apb > apb_now ? next_apb - apb_now : 0, candidate) && candidate < best)
        best = candidate;
    if (next_sys != ~u64(0) &&
        cycles_for_systimer_ticks(next_sys > sys_now ? next_sys - sys_now : 0, candidate) && candidate < best)
        best = candidate;
    u64 next_us = rtc_check_us_;
    if (s3_tsf_event_us_ < next_us) next_us = s3_tsf_event_us_;
    u64 deadline;
    if (s3_wifi_tx_.next_event(deadline) && deadline < next_us) next_us = deadline;
    for (size_t i = 0; i < clocked_devices_.size(); ++i)
        if (clocked_devices_[i]->next_event_us(deadline) && deadline < next_us) next_us = deadline;
    if (next_us != ~u64(0) &&
        cycles_for_us(next_us > us_now ? next_us - us_now : 0, candidate) && candidate < best)
        best = candidate;
    for (unsigned i = 0; i < 3; ++i) {
        u64 delta;
        if ((uarts_[i].has_pending_line() || uarts_[i].has_pending_timeout()) &&
            uarts_[i].next_event_ticks(apb_now, apb_frequency(), delta) &&
            cycles_for_apb_ticks(delta, candidate) && candidate < best)
            best = candidate;
        if (uarts_[i].has_pending_timeout() && !uarts_[i].next_event_ticks(apb_now, apb_frequency(), delta))
            best = 0; /* a timeout without a computable deadline: keep checking */
    }
    if (best == ~u64(0)) { s3_gate_cycles_ = ~u64(0); return; }
    const u64 now = elapsed_cycles();
    best = best > cpu_mhz_ ? best - cpu_mhz_ : 0;
    s3_gate_cycles_ = best > ~u64(0) - now ? ~u64(0) : now + best;
}

bool EspMachine::cycles_to_esp32s3_interrupt(u64 &cycles) const
{
    if (chip_ != esp::CHIP_ESP32S3) return false;
    u64 apb_delta, sys_delta;
    if (!s3_interrupts_.next_event_ticks(apb_delta, sys_delta, xtal_mhz_, apb_frequency())) return false;
    bool found = false;
    u64 candidate;
    if (apb_delta != ~u64(0) && cycles_for_apb_ticks(apb_delta, candidate)) {
        cycles = candidate;
        found = true;
    }
    if (sys_delta != ~u64(0) && cycles_for_systimer_ticks(sys_delta, candidate) && (!found || candidate < cycles)) {
        cycles = candidate;
        found = true;
    }
    return found;
}

void EspMachine::sync_esp32s3_efuse()
{
    /* A READ command reloads the same key most of the time; keep the
     * decrypted view unless the key itself changed. */
    const Bytes key = s3_efuse_.xts_key();
    if (key != s3_xts_key_) {
        s3_xts_key_ = key;
        s3_crypt_.set_key(key);
    }
    s3_decrypt_ = s3_efuse_.flash_encryption() && s3_crypt_.has_key();
    const Bytes seen = s3_efuse_.image();
    if (seen != efuse_seen_) {
        if (!efuse_seen_.empty()) ++efuse_generation_;
        efuse_seen_ = seen;
    }
}

bool EspMachine::set_efuse_image(const Bytes &image)
{
    if (chip_ != esp::CHIP_ESP32S3 || !s3_efuse_.set_image(image)) return false;
    s3_efuse_.take_changed();
    efuse_seen_.clear();
    sync_esp32s3_efuse();
    return true;
}

std::string EspMachine::efuse_summary() const
{
    if (chip_ != esp::CHIP_ESP32S3) return std::string();
    std::string purposes;
    for (unsigned key = 0; key < 6; ++key) purposes += strf(key ? ",%u" : "%u", s3_efuse_.key_purpose(key));
    return strf("SPI_BOOT_CRYPT_CNT=%u (flash encryption %s), SECURE_BOOT_EN=%u, KEY_PURPOSE=%s, "
                "RD_DIS=0x%02x, DIS_DOWNLOAD_MODE=%u, SECURE_VERSION=%u",
                s3_efuse_.field(0, 82, 3), s3_efuse_.flash_encryption() ? "on" : "off",
                s3_efuse_.field(0, 116, 1), purposes.c_str(), s3_efuse_.field(0, 32, 7),
                s3_efuse_.field(0, 128, 1), s3_efuse_.field(0, 142, 16));
}

u32 EspMachine::usb_serial_sof() const
{
    /* USB_SERIAL_JTAG_SOF_INT_RAW: a host is attached and polls every 1 ms. */
    std::map<u32, u32>::const_iterator it = registers_.find(S3_USB_SOF_CLEARED);
    if (it == registers_.end()) return 2u;
    return u32(elapsed_us() / 1000u) != it->second ? 2u : 0u;
}

bool EspMachine::esp32s3_mmio_read(u32 address, u32 &value)
{
    if (address & 3u) return false;

    /* Shared 512-entry Cache MMU table (0x600c5000 .. 0x600c57fc). */
    if (address >= 0x600c5000u && address < 0x600c5800u) {
        value = stored(registers_, address, 0x4000u);
        return true;
    }

    /* EXTMEM cache controller (0x600c4000 .. 0x600c43fc). */
    if (address >= 0x600c4000u && address < 0x600c4400u) {
        const u32 off = address - 0x600c4000u;
        switch (off) {
        case 0x000: case 0x060: value = stored(registers_, address, 1u); return true;
        case 0x008: case 0x068: case 0x12c: value = stored(registers_, address, 5u); return true;
        case 0x01c: case 0x07c: value = 4u; return true; /* LOCK_DONE */
        case 0x028: value = 8u; return true; /* DCACHE_SYNC_DONE */
        case 0x088: value = 2u; return true; /* ICACHE_SYNC_DONE */
        case 0x034: case 0x040: case 0x094: value = (stored(registers_, address, 0) & ~3u) | 2u; return true;
        case 0x04c: case 0x0a0: value = (stored(registers_, address, 0) & ~8u) | 8u; return true; /* AUTOLOAD_DONE */
        case 0x130: value = 0x00001001u; return true; /* ICACHE & DCACHE IDLE */
        case 0x138: value = stored(registers_, address, 7u); return true;
        case 0x14c: value = stored(registers_, address, 7u); return true;
        case 0x150: case 0x154: {
            const u32 v = stored(registers_, address, 0);
            value = (v & ~4u) | ((v & 1u) ? 4u : 0u); /* FREEZE_DONE tracks FREEZE_ENA */
            return true;
        }
        case 0x158: case 0x15c: case 0x164: value = stored(registers_, address, 1u); return true;
        case 0x3fc: value = stored(registers_, address, 0x02012310u); return true;
        default: value = stored(registers_, address, 0); return true;
        }
    }

    /* SYSTEM (0x600c0000 .. 0x600c0ffc). */
    if (address >= 0x600c0000u && address < 0x600c1000u) {
        const u32 off = address - 0x600c0000u;
        switch (off) {
        case 0x000: value = stored(registers_, address, 4u); return true; /* CORE_1_RESETING */
        case 0x010: value = stored(registers_, address, 0x0cu); return true; /* CPU_PER_CONF */
        case 0x014: value = stored(registers_, address, 1u); return true;
        case 0x018: value = stored(registers_, address, 0xf9c1e06fu); return true;
        case 0x01c: value = stored(registers_, address, 0x00000180u); return true;
        case 0x040: value = stored(registers_, address, 1u); return true;
        case 0x048: value = stored(registers_, address, 3u); return true;
        case 0x05c: value = stored(registers_, address, 1u); return true;
        case 0x060:
            value = (stored(registers_, address, 1u) & ~(0x7fu << 12)) | ((xtal_mhz_ & 0x7fu) << 12);
            return true;
        case 0xffc: value = stored(registers_, address, 0x02101220u); return true;
        default: value = stored(registers_, address, 0); return true;
        }
    }

    /* SPIMEM1 (0x60002000) & SPIMEM0 (0x60003000). */
    if ((address >= 0x60002000u && address < 0x60002400u) ||
        (address >= 0x60003000u && address < 0x60003400u)) {
        const u32 base = address & ~0x3ffu;
        const u32 off = address - base;
        switch (off) {
        case 0x000: case 0x054: value = 0; return true; /* CMD & FSM idle */
        case 0x008: value = stored(registers_, address, 0x002ca000u); return true;
        case 0x00c: value = stored(registers_, address, 0x00000ffcu); return true;
        case 0x010: value = stored(registers_, address, 0x00002c21u); return true;
        case 0x014: value = stored(registers_, address, 0x00030103u); return true;
        case 0x018: value = stored(registers_, address, 0x80000000u); return true;
        case 0x01c: value = stored(registers_, address, 0x5c000007u); return true;
        case 0x020: value = stored(registers_, address, 0x70000000u); return true;
        case 0x034: value = stored(registers_, address, 2u); return true; /* CS1_DIS=1, CS0_DIS=0 */
        case 0x038: value = 0xffffffffu; return true;
        case 0x098: value = stored(registers_, address, 1u); return true;
        case 0x0dc: value = stored(registers_, address, 1u); return true;
        case 0x3fc: value = stored(registers_, address, 0x02007170u); return true;
        default: value = stored(registers_, address, 0); return true;
        }
    }

    /* TIMG0/1 MWDT registers (+0x48 .. +0x64). */
    if ((address >= 0x6001f048u && address <= 0x6001f064u) ||
        (address >= 0x60020048u && address <= 0x60020064u)) {
        if (!update_esp32s3_rtc()) return false;
        const u32 off = address & 0xffu;
        static const u32 wdt_rst[8] = {
            0x0004c000u, 0x00010000u, 26000000u, 0x7ffffffu, 0xfffffu, 0xfffffu, 0u, 0x50d83aa1u
        };
        value = stored(registers_, address, wdt_rst[(off - 0x48u) / 4u]);
        return true;
    }

    /* RTC_CNTL (0x60008000 .. 0x600081fc). */
    if (address >= 0x60008000u && address < 0x60008200u) {
        if (!update_esp32s3_rtc()) return false;
        const u32 off = address - 0x60008000u;
        switch (off) {
        case 0x000: value = stored(registers_, address, 0x1c00a000u); return true;
        case 0x01c: value = stored(registers_, address, 0x28140403u); return true;
        case 0x034: value = stored(registers_, address, 0x00800000u); return true;
        case 0x038: value = stored(registers_, address, 0x00003041u); return true;
        case 0x048: value = stored(registers_, 0x60008044u) & stored(registers_, 0x60008040u); return true;
        case 0x04c: value = 0; return true;
        case 0x074: value = stored(registers_, address, 0x11583218u); return true;
        case 0x078: value = stored(registers_, address, 0x00400000u) & ~0x80000000u; return true; /* SLOW_CLK_NEXT_EDGE self-clears */
        case 0x07c: value = stored(registers_, address, 0x03a96b10u) | (1u << 24); return true; /* REG1P8_READY */
        case 0x088: value = stored(registers_, address, 0x00000925u); return true;
        case 0x090: value = stored(registers_, address, 0x00545010u); return true;
        case 0x094: value = stored(registers_, address, 0xaa805080u); return true;
        case 0x098: value = stored(registers_, address, 0x00023214u); return true;
        case 0x09c: value = stored(registers_, address, 200000u); return true;
        case 0x0a0: value = stored(registers_, address, 80000u); return true;
        case 0x0a4: case 0x0a8: value = stored(registers_, address, 0xfffu); return true;
        case 0x0ac: value = 0; return true;
        case 0x0b0: value = stored(registers_, address, 0x50d83aa1u); return true;
        case 0x0b4: value = stored(registers_, address, 0x84b00000u); return true; /* SWD_AUTO_FEED_EN */
        case 0x0b8: value = stored(registers_, address, 0x8f1d312au); return true;
        case 0x0c0: value = stored(registers_, address, xtal_mhz_ * 0x10001u); return true;
        case 0x0c4: value = stored(registers_, address, 0x4c4b4c4bu); return true;
        case 0x0d0: value = 0x08140000u; return true; /* MAIN_STATE_IN_IDLE | WAIT_END | PLL_ON */
        case 0x1fc: value = stored(registers_, address, 0x02101280u); return true;
        default: value = stored(registers_, address, 0); return true;
        }
    }

    /* EFUSE (0x60007000 .. 0x600071fc). */
    if (address >= 0x60007000u && address < 0x60007200u)
        return s3_efuse_.read(address - 0x60007000u, value);

    /* Flash encryption engine, AES_XTS_* (0x600cc000 .. 0x600cc0ff). */
    if (address >= 0x600cc000u && address < 0x600cc100u)
        return s3_crypt_.read(address - 0x600cc000u, value);

    /* WDEV microsecond clock, TSF timer & hardware RNG (0x60035000 .. 0x600350fc). */
    if (esp32s3_tsf::read(registers_, address, elapsed_us(), value)) {
        update_esp32s3_tsf();
        return true;
    }
    if (address == 0x60035000u) {
        value = u32(elapsed_us());
        return true;
    }
    if (address == 0x6003507cu) {
        random_ ^= random_ << 13;
        random_ ^= random_ >> 17;
        random_ ^= random_ << 5;
        if (!random_) random_ = 0x6d2b79f5u;
        value = random_;
        return true;
    }
    if (address >= 0x60035000u && address < 0x60035100u) {
        value = stored(registers_, address, 0);
        return true;
    }

    /* USB_SERIAL_JTAG (0x60038000 .. 0x60038080, IRQ source 96). */
    if (address >= 0x60038000u && address <= 0x60038080u) {
        const u32 off = address - 0x60038000u;
        switch (off) {
        case 0x00:
            value = usb_rx_.empty() ? 0u : u32(usb_rx_.front());
            if (!usb_rx_.empty()) usb_rx_.pop_front();
            if (usb_rx_.empty()) registers_[0x60038008u] &= ~4u;
            s3_interrupts_.set_source(96u, (stored(registers_, 0x60038008u, 8u) & stored(registers_, 0x60038010u)) != 0);
            return true;
        case 0x04:
            value = 2u | (usb_rx_.empty() ? 0u : 4u); /* SERIAL_IN_EP_DATA_FREE | DATA_AVAIL */
            return true;
        case 0x08: value = stored(registers_, address, 8u) | usb_serial_sof(); return true;
        case 0x0c: value = (stored(registers_, 0x60038008u, 8u) | usb_serial_sof()) & stored(registers_, 0x60038010u); return true;
        case 0x10: value = stored(registers_, address, 0); return true;
        case 0x14: value = 0; return true;
        case 0x18: value = stored(registers_, address, 0x00000249u); return true;
        case 0x80: value = stored(registers_, address, 0x02101270u); return true;
        default: value = stored(registers_, address, 0); return true;
        }
    }

    /* Hardware Crypto Accelerators: AES (0x6003a000), SHA (0x6003b000), RSA/MPI (0x6003c000). */
    if (esp32s3_crypto::handles(address))
        return esp32s3_crypto::read(registers_, address, value);

    /* SYSCON / APB_CTRL (0x60026000 .. 0x600263fc). */
    if (address >= 0x60026000u && address < 0x60026400u) {
        const u32 off = address - 0x60026000u;
        if (off == 0x000u) { value = stored(registers_, address, 0x1u); return true; }
        if (off == 0x004u) { value = stored(registers_, address, 0x00010727u); return true; }
        if (off == 0x008u) { value = stored(registers_, address, 0x7ffu); return true; }
        if (off == 0x014u) { value = stored(registers_, address, 0xfffce030u); return true; }
        if (off == 0x0a8u || off == 0x0b0u) { value = stored(registers_, address, 0x3fffu); return true; }
        if (off == 0x3fcu) { value = stored(registers_, address, 0x02101150u); return true; }
        value = stored(registers_, address, 0);
        return true;
    }

    /* RMT Remote Control Transceiver (0x60016000 .. 0x60016dfc, IRQ source 40). */
    if (address >= 0x60016000u && address < 0x60016e00u) {
        const u32 off = address - 0x60016000u;
        if (off == 0x074u) { value = stored(registers_, 0x60016070u) & stored(registers_, 0x60016078u); return true; }
        if (off == 0x07cu) { value = 0; return true; }
        if (off == 0x0c0u) { value = stored(registers_, address, 0x05000010u); return true; }
        if (off == 0x0ccu) { value = stored(registers_, address, 0x02101111u); return true; }
        value = stored(registers_, address, 0);
        return true;
    }

    /* GP-SPI2 (0x60024000, IRQ 21) & GP-SPI3 (0x60025000, IRQ 22). */
    if (address >= 0x60024000u && address < 0x60026000u) {
        const u32 base = address & ~0xfffu;
        const u32 off = address - base;
        switch (off) {
        case 0x000: value = stored(registers_, address, 0) & 0x0003ffffu; return true;
        case 0x00c: value = stored(registers_, address, 0x80003043u); return true;
        case 0x020: value = stored(registers_, address, 0x0000003eu); return true;
        case 0x030: value = (stored(registers_, address, 0) & 0x1fffffffu) | 3u; return true;
        case 0x034: value = stored(registers_, address, 0) & 0x001fffffu; return true;
        case 0x038: case 0x044: value = 0; return true;
        case 0x03c: value = stored(registers_, address, 0) & 0x001fffffu; return true;
        case 0x040: value = stored(registers_, base + 0x03cu) & stored(registers_, base + 0x034u) & 0x001fffffu; return true;
        case 0x0e0: value = stored(registers_, address, 0x02800000u); return true;
        case 0x0f0: value = stored(registers_, address, 0x02101190u); return true;
        default: value = stored(registers_, address, 0); return true;
        }
    }

    /* TWAI (0x6002b000, IRQ 37). */
    if (address >= 0x6002b000u && address < 0x6002b080u) {
        s3_twai_.read(address & 0x7fu, value);
        s3_interrupts_.set_source(37u, s3_twai_.interrupt());
        return true;
    }

    /* I2C0 (0x60013000, IRQ 42) & I2C1 (0x60027000, IRQ 43). */
    if ((address >= 0x60013000u && address < 0x60013100u) ||
        (address >= 0x60027000u && address < 0x60027100u)) {
        const unsigned idx = address >= 0x60027000u ? 1u : 0u;
        s3_i2c_[idx].read(address & 0xffu, esp32_apb_ticks(), value);
        s3_interrupts_.set_source(42u + idx, s3_i2c_[idx].interrupt());
        return true;
    }

    /* GDMA 5-channel controller (0x6003f000 .. 0x6003f3fc, RX IRQs 66..70, TX IRQs 71..75). */
    if (address >= 0x6003f000u && address < 0x6003f400u) {
        if (address < 0x6003f3c0u) {
            const unsigned ch = (address - 0x6003f000u) / 0xc0u;
            const u32 cbase = 0x6003f000u + ch * 0xc0u;
            const u32 rel = address - cbase;
            switch (rel) {
            case 0x04: value = stored(registers_, address, 0x0cu); return true;
            case 0x08: value = stored(registers_, address, 0); return true;
            case 0x0c: value = stored(registers_, cbase + 0x08u) & stored(registers_, cbase + 0x10u); return true;
            case 0x10: value = stored(registers_, address, 0); return true;
            case 0x14: value = 0; return true;
            case 0x18: value = 0x0f00002au; return true;
            case 0x20: value = (stored(registers_, address, 0x00100000u) & 0x001fffffu) | (1u << 24); return true;
            case 0x48: case 0xa8: value = stored(registers_, address, 0x3fu); return true;
            case 0x60: value = stored(registers_, address, 8u); return true;
            case 0x68: value = stored(registers_, address, 0); return true;
            case 0x6c: value = stored(registers_, cbase + 0x68u) & stored(registers_, cbase + 0x70u); return true;
            case 0x70: value = stored(registers_, address, 0); return true;
            case 0x74: value = 0; return true;
            case 0x78: value = 0x0780002au; return true;
            case 0x80: value = (stored(registers_, address, 0) & 0x000fffffu) | (1u << 23); return true;
            default: value = stored(registers_, address, 0); return true;
            }
        }
        value = stored(registers_, address, address == 0x6003f3fcu ? 0x02101180u : 0u);
        return true;
    }

    /* Synopsys DWC2 USB OTG controller (0x60080000 .. 0x600bffff, IRQ source 38). */
    if (address >= 0x60080000u && address < 0x600c0000u) {
        const u32 off = address - 0x60080000u;
        switch (off) {
        case 0x010: value = (stored(registers_, address, 0) & ~0x80000037u) | 0x80000000u; return true; /* AHBIDLE */
        case 0x024: value = stored(registers_, address, 0x00000100u); return true; /* GRXFSIZ */
        case 0x028: value = stored(registers_, address, 0x01000100u); return true; /* GNPTXFSIZ */
        case 0x040: value = 0x4f54400au; return true; /* GSNPSID (DWC2 4.00a) */
        case 0x044: value = 0x00000000u; return true; /* GHWCFG1 */
        case 0x048: value = 0x224dd930u; return true; /* GHWCFG2 */
        case 0x04c: value = 0x010004b5u; return true; /* GHWCFG3 */
        case 0x050: value = 0x13f0a030u; return true; /* GHWCFG4 */
        case 0x808: value = stored(registers_, address, 0x00000006u); return true; /* DSTS FS */
        default: value = stored(registers_, address, 0); return true;
        }
    }

    /* Bounded S3 system, RF calibration & peripheral configuration blocks. */
    if ((address >= 0x60004f00u && address < 0x60007000u) || /* GPIO_SD, FE2, FE */
        (address >= 0x60008400u && address < 0x60009000u) || /* RTC_IO, SENS, RTC_I2C */
        (address >= 0x60009000u && address < 0x60009100u) || /* IO_MUX */
        (address >= 0x6000e000u && address < 0x6000f000u) || /* REGI2C / analog */
        (address >= 0x60011000u && address < 0x60012000u) || /* BT */
        (address >= 0x60019000u && address < 0x60019200u) || /* LEDC */
        (address >= 0x6001c000u && address < 0x6001e000u) || /* AGC, NRX, BB */
        (address >= 0x60030000u && address < 0x60036000u) || /* RWBLE / WIFI MAC / WDEV */
        (address >= 0x60039000u && address < 0x60039100u) || /* USB_WRAP */
        (address >= 0x60040000u && address < 0x60041000u) || /* APB_SARADC */
        (address >= 0x600c1000u && address < 0x600c2000u) || /* SENSITIVE / PMS */
        (address >= 0x600ce000u && address < 0x600cf000u) || /* ASSIST_DEBUG */
        (address >= 0x600d0000u && address < 0x600d1000u)) { /* WORLD_CNTL */
        if (address >= 0x60009004u && address <= 0x600090c8u) {
            value = stored(registers_, address, 0x00000800u);
            return true;
        }
        if (address == 0x600060a0u) {
            value = stored(registers_, address, 0) & ~0x80000000u; /* PBUS_BUSY = 0 */
            return true;
        }
        if (address == 0x60006174u) {
            value = stored(registers_, address, 0) | 0x00010000u; /* FE IQ_EST_DONE */
            return true;
        }
        if (address == 0x60008850u) {
            /* SENS_SAR_TSENS_CTRL_REG: TSENS_READY=1, nominal 128 code */
            value = stored(registers_, address, 0x00409080u) | (1u << 8);
            return true;
        }
        if (address >= 0x6000e000u && address <= 0x6000e018u) {
            value = stored(registers_, address, 0) & ~(1u << 25); /* REGI2C_RTC_BUSY = 0 */
            return true;
        }
        if (address == 0x6000e040u) {
            /* I2C_MST_ANA_CONF0_REG: I2C_MST_BBPLL_CAL_DONE (BIT 24) */
            value = stored(registers_, address, 0) | (1u << 24);
            return true;
        }
        if (address == 0x6000e04cu) {
            const u32 v = stored(registers_, address, 0);
            value = v | (((v & 3u) == 3u) ? 0x01000000u : 0u);
            return true;
        }
        if (address == 0x6000e050u) {
            /* PWDET / SAR conversion status: DONE[26:24] = 7 */
            value = (stored(registers_, address, 0) & 0x00ffffffu) | 0x07000000u;
            return true;
        }
        if (address >= 0x6000e080u && address <= 0x6000e09cu) {
            value = stored(registers_, address, 0x7ffu);
            return true;
        }
        if (address == 0x6000e0c0u) {
            value = stored(registers_, 0xff830000u + (stored(registers_, 0x6000e0c4u, 0) & 0xffu) * 4u, 0);
            return true;
        }
        if (address == 0x6001c018u) {
            value = stored(registers_, address, 0) | 0x01000000u; /* NOISE_DONE = 1 */
            return true;
        }
        if (address == 0x6001c050u) {
            value = stored(registers_, address, 0xe84u);
            return true;
        }
        if (address == 0x60031004u) {
            value = 0x09001b00u; /* RWBLE v9 BLE_VERSION_REG */
            return true;
        }
        if (address == 0x60033c40u || address == 0x60033ca4u || address == 0x60033cacu) {
            value = 0;
            return true;
        }
        if (address == 0x60033d14u || address == 0x60033d24u) {
            value = stored(registers_, address, 0) | 1u; /* WDEV hal_mac_init ready */
            return true;
        }
        u32 emi_hw = 0;
        if (s3_emi_hw_bits(address, emi_hw)) {
            value = (stored(registers_, address, 0) & 0x0003ffffu) | emi_hw;
            return true;
        }
        value = stored(registers_, address, 0);
        return true;
    }

    return false;
}

bool EspMachine::esp32s3_mmio_write(u32 address, u32 value)
{
    if (address & 3u) return false;
    if (esp32s3_tsf::write(registers_, address, value, elapsed_us())) {
        update_esp32s3_tsf();
        return true;
    }
    rtc_check_apb_ticks_ = rtc_check_us_ = 0;

    /* Shared 512-entry Cache MMU table (0x600c5000 .. 0x600c57fc). */
    if (address >= 0x600c5000u && address < 0x600c5800u) {
        registers_[address] = value & 0xffffu;
        s3_mmu_cache_[(address - 0x600c5000u) / 4u] = value & 0xffffu;
        return true;
    }

    /* EXTMEM cache controller (0x600c4000 .. 0x600c43fc). */
    if (address >= 0x600c4000u && address < 0x600c4400u) {
        const u32 off = address - 0x600c4000u;
        if (off == 0x028u) registers_[address] = 8u;      /* DCACHE_SYNC_DONE */
        else if (off == 0x088u) registers_[address] = 2u; /* ICACHE_SYNC_DONE */
        else if (off == 0x01cu || off == 0x07cu) registers_[address] = 4u;
        else registers_[address] = value;
        if (off == 0x000u || off == 0x060u) s3_cache_control_ = 4u;
        if (off == 0x060u) cache_enabled_ = (value & 1u) != 0;
        return true;
    }

    /* SYSTEM (0x600c0000 .. 0x600c0ffc). */
    if (address >= 0x600c0000u && address < 0x600c1000u) {
        const u32 off = address - 0x600c0000u;
        if (off == 0x000u || off == 0x004u) core_controls_dirty_ = true;
        if (off == 0x024u) {
            if (value & (1u << 1)) esp32s3_crypto::reset_aes(registers_, s3_interrupts_);
            if (value & (1u << 2)) esp32s3_crypto::reset_sha(registers_, s3_interrupts_);
            if (value & (1u << 3)) esp32s3_crypto::reset_rsa(registers_, s3_interrupts_);
            registers_[address] = value;
            return true;
        }
        if (off >= 0x030u && off <= 0x03cu) {
            const unsigned idx = (off - 0x030u) / 4u;
            registers_[address] = value & 1u;
            s3_interrupts_.set_source(79u + idx, (value & 1u) != 0);
            return true;
        }
        if (off == 0x050u) {
            registers_[address] = (value & ~(1u << 8)) | ((value & (1u << 8)) ? (1u << 31) : 0u);
            return true;
        }
        registers_[address] = value;
        if (off == 0x010u || off == 0x060u) {
            const u32 sysclk = stored(registers_, 0x600c0060u, 1u);
            const unsigned sel = (sysclk >> 10) & 3u;
            const unsigned period = stored(registers_, 0x600c0010u, 0x0cu) & 3u;
            unsigned mhz = 80u;
            if (sel == 0u) {
                const unsigned div = (sysclk & 0x3ffu) + 1u;
                mhz = xtal_mhz_ / div;
                if (!mhz) mhz = 1u;
            } else if (sel == 1u) {
                mhz = period == 2u ? 240u : period == 1u ? 160u : 80u;
            } else {
                const unsigned div = (sysclk & 0x3ffu) + 1u;
                mhz = 20u / div;
                if (!mhz) mhz = 1u;
            }
            set_cpu_frequency(mhz);
        }
        return true;
    }

    /* SPIMEM1 (0x60002000) & SPIMEM0 (0x60003000). */
    if ((address >= 0x60002000u && address < 0x60002400u) ||
        (address >= 0x60003000u && address < 0x60003400u)) {
        const u32 base = address & ~0x3ffu;
        const u32 off = address - base;
        if (off == 0x000u) {
            size_t dirty_from = 0, dirty_to = 0;
            const bool manual = base == 0x60002000u && (stored(registers_, 0x600c004cu) & 1u) && s3_crypt_.released();
            const bool ok = spimem_command(registers_, flash_, psram_, base, value, diagnostic_,
                                           manual ? &s3_crypt_ : 0, dirty_from, dirty_to);
            if (dirty_from < dirty_to) s3_crypt_.invalidate(dirty_from, dirty_to);
            return ok;
        }
        if (off == 0x010u) { registers_[address] = value & ~0x80000000u; return true; }
        registers_[address] = value;
        return true;
    }

    /* TIMG0/1 MWDT registers (+0x48 .. +0x64). */
    if ((address >= 0x6001f048u && address <= 0x6001f064u) ||
        (address >= 0x60020048u && address <= 0x60020064u)) {
        if (!update_esp32s3_rtc()) return false;
        const unsigned group = address >= 0x60020000u ? 1u : 0u;
        const u32 base = 0x6001f000u + group * 0x1000u;
        const u32 off = address - base;
        if (off == 0x64u) { registers_[address] = value; return true; }
        if (stored(registers_, base + 0x64u, 0x50d83aa1u) != 0x50d83aa1u) return true;
        if (off != 0x60u) registers_[address] = value;
        if (stored(registers_, base + 0x48u, 0x0004c000u) & 0x80000000u)
            arm_s3_timg_wdt(registers_, group, esp32_apb_ticks(), 0);
        return true;
    }

    /* RTC_CNTL (0x60008000 .. 0x600081fc). */
    if (address >= 0x60008000u && address < 0x60008200u) {
        if (!update_esp32s3_rtc()) return false;
        const u32 off = address - 0x60008000u;
        if (off == 0x000u) {
            core_controls_dirty_ = true;
            if (value & 0x80000000u) request_reset(RESET_DIGITAL, 3u, 3u);
            else if (value & 0x30u) request_reset(RESET_CPU, ((value >> 5) & 1u) | (((value >> 4) & 1u) << 1), 12u);
            registers_[address] = value & 0x7fffffcfu;
            return true;
        }
        if (off == 0x00cu) {
            if (value & 0x80000000u) {
                const u64 ticks = (elapsed_us() - rtc_epoch_us_) * s3_rtc_slow_hz(registers_) / 1000000ull;
                registers_[0x60008010u] = u32(ticks);
                registers_[0x60008014u] = u32(ticks >> 32) & 0xffffu;
            }
            registers_[address] = value & 0x38000000u;
            return true;
        }
        if (off == 0x040u) {
            registers_[address] = value & 0x001fffffu;
            s3_interrupts_.set_source(39u, (stored(registers_, 0x60008044u) & value) != 0);
            return true;
        }
        if (off == 0x04cu) {
            registers_[0x60008044u] &= ~(value & 0x001fffffu);
            s3_interrupts_.set_source(39u, (stored(registers_, 0x60008044u) & stored(registers_, 0x60008040u)) != 0);
            return true;
        }
        if (off >= 0x098u && off <= 0x0acu) {
            if (stored(registers_, 0x600080b0u, 0x50d83aa1u) != 0x50d83aa1u) return true;
            if (off == 0x0acu) {
                if ((value & 0x80000000u) && (stored(registers_, 0x60008098u, 0x00023214u) & 0x80000000u))
                    arm_s3_rtc_wdt(registers_, elapsed_us(), 0);
            } else {
                registers_[address] = value;
                if (stored(registers_, 0x60008098u, 0x00023214u) & 0x80000000u)
                    arm_s3_rtc_wdt(registers_, elapsed_us(), 0);
            }
            return true;
        }
        if (off == 0x0b4u) {
            if (stored(registers_, 0x600080b8u, 0x8f1d312au) != 0x8f1d312au) return true;
            registers_[address] = value & 0xcffe0000u;
            return true;
        }
        if (off == 0x0bcu) core_controls_dirty_ = true;
        registers_[address] = value;
        return true;
    }

    /* EFUSE (0x60007000 .. 0x600071fc). */
    if (address >= 0x60007000u && address < 0x60007200u) {
        s3_efuse_.write(address - 0x60007000u, value);
        s3_interrupts_.set_source(36u, s3_efuse_.interrupt());
        if (s3_efuse_.take_changed()) sync_esp32s3_efuse();
        else if (address == 0x600071d4u && (value & 1u)) sync_esp32s3_efuse();
        return true;
    }

    /* Flash encryption engine, AES_XTS_* (0x600cc000 .. 0x600cc0ff). */
    if (address >= 0x600cc000u && address < 0x600cc100u)
        return s3_crypt_.write(address - 0x600cc000u, value);

    /* Hardware RNG / WDEV_RND block (0x60035000 .. 0x600350fc). */
    if (address >= 0x60035000u && address < 0x60035100u) {
        if (address != 0x6003507cu) registers_[address] = value;
        return true;
    }

    /* USB_SERIAL_JTAG (0x60038000 .. 0x60038080, IRQ source 96). */
    if (address >= 0x60038000u && address <= 0x60038080u) {
        const u32 off = address - 0x60038000u;
        if (off == 0x00u) {
            usb_tx_ += (char)(value & 0xffu);
            usb_console_ = true;
            console_ += (char)(value & 0xffu);
            registers_[0x60038008u] = stored(registers_, 0x60038008u, 8u) | 8u;
        } else if (off == 0x04u) {
            if (value & 1u) registers_[0x60038008u] = stored(registers_, 0x60038008u, 8u) | 8u;
        } else if (off == 0x08u || off == 0x0cu) {
            return false;
        } else if (off == 0x10u) {
            registers_[address] = value & 0xfffu;
        } else if (off == 0x14u) {
            /* The attached host sends a start-of-frame packet every 1 ms. */
            if (value & 2u) registers_[S3_USB_SOF_CLEARED] = u32(elapsed_us() / 1000u);
            registers_[0x60038008u] = stored(registers_, 0x60038008u, 8u) & ~(value & 0xfffu);
            if (!usb_rx_.empty()) registers_[0x60038008u] |= 4u;
        } else {
            registers_[address] = value;
        }
        s3_interrupts_.set_source(96u, (stored(registers_, 0x60038008u, 8u) & stored(registers_, 0x60038010u)) != 0);
        return true;
    }

    /* Hardware Crypto Accelerators: AES (0x6003a000), SHA (0x6003b000), RSA/MPI (0x6003c000). */
    if (esp32s3_crypto::handles(address))
        return esp32s3_crypto::write(*this, registers_, s3_interrupts_, address, value, diagnostic_);

    /* RMT Remote Control Transceiver (0x60016000 .. 0x60016dfc, IRQ source 40). */
    if (address >= 0x60016000u && address < 0x60016e00u) {
        const u32 off = address - 0x60016000u;
        if (off >= 0x020u && off <= 0x02cu) {
            const unsigned ch = (off - 0x020u) / 4u;
            if (value & 1u) registers_[0x60016070u] |= (1u << ch); /* CHn_TX_END_INT_RAW */
            registers_[address] = value & ~0x01800087u;
        } else if (off == 0x074u) {
            return false;
        } else if (off == 0x078u) {
            registers_[address] = value & 0x3fffffffu;
        } else if (off == 0x07cu) {
            registers_[0x60016070u] &= ~value;
        } else if (off == 0x0c4u) {
            if (value & 0x10u) registers_[0x60016070u] |= (value & 0x0fu);
            registers_[address] = value & 0x1fu;
        } else {
            registers_[address] = value;
        }
        s3_interrupts_.set_source(40u, (stored(registers_, 0x60016070u) & stored(registers_, 0x60016078u)) != 0);
        return true;
    }

    /* GP-SPI2 (0x60024000, IRQ 21) & GP-SPI3 (0x60025000, IRQ 22). */
    if (address >= 0x60024000u && address < 0x60026000u) {
        const unsigned idx = address >= 0x60025000u ? 1u : 0u;
        const u32 base = 0x60024000u + idx * 0x1000u;
        const u32 off = address - base;
        if (off == 0x000u) {
            registers_[address] = value & 0x0003ffffu; /* SPI_USR & SPI_UPDATE self-clear */
            if (value & (1u << 24)) {
                registers_[base + 0x03cu] |= (1u << 12); /* SPI_TRANS_DONE_INT_RAW */
                if (stored(registers_, base + 0x030u) & (1u << 28)) {
                    for (unsigned ch = 0; ch < 5; ++ch) {
                        const u32 cbase = 0x6003f000u + ch * 0xc0u;
                        if ((stored(registers_, cbase + 0xa8u, 0x3fu) & 0x3fu) == idx) {
                            registers_[cbase + 0x68u] |= 0x0bu;
                            s3_interrupts_.set_source(71u + ch,
                                (stored(registers_, cbase + 0x68u) & stored(registers_, cbase + 0x70u)) != 0);
                        }
                    }
                }
            }
        } else if (off == 0x030u) {
            registers_[address] = value & 0x1fffffffu;
        } else if (off == 0x034u || off == 0x03cu) {
            registers_[address] = value & 0x001fffffu;
        } else if (off == 0x038u) {
            registers_[base + 0x03cu] &= ~(value & 0x001fffffu);
        } else if (off == 0x040u) {
            return false;
        } else if (off == 0x044u) {
            registers_[base + 0x03cu] |= (value & 0x001fffffu);
        } else if (off == 0x0e0u) {
            registers_[address] = value & ~(1u << 27);
        } else {
            registers_[address] = value;
        }
        s3_interrupts_.set_source(21u + idx,
            (stored(registers_, base + 0x03cu) & stored(registers_, base + 0x034u)) != 0);
        return true;
    }

    /* SYSCON / APB_CTRL (0x60026000 .. 0x600263fc). */
    if (address >= 0x60026000u && address < 0x60026400u) {
        const u32 prev = stored(registers_, address, 0);
        registers_[address] = value;
        if (address == 0x6002600cu && prev != value)
            registers_[0xffff3010u] = stored(registers_, 0xffff3010u) + 1u;
        if (address == 0x60026018u) {
            if (value & 4u) {
                s3_wifi_tx_.reset();
                for (u32 a = 0x60033cd0u; a <= 0x60033d08u; a += 4u) registers_.erase(a);
                registers_.erase(0x60033084u);
                registers_.erase(0x6003308cu);
                registers_.erase(0x60033c34u);
                registers_.erase(0x60033c3cu);
                registers_.erase(0x60033ca0u);
                registers_.erase(0x60033ca8u);
                registers_.erase(0x60033cb0u);
                s3_interrupts_.set_source(0u, false);
            }
            if ((prev ^ value) & 7u)
                registers_[0xffff3010u] = stored(registers_, 0xffff3010u) + 1u;
        }
        return true;
    }

    /* TWAI (0x6002b000, IRQ 37). */
    if (address >= 0x6002b000u && address < 0x6002b080u) {
        s3_twai_.write(address & 0x7fu, value);
        s3_interrupts_.set_source(37u, s3_twai_.interrupt());
        return true;
    }

    /* I2C0 (0x60013000, IRQ 42) & I2C1 (0x60027000, IRQ 43). */
    if ((address >= 0x60013000u && address < 0x60013100u) ||
        (address >= 0x60027000u && address < 0x60027100u)) {
        const unsigned idx = address >= 0x60027000u ? 1u : 0u;
        s3_i2c_[idx].write(address & 0xffu, esp32_apb_ticks(), value);
        s3_interrupts_.set_source(42u + idx, s3_i2c_[idx].interrupt());
        return true;
    }

    /* GDMA 5-channel controller (0x6003f000 .. 0x6003f3fc, RX IRQs 66..70, TX IRQs 71..75). */
    if (address >= 0x6003f000u && address < 0x6003f400u) {
        if (address < 0x6003f3c0u) {
            const unsigned ch = (address - 0x6003f000u) / 0xc0u;
            const u32 cbase = 0x6003f000u + ch * 0xc0u;
            const u32 rel = address - cbase;
            if (rel == 0x0cu || rel == 0x18u || rel == 0x6cu || rel == 0x78u) return false;
            if (rel == 0x08u || rel == 0x10u) {
                registers_[address] = value & 0x3ffu;
                s3_interrupts_.set_source(66u + ch, (stored(registers_, cbase + 0x08u) & stored(registers_, cbase + 0x10u)) != 0);
                return true;
            }
            if (rel == 0x14u) {
                registers_[cbase + 0x08u] &= ~(value & 0x3ffu);
                s3_interrupts_.set_source(66u + ch, (stored(registers_, cbase + 0x08u) & stored(registers_, cbase + 0x10u)) != 0);
                return true;
            }
            if (rel == 0x20u) {
                registers_[address] = value & 0x001fffffu;
                if (value & 0x00c00000u) {
                    const u32 desc = (value & 0xfffffu) ? (0x3fc00000u | (value & 0xfffffu)) : 0u;
                    if (!esp32s3_crypto::gdma_link_start(registers_, ch, true, desc)) {
                        if (desc) registers_[cbase + 0x28u] = desc;
                        registers_[cbase + 0x08u] |= 3u;
                        s3_interrupts_.set_source(66u + ch, (stored(registers_, cbase + 0x08u) & stored(registers_, cbase + 0x10u)) != 0);
                    }
                }
                return true;
            }
            if (rel == 0x68u || rel == 0x70u) {
                registers_[address] = value & 0xffu;
                s3_interrupts_.set_source(71u + ch, (stored(registers_, cbase + 0x68u) & stored(registers_, cbase + 0x70u)) != 0);
                return true;
            }
            if (rel == 0x74u) {
                registers_[cbase + 0x68u] &= ~(value & 0xffu);
                s3_interrupts_.set_source(71u + ch, (stored(registers_, cbase + 0x68u) & stored(registers_, cbase + 0x70u)) != 0);
                return true;
            }
            if (rel == 0x80u) {
                registers_[address] = value & 0x000fffffu;
                if (value & 0x00600000u) {
                    u32 desc = (value & 0xfffffu) ? (0x3fc00000u | (value & 0xfffffu)) : 0u;
                    if (!esp32s3_crypto::gdma_link_start(registers_, ch, false, desc)) {
                        u32 eof_desc = desc;
                        for (unsigned step = 0; step < 64 && desc; ++step) {
                            u32 w0 = 0, next = 0;
                            eof_desc = desc;
                            if (!read(desc, 4, w0, false) || (w0 & 0x40000000u)) break;
                            if (!read(desc + 8u, 4, next, false)) break;
                            desc = next;
                        }
                        if (eof_desc) registers_[cbase + 0x88u] = eof_desc;
                        registers_[cbase + 0x68u] |= 0x0bu;
                        s3_interrupts_.set_source(71u + ch, (stored(registers_, cbase + 0x68u) & stored(registers_, cbase + 0x70u)) != 0);
                    }
                }
                return true;
            }
        }
        registers_[address] = value;
        return true;
    }

    /* Synopsys DWC2 USB OTG controller (0x60080000 .. 0x600bffff, IRQ source 38). */
    if (address >= 0x60080000u && address < 0x600c0000u) {
        const u32 off = address - 0x60080000u;
        if (off == 0x010u) registers_[address] = value & ~0x80000037u; /* CSFTRST/FFLSH self-clear */
        else if (off == 0x014u) registers_[address] = stored(registers_, address, 0) & ~value;
        else if (off < 0x040u || off > 0x050u) registers_[address] = value;
        const bool gahb_gie = (stored(registers_, 0x60080008u, 0) & 1u) != 0;
        const bool irq = gahb_gie && (stored(registers_, 0x60080014u, 0) & stored(registers_, 0x60080018u, 0)) != 0;
        s3_interrupts_.set_source(38u, irq);
        return true;
    }

    /* Bounded S3 system, RF calibration & peripheral configuration blocks. */
    if ((address >= 0x60004f00u && address < 0x60007000u) ||
        (address >= 0x60008400u && address < 0x60009000u) ||
        (address >= 0x60009000u && address < 0x60009100u) ||
        (address >= 0x6000e000u && address < 0x6000f000u) ||
        (address >= 0x60011000u && address < 0x60012000u) ||
        (address >= 0x60019000u && address < 0x60019200u) ||
        (address >= 0x6001c000u && address < 0x6001e000u) ||
        (address >= 0x60030000u && address < 0x60036000u) ||
        (address >= 0x60039000u && address < 0x60039100u) ||
        (address >= 0x60040000u && address < 0x60041000u) ||
        (address >= 0x600c1000u && address < 0x600c2000u) ||
        (address >= 0x600ce000u && address < 0x600cf000u) ||
        (address >= 0x600d0000u && address < 0x600d1000u)) {
        if (address >= 0x6000e000u && address <= 0x6000e018u) {
            const unsigned block = value & 0xffu;
            const unsigned reg = (value >> 8) & 0xffu;
            const u32 cell = 0xff820000u + (block << 8) + reg * 4u;
            if (value & (1u << 24)) {
                registers_[cell] = (value >> 16) & 0xffu;
                registers_[address] = value & ~(1u << 25);
            } else {
                u8 d = (u8)stored(registers_, cell, block == 0x63u && reg == 0u ? 0x17u : 0u);
                if (block == 0x61u && reg == 3u) d = 0x09u;
                else if (block == 0x62u && reg == 7u) d = 0x80u;
                else if (block == 0x6au && reg == 5u) d = 0x20u;
                registers_[address] = (value & 0xfc00ffffu) | (u32(d) << 16);
            }
            return true;
        }
        if (address == 0x6000e0c4u) {
            const u32 prev = stored(registers_, address, 0);
            if ((value & 0x200u) && !(prev & 0x200u))
                registers_[0xff830000u + (value & 0xffu) * 4u] = stored(registers_, 0x6000e148u, 0);
            if (value & 0x100u) {
                const u32 freq_idx = (value >> 1) & 0x7fu;
                registers_[0x6000e170u] = (stored(registers_, 0x6000e170u, 0) & ~(0x7fu << 17)) | (freq_idx << 17);
                registers_[0xffff3010u] = stored(registers_, 0xffff3010u) + 1u;
            } else if ((prev ^ value) & 0x00ff0000u) {
                registers_[0xffff3010u] = stored(registers_, 0xffff3010u) + 1u;
            }
            registers_[address] = value & ~0x100u;
            return true;
        }
        if (address == 0x6000e150u || address == 0x6001c080u ||
            address == 0x6001d000u || address == 0x60033400u) {
            if (stored(registers_, address, 0) != value)
                registers_[0xffff3010u] = stored(registers_, 0xffff3010u) + 1u;
            registers_[address] = value;
            return true;
        }
        /* WDEV Wi-Fi MAC DMA & interrupt control (0x60033000 .. 0x60034fff). */
        if (address == 0x60033088u) {
            registers_[address] = value;
            if (value >= 0x3fc88000u && value < 0x3fd00000u) {
                registers_[0x6003308cu] = value;
                registers_[0xffff3010u] = stored(registers_, 0xffff3010u) + 1u;
            }
            return true;
        }
        if (address == 0x60033084u) {
            registers_[address] = value & ~1u;
            if ((value & 0x80000001u) == 0x80000001u && stored(registers_, 0x6003308cu) < 0x3fc88000u) {
                u32 last = stored(registers_, 0x60033090u);
                if (last && last < 0x3fc00000u) last = 0x3fc00000u | (last & 0xfffffu);
                u32 next = 0;
                if (last >= 0x3fc88000u && last < 0x3fd00000u && read(last + 8u, 4, next, false) &&
                    next >= 0x3fc88000u && next < 0x3fd00000u)
                    registers_[0x6003308cu] = next;
            }
            registers_[0xffff3010u] = stored(registers_, 0xffff3010u) + 1u;
            return true;
        }
        if (address == 0x60033c34u) {
            registers_[address] = value;
            s3_interrupts_.set_source(0u, (stored(registers_, 0x60033c3cu) & value) != 0);
            return true;
        }
        if (address == 0x60033c3cu) {
            registers_[address] = value;
            s3_interrupts_.set_source(0u, (value & stored(registers_, 0x60033c34u)) != 0);
            return true;
        }
        if (address == 0x60033c40u) {
            registers_[0x60033c3cu] = stored(registers_, 0x60033c3cu) & ~value;
            registers_[address] = 0u;
            s3_interrupts_.set_source(0u, (stored(registers_, 0x60033c3cu) & stored(registers_, 0x60033c34u)) != 0);
            return true;
        }
        if (address == 0x60033ca0u) {
            registers_[address] = (value & ~0x2000u) | (s3_wifi_tx_.pending() ? 0x2000u : 0u);
            return true;
        }
        if (address == 0x60033ca4u) {
            registers_[0x60033ca8u] = stored(registers_, 0x60033ca8u) & ~value;
            registers_[address] = 0u;
            return true;
        }
        if (address == 0x60033cacu) {
            registers_[0x60033cb0u] = stored(registers_, 0x60033cb0u) & ~value;
            registers_[address] = 0u;
            return true;
        }
        if (address == 0x60033cb0u) return true; /* read-only TX completion bitmap */
        if (address >= 0x60033cd0u && address <= 0x60033d08u && ((0x60033d08u - address) & 7u) == 0u) {
            if (!s3_wifi_tx_.write(*this, registers_, address, value, wifi_air_if_ready(),
                                   elapsed_us(), &diagnostic_))
                return false;
            s3_interrupts_.set_source(0u, (stored(registers_, 0x60033c3cu) & stored(registers_, 0x60033c34u)) != 0);
            return true;
        }
        /* RivieraWaves RWBLE v9 master clock, control & EMI mapper (0x60031000 .. 0x600313fc). */
        if (address >= 0x60031000u && address < 0x60031400u) {
            u32 emi_hw = 0;
            if (s3_emi_hw_bits(address, emi_hw)) {
                registers_[address] = (value & 0x0003ffffu) | emi_hw;
                return true;
            }
            if (address == 0x60031000u) {
                if (value & 0x40000000u) {
                    registers_[0x6003101cu] = 0u;
                    registers_[0x60031020u] = 624u;
                }
                registers_[address] = value & ~0xc0000000u;
            } else if (address == 0x60031018u) {
                registers_[0x60031010u] = stored(registers_, 0x60031010u, 0) & ~value;
            } else if (address == 0x6003101cu) {
                if (value & 0x80000000u) {
                    const u64 now = elapsed_us(), slots = now / 625ull;
                    const u32 fine = u32(now % 625ull);
                    const u32 base = u32((slots * 2ull + (fine * 2u) / 625u) & 0x0fffffffu);
                    value = (value & 0x70000000u) | base;
                    registers_[0x60031020u] = 624u - fine;
                }
                registers_[address] = value;
            } else if (address == 0x60031030u) {
                registers_[address] = value & ~0x80008018u;
            } else if (address == 0x600310b0u) {
                if (value & 1u) registers_[0x60031010u] = stored(registers_, 0x60031010u, 0) | 8u;
                registers_[address] = value & ~1u;
            } else {
                registers_[address] = value;
            }
            const bool ble_irq = (stored(registers_, 0x6003100cu) & stored(registers_, 0x60031010u)) != 0;
            s3_interrupts_.set_source(4u, ble_irq);
            s3_interrupts_.set_source(8u, ble_irq);
            return true;
        }
        const bool iomux = address >= 0x60009000u && address < 0x60009100u;
        if (iomux) update_gpio_interrupts();
        registers_[address] = value;
        if (iomux) update_gpio_interrupts();
        return true;
    }

    return false;
}
