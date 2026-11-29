#include "esp32s3/esp32s3_interrupts.h"
#include <string.h>

namespace {
const u64 MASK52 = (u64(1) << 52) - 1;
const u64 MASK54 = (u64(1) << 54) - 1;
const u32 TIMG_EN = 0x80000000u, TIMG_INC = 0x40000000u, TIMG_AUTORELOAD = 0x20000000u;
const u32 TIMG_ALARM = 0x400u, TIMG_XTAL = 0x200u;
const u32 LEVEL_IRQS = 0x8fbe333fu, EDGE_IRQS = 0x50400400u, NMI_IRQ = 0x00004000u;

unsigned timg_divider(u32 config) {
    unsigned d = (config >> 13) & 0xffffu;
    return !d ? 65536u : (d < 2u ? 2u : d);
}

unsigned irq_level(unsigned irq) {
    static const u32 masks[8] = {0, 0x000637ffu, 0x00380000u, 0x28c08800u, 0x53000000u, 0x84010000u, 0, 0x00004000u};
    for (unsigned n = 1; n < 8; ++n) if (masks[n] & (1u << irq)) return n;
    return 0;
}

bool decode_matrix(u32 address, unsigned &core, u32 &offset) {
    if (address >= 0x600c2000u && address < 0x600c2800u) { core = 0; offset = address - 0x600c2000u; }
    else if (address >= 0x600c2800u && address < 0x600c3000u) { core = 1; offset = address - 0x600c2800u; }
    else return false;
    return !(offset & 3) && (offset <= 0x19cu || offset == 0x7fcu);
}

bool decode_systimer(u32 address, u32 &offset) {
    if (address < 0x60023000u || address >= 0x60023100u || (address & 3)) return false;
    offset = address - 0x60023000u;
    return offset <= 0x88u || offset == 0xfcu;
}

bool decode_timg(u32 address, unsigned &group, u32 &offset) {
    if (address >= 0x6001f000u && address < 0x6001f100u) group = 0;
    else if (address >= 0x60020000u && address < 0x60020100u) group = 1;
    else return false;
    offset = address - (0x6001f000u + group * 0x1000u);
    if (offset & 3) return false;
    /* +0x48..+0x64 are MWDT registers handled by esp32s3_mmio. */
    return offset <= 0x44u || offset == 0x68u || offset == 0x6cu ||
           (offset >= 0x70u && offset <= 0x80u) || offset == 0xf8u || offset == 0xfcu;
}
} // namespace

Esp32s3Interrupts::Esp32s3Interrupts(XtensaCpu &cpu0) {
    cpus_[0] = &cpu0;
    cpus_[1] = 0;
    reset();
}

void Esp32s3Interrupts::attach_cpu(unsigned core, XtensaCpu *cpu) {
    if (core >= 2 || cpus_[core] == cpu) return;
    if (cpus_[core]) {
        for (unsigned i = 0; i < 32; ++i)
            if ((LEVEL_IRQS | EDGE_IRQS | NMI_IRQ) & (1u << i)) cpus_[core]->set_irq(i, false);
    }
    cpus_[core] = cpu;
    previous_edges_[core] = 0;
    route();
}

