#include "esp32s3/esp32s3_tsf.h"

namespace esp32s3_tsf {
namespace {
const u32 LATCH = 0x6003500cu, LOAD_LO = 0x60035010u, LOAD_HI = 0x60035014u;
const u32 READ_LO = 0x60035018u, READ_HI = 0x6003501cu;
const u32 CONTROL = 0x6003505cu, TARGET = 0x60035060u;
const u32 ENABLE = 0x60035110u, STATUS = 0x60035118u, CLEAR = 0x6003511cu;
/* Emulator state lives outside the guest register window. Digital reset
 * clears it with the other WDEV registers, while a CPU reset retains it. */
const u32 DEADLINE = 0xffff2300u, OFFSET = 0xffff2340u, LATCH_VALID = 0xffff2360u;

u32 reg(const Registers &r, u32 address)
{
    Registers::const_iterator it = r.find(address);
    return it == r.end() ? 0u : it->second;
}

u64 pair(const Registers &r, u32 address)
{
    return reg(r, address) | (u64(reg(r, address + 4u)) << 32);
}

void pair(Registers &r, u32 address, u64 value)
{
    r[address] = u32(value);
    r[address + 4u] = u32(value >> 32);
}

u64 counter(const Registers &r, unsigned index, u64 now)
{
    return now + pair(r, OFFSET + 8u * index);
}

void arm(Registers &r, unsigned index, u64 now)
{
    const u32 key = DEADLINE + 8u * index;
    if (!(reg(r, CONTROL + 8u * index) & 0x80000000u)) {
        r.erase(key);
        r.erase(key + 4u);
        return;
    }
    /* The target compares the low 32 bits of the station TSF counter.
     * Unsigned subtraction preserves targets across its 71-minute wrap. */
    pair(r, key, now + u32(reg(r, TARGET + 8u * index) - u32(counter(r, 0u, now))));
}
}

bool handles(u32 address)
{
    return !(address & 3u) &&
        ((address >= LATCH && address <= READ_HI) ||
         (address >= CONTROL && address <= TARGET + 24u) ||
         address == ENABLE || address == STATUS || address == CLEAR);
}

void advance(Registers &r, u64 now)
{
    for (unsigned i = 0; i < 4u; ++i) {
        const u32 key = DEADLINE + 8u * i;
        if (r.find(key) == r.end() || pair(r, key) > now) continue;
        r[STATUS] = reg(r, STATUS) | (0x100u >> i);
        /* A comparator produces one event per programming operation. The
         * enable bit remains software-controlled, as in the ESP-IDF HAL. */
        r.erase(key);
        r.erase(key + 4u);
    }
}

bool next_event(const Registers &r, u64 &deadline)
{
    bool found = false;
    for (unsigned i = 0; i < 4u; ++i) {
        const u32 key = DEADLINE + 8u * i;
        if (r.find(key) == r.end()) continue;
        const u64 candidate = pair(r, key);
        if (!found || candidate < deadline) deadline = candidate;
        found = true;
    }
    return found;
}

bool interrupt_pending(const Registers &r)
{
    return (reg(r, STATUS) & reg(r, ENABLE)) != 0;
}

bool read(Registers &r, u32 address, u64 now, u32 &value)
{
    if (!handles(address)) return false;
    advance(r, now);
    if (address == CLEAR) value = 0u;
    else if ((address == READ_LO || address == READ_HI) && !reg(r, LATCH_VALID)) {
        const u64 current = counter(r, 0u, now);
        value = address == READ_LO ? u32(current) : u32(current >> 32);
    } else value = reg(r, address);
    return true;
}

bool write(Registers &r, u32 address, u32 value, u64 now)
{
    if (!handles(address)) return false;
    advance(r, now);
    if (address == STATUS || address == READ_LO || address == READ_HI) return true;
    if (address == CLEAR) {
        r[STATUS] = reg(r, STATUS) & ~value;
        return true;
    }
    const u32 previous = reg(r, address);
    r[address] = value;
    if (address == LATCH) {
        const u32 rising = value & ~previous;
        for (unsigned i = 0; i < 4u; ++i) {
            if (rising & (0x10u << i)) {
                pair(r, OFFSET + 8u * i, pair(r, LOAD_LO) - now);
                if (!i) for (unsigned j = 0; j < 4u; ++j) arm(r, j, now);
            }
            if (rising & (1u << i)) {
                pair(r, READ_LO, counter(r, i, now));
                r[LATCH_VALID] = 1u;
            }
        }
        /* Counter load commands are strobes. Read-latch selectors are
         * cleared explicitly by hal_get_tsf_time/tsf_hal_get_counter_value. */
        r[LATCH] &= ~0xf0u;
    } else if (address >= CONTROL && address <= TARGET + 24u) {
        const unsigned index = (address - CONTROL) / 8u;
        if ((address - CONTROL) & 4u) arm(r, index, now);
        else if ((value ^ previous) & 0x80000000u) arm(r, index, now);
    }
    advance(r, now);
    return true;
}
}