void Esp32s3Interrupts::reset() {
    observed_apb_ = synced_apb_ = 0;
    observed_sys_ = synced_sys_ = 0;
    next_apb_ = next_sys_ = ~u64(0);

    memset(timg_, 0, sizeof(timg_));
    for (unsigned g = 0; g < 2; ++g) {
        for (unsigned t = 0; t < 2; ++t) timg_[g][t].config = 0x60002000u;
        timg_ena_[g] = timg_raw_[g] = timg_regclk_[g] = 0;
        timg_date_[g] = 0x02003431u;
        rtccali_cfg_[g] = 0x0001b000u; /* START_CYCLING | RDY */
        rtccali_cfg1_[g] = u32((40000000ull / 136000ull) << 7) | 1u;
        rtccali_cfg2_[g] = 0xffffff98u;
    }

    systimer_conf_ = 0x46000000u; /* UNIT0_WORK_EN | UNIT1_CORE0/1_STALL_EN */
    systimer_date_ = 0x02012011u;
    systimer_op_[0] = systimer_op_[1] = 0;
    systimer_counter_[0] = systimer_counter_[1] = 0;
    systimer_captured_[0] = systimer_captured_[1] = 0;
    systimer_load_[0] = systimer_load_[1] = 0;
    for (unsigned i = 0; i < 3; ++i) {
        systimer_target_[i] = systimer_real_target_[i] = 0;
        systimer_target_conf_[i] = 0;
        systimer_target_armed_[i] = false;
    }
    systimer_ena_ = systimer_raw_ = 0;

    memset(matrix_, 16, sizeof(matrix_));
    memset(sources_, 0, sizeof(sources_));
    matrix_clk_[0] = matrix_clk_[1] = 1;
    matrix_date_[0] = matrix_date_[1] = 0x02012300u;
    previous_edges_[0] = previous_edges_[1] = 0;
    for (unsigned core = 0; core < 2; ++core) if (cpus_[core]) {
        for (unsigned i = 0; i < 32; ++i)
            if ((LEVEL_IRQS | EDGE_IRQS | NMI_IRQ) & (1u << i)) cpus_[core]->set_irq(i, false);
    }
}

bool Esp32s3Interrupts::handles(u32 address) const {
    unsigned a;
    u32 offset;
    return decode_matrix(address, a, offset) || decode_systimer(address, offset) || decode_timg(address, a, offset);
}

void Esp32s3Interrupts::route() {
    for (unsigned core = 0; core < 2; ++core) if (cpus_[core]) {
        u32 routed = 0;
        for (unsigned s = 0; s < SOURCE_COUNT; ++s)
            if (sources_[core][s]) routed |= (1u << (matrix_[core][s] & 31));
        for (unsigned i = 0; i < 32; ++i) {
            const u32 bit = 1u << i;
            if (LEVEL_IRQS & bit) cpus_[core]->set_irq(i, (routed & bit) != 0);
            else if (((EDGE_IRQS | NMI_IRQ) & bit) && (routed & bit) && !(previous_edges_[core] & bit))
                cpus_[core]->set_irq(i, true);
        }
        previous_edges_[core] = routed & (EDGE_IRQS | NMI_IRQ);
    }
}

void Esp32s3Interrupts::set_source(unsigned source, bool active) {
    if (source >= SOURCE_COUNT || (sources_[0][source] == active && sources_[1][source] == active)) return;
    sources_[0][source] = sources_[1][source] = active;
    route();
}

void Esp32s3Interrupts::set_core_source(unsigned core, unsigned source, bool active) {
    if (core >= 2 || source >= SOURCE_COUNT || sources_[core][source] == active) return;
    sources_[core][source] = active;
    route();
}

void Esp32s3Interrupts::raise_timg_wdt(unsigned group) {
    if (group >= 2) return;
    timg_raw_[group] |= 4u;
    update_timer_sources();
}

void Esp32s3Interrupts::arm_systimer_target(unsigned index) {
    if (index >= 3) return;
    const unsigned unit = (systimer_target_conf_[index] >> 31) & 1u;
    if (systimer_target_conf_[index] & (1u << 30)) {
        u64 period = systimer_target_conf_[index] & 0x03ffffffull;
        if (!period) period = 1;
        systimer_real_target_[index] = (systimer_counter_[unit] + period) & MASK52;
    } else {
        systimer_real_target_[index] = systimer_target_[index] & MASK52;
    }
    systimer_target_armed_[index] = (systimer_conf_ & (1u << (24 - index))) != 0;
}

void Esp32s3Interrupts::update_timer_sources() {
    bool changed = false;
    for (unsigned g = 0; g < 2; ++g) {
        const u32 active = timg_raw_[g] & timg_ena_[g];
        for (unsigned b = 0; b < 3; ++b) {
            const unsigned src = 50u + g * 3u + b;
            const bool level = (active & (1u << b)) != 0;
            for (unsigned c = 0; c < 2; ++c) {
                changed = changed || sources_[c][src] != level;
                sources_[c][src] = level;
            }
        }
    }
    const u32 sys_active = systimer_raw_ & systimer_ena_;
    for (unsigned t = 0; t < 3; ++t) {
        const unsigned src = 57u + t;
        const bool level = (sys_active & (1u << t)) != 0;
        for (unsigned c = 0; c < 2; ++c) {
            changed = changed || sources_[c][src] != level;
            sources_[c][src] = level;
        }
    }
    if (changed) route();
}

void Esp32s3Interrupts::advance(u64 apb_ticks, u64 systimer_ticks, unsigned xtal_mhz, unsigned apb_mhz) {
    observed_apb_ = apb_ticks;
    observed_sys_ = systimer_ticks;
    if (apb_ticks < synced_apb_ || apb_ticks >= next_apb_ ||
        systimer_ticks < synced_sys_ || systimer_ticks >= next_sys_)
        synchronize(apb_ticks, systimer_ticks, xtal_mhz, apb_mhz);
}

void Esp32s3Interrupts::synchronize(u64 apb_ticks, u64 systimer_ticks, unsigned xtal_mhz, unsigned apb_mhz) {
    const u64 sys_dt = systimer_ticks >= synced_sys_ ? systimer_ticks - synced_sys_ : 0;
    observed_apb_ = synced_apb_ = apb_ticks;
    observed_sys_ = synced_sys_ = systimer_ticks;
    if (!apb_mhz) apb_mhz = 80;
    if (!xtal_mhz) xtal_mhz = 40;

    /* Advance SYSTIMER units and evaluate comparators. */
    const u64 before_unit[2] = { systimer_counter_[0], systimer_counter_[1] };
    for (unsigned u = 0; u < 2; ++u) {
        if (systimer_conf_ & (1u << (30 - u)))
            systimer_counter_[u] = (systimer_counter_[u] + sys_dt) & MASK52;
    }
    for (unsigned t = 0; t < 3; ++t) {
        if (!systimer_target_armed_[t] || !(systimer_conf_ & (1u << (24 - t)))) continue;
        const unsigned u = (systimer_target_conf_[t] >> 31) & 1u;
        if (!(systimer_conf_ & (1u << (30 - u)))) continue;
        const u64 before = before_unit[u];
        const u64 past_diff = (before - systimer_real_target_[t]) & MASK52;
        const u64 distance = past_diff < (u64(1) << 50) ? 0 : ((systimer_real_target_[t] - before) & MASK52);
        if (distance <= sys_dt) {
            systimer_raw_ |= (1u << t);
            if (systimer_target_conf_[t] & (1u << 30)) {
                u64 period = systimer_target_conf_[t] & 0x03ffffffull;
                if (!period) period = 1;
                const u64 rem = sys_dt - distance;
                const u64 skips = rem / period + 1;
                systimer_real_target_[t] = (systimer_real_target_[t] + skips * period) & MASK52;
            } else {
                systimer_target_armed_[t] = false;
            }
        }
    }

    /* Advance TIMG0/1 T0 & T1 54-bit counters. */
    for (unsigned g = 0; g < 2; ++g) {
        for (unsigned idx = 0; idx < 2; ++idx) {
            TimgTimer &tm = timg_[g][idx];
            const u64 elapsed_apb = apb_ticks >= tm.last_apb ? apb_ticks - tm.last_apb : 0;
            tm.last_apb = apb_ticks;
            if (!(tm.config & TIMG_EN)) continue;
            const unsigned src_mhz = (tm.config & TIMG_XTAL) ? xtal_mhz : apb_mhz;
            const u64 div = u64(timg_divider(tm.config)) * apb_mhz;
            const u64 scaled = elapsed_apb * src_mhz;
            u64 whole = scaled / div;
            tm.phase += scaled % div;
            whole += tm.phase / div;
            tm.phase %= div;
            const bool up = (tm.config & TIMG_INC) != 0;
            const u64 distance = up ? ((tm.alarm - tm.counter) & MASK54) : ((tm.counter - tm.alarm) & MASK54);
            if ((tm.config & TIMG_ALARM) && distance <= whole) {
                timg_raw_[g] |= (1u << idx);
                if (tm.config & TIMG_AUTORELOAD) {
                    tm.counter = tm.load & MASK54;
                    whole -= distance;
                } else {
                    tm.config &= ~TIMG_ALARM;
                }
            }
            tm.counter = (tm.counter + (up ? whole : (MASK54 + 1 - (whole & MASK54)))) & MASK54;
        }
    }

    update_timer_sources();
    schedule_next(apb_ticks, systimer_ticks, xtal_mhz, apb_mhz);
}

void Esp32s3Interrupts::schedule_next(u64 apb_ticks, u64 systimer_ticks, unsigned xtal_mhz, unsigned apb_mhz) {
    if (!apb_mhz) apb_mhz = 80;
    if (!xtal_mhz) xtal_mhz = 40;
    u64 nearest_sys = ~u64(0);
    for (unsigned t = 0; t < 3; ++t) {
        if (!systimer_target_armed_[t] || !(systimer_conf_ & (1u << (24 - t)))) continue;
        const unsigned u = (systimer_target_conf_[t] >> 31) & 1u;
        if (!(systimer_conf_ & (1u << (30 - u)))) continue;
        const u64 now_c = systimer_counter_[u];
        const u64 past_diff = (now_c - systimer_real_target_[t]) & MASK52;
        const u64 dist = past_diff < (u64(1) << 50) ? 1 : ((systimer_real_target_[t] - now_c) & MASK52);
        const u64 d = dist ? dist : 1;
        if (d < nearest_sys) nearest_sys = d;
    }
    next_sys_ = nearest_sys > ~u64(0) - systimer_ticks ? ~u64(0) : systimer_ticks + nearest_sys;

    u64 nearest_apb = ~u64(0);
    for (unsigned g = 0; g < 2; ++g) {
        for (unsigned idx = 0; idx < 2; ++idx) {
            const TimgTimer &tm = timg_[g][idx];
            if ((tm.config & (TIMG_EN | TIMG_ALARM)) != (TIMG_EN | TIMG_ALARM)) continue;
            const bool up = (tm.config & TIMG_INC) != 0;
            const u64 distance = up ? ((tm.alarm - tm.counter) & MASK54) : ((tm.counter - tm.alarm) & MASK54);
            const unsigned src_mhz = (tm.config & TIMG_XTAL) ? xtal_mhz : apb_mhz;
            const u64 div = u64(timg_divider(tm.config)) * apb_mhz;
            if (distance > ~u64(0) / div) continue;
            u64 need = distance * div;
            need = need > tm.phase ? need - tm.phase : 1;
            u64 apb_d = (need + src_mhz - 1) / src_mhz;
            if (!apb_d) apb_d = 1;
            if (apb_d < nearest_apb) nearest_apb = apb_d;
        }
    }
    next_apb_ = nearest_apb > ~u64(0) - apb_ticks ? ~u64(0) : apb_ticks + nearest_apb;
}

bool Esp32s3Interrupts::read(u32 address, u64 apb_ticks, u64 systimer_ticks,
                             unsigned xtal_mhz, unsigned apb_mhz, u32 &value) {
    unsigned core, group;
    u32 offset;
    if (!handles(address)) return false;
    synchronize(apb_ticks, systimer_ticks, xtal_mhz, apb_mhz);

    if (decode_matrix(address, core, offset)) {
        if (offset <= 0x188u) { value = matrix_[core][offset / 4]; return true; }
        if (offset >= 0x18cu && offset <= 0x198u) {
            const unsigned word = (offset - 0x18cu) / 4;
            const unsigned first = word * 32;
            value = 0;
            for (unsigned i = first; i < first + 32 && i < SOURCE_COUNT; ++i)
                if (sources_[core][i]) value |= (1u << (i - first));
            return true;
        }
        if (offset == 0x19cu) { value = matrix_clk_[core]; return true; }
        if (offset == 0x7fcu) { value = matrix_date_[core]; return true; }
        return false;
    }

    if (decode_systimer(address, offset)) {
        switch (offset) {
        case 0x00: value = systimer_conf_; return true;
        case 0x04: value = systimer_op_[0]; return true;
        case 0x08: value = systimer_op_[1]; return true;
        case 0x0c: value = u32((systimer_load_[0] >> 32) & 0xfffffu); return true;
        case 0x10: value = u32(systimer_load_[0]); return true;
        case 0x14: value = u32((systimer_load_[1] >> 32) & 0xfffffu); return true;
        case 0x18: value = u32(systimer_load_[1]); return true;
        case 0x1c: value = u32((systimer_target_[0] >> 32) & 0xfffffu); return true;
        case 0x20: value = u32(systimer_target_[0]); return true;
        case 0x24: value = u32((systimer_target_[1] >> 32) & 0xfffffu); return true;
        case 0x28: value = u32(systimer_target_[1]); return true;
        case 0x2c: value = u32((systimer_target_[2] >> 32) & 0xfffffu); return true;
        case 0x30: value = u32(systimer_target_[2]); return true;
        case 0x34: value = systimer_target_conf_[0]; return true;
        case 0x38: value = systimer_target_conf_[1]; return true;
        case 0x3c: value = systimer_target_conf_[2]; return true;
        case 0x40: value = u32((systimer_captured_[0] >> 32) & 0xfffffu); return true;
        case 0x44: value = u32(systimer_captured_[0]); return true;
        case 0x48: value = u32((systimer_captured_[1] >> 32) & 0xfffffu); return true;
        case 0x4c: value = u32(systimer_captured_[1]); return true;
        case 0x50: case 0x54: case 0x58: case 0x5c: case 0x60: value = 0; return true;
        case 0x64: value = systimer_ena_; return true;
        case 0x68: value = systimer_raw_; return true;
        case 0x6c: value = 0; return true;
        case 0x70: value = systimer_raw_ & systimer_ena_; return true;
        case 0x74: value = u32(systimer_real_target_[0]); return true;
        case 0x78: value = u32((systimer_real_target_[0] >> 32) & 0xfffffu); return true;
        case 0x7c: value = u32(systimer_real_target_[1]); return true;
        case 0x80: value = u32((systimer_real_target_[1] >> 32) & 0xfffffu); return true;
        case 0x84: value = u32(systimer_real_target_[2]); return true;
        case 0x88: value = u32((systimer_real_target_[2] >> 32) & 0xfffffu); return true;
        case 0xfc: value = systimer_date_; return true;
        default: return false;
        }
    }

    if (decode_timg(address, group, offset)) {
        if (offset == 0x68u) { value = rtccali_cfg_[group]; return true; }
        if (offset == 0x6cu) { value = rtccali_cfg1_[group]; return true; }
        if (offset == 0x70u) { value = timg_ena_[group]; return true; }
        if (offset == 0x74u) { value = timg_raw_[group]; return true; }
        if (offset == 0x78u) { value = timg_raw_[group] & timg_ena_[group]; return true; }
        if (offset == 0x7cu) { value = 0; return true; }
        if (offset == 0x80u) { value = rtccali_cfg2_[group]; return true; }
        if (offset == 0xf8u) { value = timg_date_[group]; return true; }
        if (offset == 0xfcu) { value = timg_regclk_[group]; return true; }
        const unsigned idx = offset >= 0x24u ? 1u : 0u;
        const u32 rel = offset - idx * 0x24u;
        const TimgTimer &tm = timg_[group][idx];
        switch (rel) {
        case 0x00: value = tm.config; return true;
        case 0x04: value = u32(tm.captured); return true;
        case 0x08: value = u32((tm.captured >> 32) & 0x3fffffu); return true;
        case 0x0c: value = 0; return true; /* T0/T1 UPDATE self-clears bit 31 when done */
        case 0x10: value = u32(tm.alarm); return true;
        case 0x14: value = u32((tm.alarm >> 32) & 0x3fffffu); return true;
        case 0x18: value = u32(tm.load); return true;
        case 0x1c: value = u32((tm.load >> 32) & 0x3fffffu); return true;
        case 0x20: value = 0; return true;
        default: return false;
        }
    }
    return false;
}

bool Esp32s3Interrupts::write(u32 address, u64 apb_ticks, u64 systimer_ticks,
                              unsigned xtal_mhz, unsigned apb_mhz, u32 value) {
    unsigned core, group;
    u32 offset;
    if (!handles(address)) return false;
    synchronize(apb_ticks, systimer_ticks, xtal_mhz, apb_mhz);
    next_apb_ = next_sys_ = 0;

    if (decode_matrix(address, core, offset)) {
        if (offset <= 0x188u) { matrix_[core][offset / 4] = u8(value & 31); route(); return true; }
        if (offset == 0x19cu) { matrix_clk_[core] = value & 1u; return true; }
        if (offset == 0x7fcu) { matrix_date_[core] = value & 0x0fffffffu; return true; }
        return false;
    }

    if (decode_systimer(address, offset)) {
        switch (offset) {
        case 0x00: {
            const u32 old = systimer_conf_;
            systimer_conf_ = value & 0xffc00001u;
            for (unsigned t = 0; t < 3; ++t) {
                const u32 bit = 1u << (24 - t);
                if (!(old & bit) && (systimer_conf_ & bit)) arm_systimer_target(t);
                else if (!(systimer_conf_ & bit)) systimer_target_armed_[t] = false;
            }
            break;
        }
        case 0x04:
        case 0x08: {
            const unsigned u = offset == 0x08 ? 1u : 0u;
            if (value & (1u << 30)) {
                systimer_captured_[u] = systimer_counter_[u];
                systimer_op_[u] = 1u << 29; /* VALUE_VALID */
            }
            break;
        }
        case 0x0c: systimer_load_[0] = (systimer_load_[0] & 0xffffffffull) | (u64(value & 0xfffffu) << 32); break;
        case 0x10: systimer_load_[0] = (systimer_load_[0] & ~u64(0xffffffffu)) | value; break;
        case 0x14: systimer_load_[1] = (systimer_load_[1] & 0xffffffffull) | (u64(value & 0xfffffu) << 32); break;
        case 0x18: systimer_load_[1] = (systimer_load_[1] & ~u64(0xffffffffu)) | value; break;
        case 0x1c: systimer_target_[0] = (systimer_target_[0] & 0xffffffffull) | (u64(value & 0xfffffu) << 32); break;
        case 0x20: systimer_target_[0] = (systimer_target_[0] & ~u64(0xffffffffu)) | value; break;
        case 0x24: systimer_target_[1] = (systimer_target_[1] & 0xffffffffull) | (u64(value & 0xfffffu) << 32); break;
        case 0x28: systimer_target_[1] = (systimer_target_[1] & ~u64(0xffffffffu)) | value; break;
        case 0x2c: systimer_target_[2] = (systimer_target_[2] & 0xffffffffull) | (u64(value & 0xfffffu) << 32); break;
        case 0x30: systimer_target_[2] = (systimer_target_[2] & ~u64(0xffffffffu)) | value; break;
        case 0x34: case 0x38: case 0x3c: {
            const unsigned t = (offset - 0x34u) / 4u;
            const u32 old_conf = systimer_target_conf_[t];
            systimer_target_conf_[t] = value & 0xc3ffffffu;
            if ((systimer_conf_ & (1u << (24 - t))) &&
                ((old_conf ^ systimer_target_conf_[t]) & (1u << 30)))
                arm_systimer_target(t);
            break;
        }
        case 0x50: case 0x54: case 0x58:
            if (value & 1u) arm_systimer_target((offset - 0x50u) / 4);
            break;
        case 0x5c: case 0x60:
            if (value & 1u) {
                const unsigned u = offset == 0x60u ? 1u : 0u;
                systimer_counter_[u] = systimer_load_[u] & MASK52;
            }
            break;
        case 0x64: systimer_ena_ = value & 7u; break;
        case 0x6c: systimer_raw_ &= ~(value & 7u); break;
        case 0xfc: systimer_date_ = value; break;
        default: return false;
        }
        update_timer_sources();
        return true;
    }

    if (decode_timg(address, group, offset)) {
        if (offset == 0x6cu || offset == 0x74u || offset == 0x78u) return false;
        if (offset == 0x68u) {
            rtccali_cfg_[group] = value & 0xffff7000u;
            if (value & 0x80001000u) { /* START or START_CYCLING */
                const unsigned count = (value >> 16) & 0x7fffu;
                const unsigned clk_sel = (value >> 13) & 3u;
                /* 0: RTC_MUX/RC_SLOW (~136 kHz), 1: RC_FAST_D256 (~68359 Hz), 2: XTAL32K (32768 Hz) */
                const u32 hz = clk_sel == 2 ? 32768u : clk_sel == 1 ? 68359u : 136000u;
                const u64 xtal_hz = u64(xtal_mhz ? xtal_mhz : 40) * 1000000ull;
                const u32 cali = u32((((u64)(count ? count : 1u) * xtal_hz) / hz) << 7) | 1u;
                rtccali_cfg1_[group] = cali;
                rtccali_cfg_[group] |= 0x8000u; /* RDY */
            }
            return true;
        }
        if (offset == 0x70u) { timg_ena_[group] = value & 7u; update_timer_sources(); return true; }
        if (offset == 0x7cu) { timg_raw_[group] &= ~(value & 7u); update_timer_sources(); return true; }
        if (offset == 0x80u) { rtccali_cfg2_[group] = value & 0xfffffff8u; return true; }
        if (offset == 0xf8u) { timg_date_[group] = value & 0x0fffffffu; return true; }
        if (offset == 0xfcu) { timg_regclk_[group] = value & 0x80000000u; return true; }

        const unsigned idx = offset >= 0x24u ? 1u : 0u;
        const u32 rel = offset - idx * 0x24u;
        TimgTimer &tm = timg_[group][idx];
        switch (rel) {
        case 0x00:
            if ((tm.config ^ value) & 0x1fffe200u) tm.phase = 0;
            tm.config = value & 0xfffffe00u;
            break;
        case 0x0c:
            tm.captured = tm.counter;
            break;
        case 0x10: tm.alarm = (tm.alarm & ~u64(0xffffffffu)) | value; break;
        case 0x14: tm.alarm = (tm.alarm & 0xffffffffull) | (u64(value & 0x3fffffu) << 32); break;
        case 0x18: tm.load = (tm.load & ~u64(0xffffffffu)) | value; break;
        case 0x1c: tm.load = (tm.load & 0xffffffffull) | (u64(value & 0x3fffffu) << 32); break;
        case 0x20: tm.counter = tm.load & MASK54; tm.phase = 0; break;
        default: return false;
        }
        update_timer_sources();
        return true;
    }
    return false;
}

bool Esp32s3Interrupts::source_can_wake(unsigned source) const {
    return source_can_wake(source, 0) || source_can_wake(source, 1);
}

bool Esp32s3Interrupts::source_can_wake(unsigned source, unsigned core) const {
    if (source >= SOURCE_COUNT || core >= 2 || !cpus_[core]) return false;
    const XtensaCpu &cpu = *cpus_[core];
    const unsigned irq = matrix_[core][source] & 31;
    const u32 bit = 1u << irq;
    if (!((LEVEL_IRQS | EDGE_IRQS | NMI_IRQ) & bit)) return false;
    if (((EDGE_IRQS | NMI_IRQ) & bit) && (previous_edges_[core] & bit)) return false;
    if (irq == 14) return true;
    if (!(cpu.special(XT_SR_INTENABLE) & bit)) return false;
    unsigned mask = cpu.special(XT_SR_PS) & 15u;
    if ((cpu.special(XT_SR_PS) & 16u) && mask < 3u) mask = 3u;
    return irq_level(irq) > mask;
}

bool Esp32s3Interrupts::next_event_ticks(u64 &apb_delta, u64 &systimer_delta,
                                         unsigned xtal_mhz, unsigned apb_mhz) const {
    apb_delta = ~u64(0);
    systimer_delta = ~u64(0);
    if (!apb_mhz) apb_mhz = 80;
    if (!xtal_mhz) xtal_mhz = 40;
    const u64 elapsed_sys = observed_sys_ >= synced_sys_ ? observed_sys_ - synced_sys_ : 0;
    const u64 elapsed_apb = observed_apb_ >= synced_apb_ ? observed_apb_ - synced_apb_ : 0;

    for (unsigned t = 0; t < 3; ++t) {
        if (!systimer_target_armed_[t] || !(systimer_conf_ & (1u << (24 - t)))) continue;
        if (!(systimer_ena_ & (1u << t)) || !source_can_wake(57u + t)) continue;
        const unsigned u = (systimer_target_conf_[t] >> 31) & 1u;
        if (!(systimer_conf_ & (1u << (30 - u)))) continue;
        const u64 now_c = (systimer_counter_[u] + elapsed_sys) & MASK52;
        const u64 past_diff = (now_c - systimer_real_target_[t]) & MASK52;
        const u64 dist = past_diff < (u64(1) << 50) ? 1 : ((systimer_real_target_[t] - now_c) & MASK52);
        const u64 d = dist ? dist : 1;
        if (d < systimer_delta) systimer_delta = d;
    }

    for (unsigned g = 0; g < 2; ++g) {
        for (unsigned idx = 0; idx < 2; ++idx) {
            const TimgTimer &tm = timg_[g][idx];
            if ((tm.config & (TIMG_EN | TIMG_ALARM)) != (TIMG_EN | TIMG_ALARM)) continue;
            if (!(timg_ena_[g] & (1u << idx)) || !source_can_wake(50u + g * 3u + idx)) continue;
            const bool up = (tm.config & TIMG_INC) != 0;
            const u64 distance = up ? ((tm.alarm - tm.counter) & MASK54) : ((tm.counter - tm.alarm) & MASK54);
            const unsigned src_mhz = (tm.config & TIMG_XTAL) ? xtal_mhz : apb_mhz;
            const u64 div = u64(timg_divider(tm.config)) * apb_mhz;
            if (distance > ~u64(0) / div) continue;
            u64 need = distance * div;
            need = need > tm.phase ? need - tm.phase : 1;
            u64 apb_d = (need + src_mhz - 1) / src_mhz;
            apb_d = apb_d > elapsed_apb ? apb_d - elapsed_apb : 1;
            if (apb_d < apb_delta) apb_delta = apb_d;
        }
    }
    return apb_delta != ~u64(0) || systimer_delta != ~u64(0);
}
