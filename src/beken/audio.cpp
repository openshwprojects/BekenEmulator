/* SPDX-License-Identifier: GPL-3.0-only */
/* BK7252 audio codec block and GDMA v1 engine. See audio.h and
 * specs/bk7252-audio.md / specs/bk7252-gdma.md for the hardware facts
 * this model follows. */
#include "beken/emulator.h"

#include <string.h>

AudioState::AudioState() { reset(); }
void AudioState::reset()
{
    memset(regs, 0, sizeof(regs));
    memset(adc_fifo, 0, sizeof(adc_fifo));
    memset(dac_fifo, 0, sizeof(dac_fifo));
    adc_head = adc_tail = adc_count = 0;
    dac_head = dac_tail = dac_count = 0;
    adc_acc = dac_acc = 0;
    last_tick_insn = 0;
    adc_total = dac_total = 0;
}

GdmaChanState::GdmaChanState()
{
    conf = dst_start = src_start = 0;
    dst_loop_end = dst_loop_start = src_loop_end = src_loop_start = 0;
    mux = 0;
    cur_src = cur_dst = remaining = cycle_len = acc = 0;
    acc_bytes = active = hfin_done = 0;
    fin_cnt = hfin_cnt = 0;
}

GdmaState::GdmaState() { reset(); }
void GdmaState::reset()
{
    for (int i = 0; i < BK_GDMA_CHANNELS; i++) {
        ch[i] = GdmaChanState();
        src_pause[i] = dst_pause[i] = 0;
    }
    prio_mode = 0;
    int_status = 0;
}

/* ---------------- audio ------------------------------------------------ */

static u32 audio_rate(const AudioState &a, bool adc)
{
    u32 cfg = a.regs[0x00];
    u32 sel = adc ? (cfg & 3u) : ((cfg >> 6) & 3u);
    static const u32 rates[4] = {8000u, 16000u, 44100u, 48000u};
    u32 rate = rates[sel];
    bool manual = (a.regs[0x18] & (adc ? 2u : 1u)) != 0;
    if (manual) {
        u32 frac = a.regs[adc ? 0x1A : 0x19];
        if (frac) {
            /* ADC uses 12000 * CONST_DIV_48K / fracmod (CONST selects
             * 12 kHz); the DAC divider has a 4x base: 48000 * CONST / frac
             * (CONST<<1 = 24 kHz, CONST<<2 = 12 kHz). */
            u64 base = adc ? 12000ULL : 48000ULL;
            u64 r = (base * 0x043B5554ULL) / frac;
            if (r < 1000) r = 1000;
            if (r > 96000) r = 96000;
            rate = (u32)r;
        }
    }
    return rate;
}

static u32 audio_fifo_status(const AudioState &a)
{
    u32 s = 1u << 15; /* DTMF FIFO empty */
    int dc = a.dac_count, ac = a.adc_count;
    if (dc >= 24) s |= (1u << 0) | (1u << 1);
    if (ac >= 24) s |= (1u << 2);
    if (dc <= 8) s |= (1u << 4) | (1u << 5);
    if (ac <= 8) s |= (1u << 6);
    if (dc >= BK_AUDIO_FIFO_DEPTH) s |= (1u << 8) | (1u << 9);
    if (ac >= BK_AUDIO_FIFO_DEPTH) s |= (1u << 10);
    if (dc == 0) s |= (1u << 12) | (1u << 13);
    if (ac == 0) s |= (1u << 14);

    u32 fc = a.regs[0x0A];
    u32 dr = fc & 0x1F, dl = (fc >> 5) & 0x1F, aw = (fc >> 15) & 0x1F;
    if ((fc & (1u << 20)) && dr && dc <= (int)dr) s |= 1u << 16;
    if ((fc & (1u << 21)) && dl && dc <= (int)dl) s |= 1u << 17;
    if ((fc & (1u << 23)) && aw && ac >= (int)aw) s |= 1u << 18;
    return s;
}

static void audio_push_adc(AudioState &a, u32 word)
{
    if (a.adc_count >= BK_AUDIO_FIFO_DEPTH)
        return;
    a.adc_fifo[a.adc_tail] = word;
    a.adc_tail = (a.adc_tail + 1) % BK_AUDIO_FIFO_DEPTH;
    a.adc_count++;
}

static u32 audio_pop_adc(AudioState &a)
{
    if (a.adc_count <= 0)
        return 0;
    u32 w = a.adc_fifo[a.adc_head];
    a.adc_head = (a.adc_head + 1) % BK_AUDIO_FIFO_DEPTH;
    a.adc_count--;
    return w;
}

static bool audio_push_dac(AudioState &a, u32 word)
{
    if (a.dac_count >= BK_AUDIO_FIFO_DEPTH)
        return false;
    a.dac_fifo[a.dac_tail] = word;
    a.dac_tail = (a.dac_tail + 1) % BK_AUDIO_FIFO_DEPTH;
    a.dac_count++;
    return true;
}

bool BekenEmulator::bk_audio_read(u32 address, u32 *out)
{
    if (!chip->has_audio() || address < BK_AUDIO_BASE || address >= BK_AUDIO_END)
        return false;
    u32 word = (address - BK_AUDIO_BASE) / 4;
    AudioState &a = state.audio;
    if (word == 0x0E) { /* AUD_AD_FIFO_STATUS */
        *out = audio_fifo_status(a);
        return true;
    }
    if (word == 0x11) { /* AUD_ADC_FIFO_PORT */
        *out = audio_pop_adc(a);
        bk_gdma_v1_sync_irq();
        return true;
    }
    if (word == 0x12) { /* AUD_DAC_FIFO_PORT is write-only */
        *out = 0;
        return true;
    }
    if (word < 0x30) {
        *out = a.regs[word];
        return true;
    }
    *out = 0;
    return true;
}

bool BekenEmulator::bk_audio_write(u32 address, u32 value)
{
    if (!chip->has_audio() || address < BK_AUDIO_BASE || address >= BK_AUDIO_END)
        return false;
    u32 word = (address - BK_AUDIO_BASE) / 4;
    AudioState &a = state.audio;
    if (word == 0x12) { /* AUD_DAC_FIFO_PORT */
        audio_push_dac(a, value);
        bk_gdma_v1_sync_irq();
        return true;
    }
    if (word == 0x11) { /* ADC FIFO port is read-only */
        return true;
    }
    if (word == 0x0E) { /* W1C status: flags are derived from FIFO level */
        bk_gdma_v1_sync_irq();
        return true;
    }
    if (word < 0x30)
        a.regs[word] = value;
    if (word == 0x00) {
        /* Enable bits or rate selection changed: restart phase accumulation
         * when a side is not running so a paused side does not burst. */
        if (!(value & (1u << 3)))
            a.adc_acc = 0;
        if (!(value & (1u << 2)))
            a.dac_acc = 0;
    }
    if (word == 0x0A) {
        /* FIFO_CONFIG: a threshold/enable change may assert the IRQ now. */
    }
    bk_gdma_v1_sync_irq();
    return true;
}

void BekenEmulator::bk_audio_tick()
{
    if (!chip->has_audio())
        return;
    AudioState &a = state.audio;
    u64 now = state.insn_count;
    if (now <= a.last_tick_insn) {
        bk_gdma_v1_sync_irq();
        return;
    }
    u64 elapsed = now - a.last_tick_insn;
    a.last_tick_insn = now;

    u32 cfg = a.regs[0x00];
    bool adc_en = (cfg & (1u << 3)) != 0;
    bool dac_en = (cfg & (1u << 2)) != 0;
    u64 n_adc = 0, n_dac = 0;
    u32 r_adc = audio_rate(a, true), r_dac = audio_rate(a, false);
    if (adc_en && r_adc) {
        a.adc_acc += elapsed * r_adc;
        n_adc = a.adc_acc / TIMER_INSNS_PER_SEC;
        a.adc_acc %= TIMER_INSNS_PER_SEC;
    }
    if (dac_en && r_dac) {
        a.dac_acc += elapsed * r_dac;
        n_dac = a.dac_acc / TIMER_INSNS_PER_SEC;
        a.dac_acc %= TIMER_INSNS_PER_SEC;
    }
    u64 n = n_adc > n_dac ? n_adc : n_dac;
    for (u64 i = 0; i < n; i++) {
        if (i < n_adc) {
            u32 w = bk_audio_input_word();
            audio_push_adc(a, w);
            a.adc_total++;
            if (a.regs[0x0A] & (1u << 25)) { /* LOOP_ADC2DAC */
                if (a.dac_count < BK_AUDIO_FIFO_DEPTH)
                    audio_push_dac(a, w);
            }
        }
        if (i < n_dac) {
            if (a.dac_count > 0) {
                u32 w = a.dac_fifo[a.dac_head];
                a.dac_head = (a.dac_head + 1) % BK_AUDIO_FIFO_DEPTH;
                a.dac_count--;
                a.dac_total++;
                bk_audio_output_word(w);
            }
        }
        /* Service audio-paced DMA after each sample so FIFO levels stay in
         * step with the sample clock. */
        bk_gdma_v1_run(256, true);
    }
    bk_gdma_v1_sync_irq();
}

u32 BekenEmulator::bk_audio_input_word()
{
    if (audio_in_.empty())
        return 0;
    if (audio_in_pos_ + 2 > audio_in_.size()) {
        if (!audio_in_loop_)
            return 0;
        audio_in_pos_ = 0;
    }
    u16 v = (u16)((u8)audio_in_[audio_in_pos_] | ((u16)(u8)audio_in_[audio_in_pos_ + 1] << 8));
    audio_in_pos_ += 2;
    return (u32)v | ((u32)v << 16);
}

void BekenEmulator::bk_audio_output_word(u32 word)
{
    audio_capture_ += (char)(word & 0xFF);
    audio_capture_ += (char)((word >> 8) & 0xFF);
    audio_capture_ += (char)((word >> 16) & 0xFF);
    audio_capture_ += (char)((word >> 24) & 0xFF);
}

/* ---------------- GDMA v1 ---------------------------------------------- */

static inline int gdma_addr_channel(u32 address)
{
    if (!(BK_GDMA_BASE <= address && address < BK_GDMA_BASE + 0xC0))
        return -1;
    return (int)((address - BK_GDMA_BASE) / 0x20);
}

static inline u32 gdma_wrap(u32 addr, u32 loop_start, u32 loop_end, bool loop)
{
    if (loop && loop_start && loop_end && loop_start < loop_end && addr >= loop_end)
        return loop_start;
    return addr;
}

bool BekenEmulator::bk_gdma_v1_read(u32 address, u32 *out)
{
    if (chip->is_gdma_v2() || !(BK_GDMA_BASE <= address && address < BK_GDMA_END))
        return false;
    u32 off = address - BK_GDMA_BASE;
    GdmaState &g = state.gdma;
    if (off < 0xC0) {
        int ch = gdma_addr_channel(address);
        if (ch < 0)
            return false;
        /* Camera/EJPEG transfers are paced by the EJPEG model, not this engine. */
        if (state.ejpeg_dma_ch == ch)
            return false;
        u32 reg = (off - (u32)ch * 0x20) / 4;
        GdmaChanState &c = g.ch[ch];
        switch (reg) {
        case 0: *out = c.conf; break;
        case 1: *out = c.dst_start; break;
        case 2: *out = c.src_start; break;
        case 3: *out = c.dst_loop_end; break;
        case 4: *out = c.dst_loop_start; break;
        case 5: *out = c.src_loop_end; break;
        case 6: *out = c.src_loop_start; break;
        case 7: *out = c.mux; break;
        default: *out = 0; break;
        }
        return true;
    }
    if (off >= 0xC0 && off < 0xC0 + 6 * 4) {
        int ch = (int)((off - 0xC0) / 4);
        if (state.ejpeg_dma_ch == ch)
            return false;
        GdmaChanState &c = g.ch[ch];
        *out = (c.active ? (c.remaining & 0x1FFFF) : (c.remaining & 0x1FFFF))
               | ((c.fin_cnt & 0xF) << 24) | ((c.hfin_cnt & 0xF) << 28);
        return true;
    }
    if (off == 0xDC) { *out = g.prio_mode; return true; }
    if (off == 0xE0) { *out = g.int_status; return true; }
    if (off >= 0x100 && off < 0x118) { *out = g.src_pause[(off - 0x100) / 4]; return true; }
    if (off >= 0x120 && off < 0x138) { *out = g.dst_pause[(off - 0x120) / 4]; return true; }
    if (off >= 0x140 && off < 0x158) { *out = g.ch[(off - 0x140) / 4].cur_src; return true; }
    if (off >= 0x160 && off < 0x178) { *out = g.ch[(off - 0x160) / 4].cur_dst; return true; }
    *out = 0;
    return true;
}

bool BekenEmulator::bk_gdma_v1_write(u32 address, u32 value)
{
    if (chip->is_gdma_v2() || !(BK_GDMA_BASE <= address && address < BK_GDMA_END))
        return false;
    u32 off = address - BK_GDMA_BASE;
    GdmaState &g = state.gdma;
    if (off < 0xC0) {
        int ch = gdma_addr_channel(address);
        if (ch < 0)
            return false;
        u32 reg = (off - (u32)ch * 0x20) / 4;
        GdmaChanState &c = g.ch[ch];
        switch (reg) {
        case 0: {
            bool was = c.active != 0;
            c.conf = value;
            if ((value & 1u) && !was) {
                bool ejpeg_xfer = !(value & (1u << 8)) && (value & (1u << 9))
                    && ((chip->is_ejpeg_v1() && c.src_start == 0x0080A014u)
                        || (chip->is_ejpeg_v2() && c.src_start == 0x00A03014u));
                if (ejpeg_xfer) {
                    gdma_start(ch, value);
                    state.gdma_conf[ch] = value & ~1u;
                    c.conf = value & ~1u;
                    c.active = 0;
                    return true;
                }
                if (state.ejpeg_dma_ch == ch)
                    state.ejpeg_dma_ch = -1;
                c.cur_src = c.src_start;
                c.cur_dst = c.dst_start;
                c.cycle_len = ((value >> 16) & 0xFFFF) + 1;
                c.remaining = c.cycle_len;
                c.acc = 0;
                c.acc_bytes = 0;
                c.hfin_done = 0;
                c.active = 1;
                bk_gdma_v1_run(1 << 20, false);
            } else if (!(value & 1u) && was) {
                c.active = 0;
            } else if (state.ejpeg_dma_ch == ch) {
                state.gdma_conf[ch] = value & ~1u;
                c.conf = value & ~1u;
            }
            break;
        }
        case 1: c.dst_start = value; break;
        case 2: c.src_start = value; break;
        case 3: c.dst_loop_end = value; break;
        case 4: c.dst_loop_start = value; break;
        case 5: c.src_loop_end = value; break;
        case 6: c.src_loop_start = value; break;
        case 7: c.mux = value; break;
        default: break;
        }
        return true;
    }
    if (off >= 0xC0 && off < 0xC0 + 6 * 4)
        return true; /* INT_CNTS counters are read-only */
    if (off == 0xDC) { g.prio_mode = value & 1u; return true; }
    if (off == 0xE0) {
        g.int_status &= ~(value & 0x3F3Fu);
        bk_gdma_v1_sync_irq();
        return true;
    }
    if (off >= 0x100 && off < 0x118) { g.src_pause[(off - 0x100) / 4] = value; return true; }
    if (off >= 0x120 && off < 0x138) { g.dst_pause[(off - 0x120) / 4] = value; return true; }
    if (off >= 0x140 && off < 0x178)
        return true; /* telemetry registers are read-only */
    return true;
}

void BekenEmulator::bk_gdma_v1_sync_irq()
{
    if (!chip->has_audio())
        return;
    state.pending_irqs &= ~(1u << 10);
    if (audio_fifo_status(state.audio) & 0x000F0000u)
        state.pending_irqs |= (1u << 10);
    if (!chip->is_gdma_v2()) {
        state.pending_irqs &= ~(1u << 15);
        if (state.gdma.int_status & 0x3F3Fu)
            state.pending_irqs |= (1u << 15);
    }
}

/* Move bytes on one channel. Returns true when work advanced. */
bool BekenEmulator::bk_gdma_v1_step(int ch, int &budget, bool audio_only)
{
    GdmaState &g = state.gdma;
    GdmaChanState &c = g.ch[ch];
    AudioState &a = state.audio;
    if (!c.active)
        return false;

    u32 mux = c.mux;
    bool src_adc = ((mux & 0xFu) == 2u) || (c.cur_src == BK_AUDIO_BASE + 0x44);
    bool dst_dac = (((mux >> 4) & 0xFu) == 2u) || (c.cur_dst == BK_AUDIO_BASE + 0x48);
    if (audio_only && !(src_adc || dst_dac))
        return false;

    int src_dw = (int)((c.conf >> 4) & 3u);
    int dst_dw = (int)((c.conf >> 6) & 3u);
    if (src_dw > 2) src_dw = 2;
    if (dst_dw > 2) dst_dw = 2;
    u32 src_w = 1u << src_dw;
    u32 dst_w = 1u << dst_dw;
    bool src_inc = (c.conf & (1u << 8)) != 0;
    bool dst_inc = (c.conf & (1u << 9)) != 0;
    bool src_loop = (c.conf & (1u << 10)) != 0;
    bool dst_loop = (c.conf & (1u << 11)) != 0;
    bool repeat = (c.conf & (1u << 3)) != 0;

    bool advanced = false;
    int guard = 0;
    while (c.active && budget > 0 && guard++ < 100000) {
        u32 w = c.remaining < dst_w ? c.remaining : dst_w;
        if (w == 0)
            w = 1;
        /* Fill the accumulator up to the next destination write. */
        bool stalled = false;
        while (c.acc_bytes < w) {
            if (src_adc && a.adc_count == 0) {
                stalled = true;
                break;
            }
            u32 word = 0;
            if (src_adc) {
                word = audio_pop_adc(a);
            } else if (range_mapped(c.cur_src, 4)) {
                word = mem_.phys_read(c.cur_src, 4);
            }
            u32 room = 4u - (u32)c.acc_bytes;
            u32 add = src_w < room ? src_w : room;
            u32 mask = add >= 4 ? 0xFFFFFFFFu : ((1u << (8 * add)) - 1u);
            if (c.acc_bytes == 0)
                c.acc = 0;
            c.acc |= (word & mask) << (8 * c.acc_bytes);
            c.acc_bytes = (u8)(c.acc_bytes + add);
            if (src_inc) {
                c.cur_src += 4;
                c.cur_src = gdma_wrap(c.cur_src, c.src_loop_start, c.src_loop_end, src_loop);
            }
            if (add == 0)
                break;
        }
        if (stalled)
            break;
        if (dst_dac && a.dac_count >= BK_AUDIO_FIFO_DEPTH) {
            /* Keep accumulator state for when space appears. */
            break;
        }
        u32 out_mask = w >= 4 ? 0xFFFFFFFFu : ((1u << (8 * w)) - 1u);
        u32 out_word = c.acc & out_mask;
        if (w >= 4)
            c.acc = 0;
        else
            c.acc >>= (8 * w);
        c.acc_bytes = (u8)(c.acc_bytes - (u8)w);
        if (dst_dac) {
            audio_push_dac(a, out_word);
        } else if (range_mapped(c.cur_dst, 4)) {
            u32 old = mem_.phys_read(c.cur_dst, 4);
            mem_.phys_write(c.cur_dst, 4, (old & ~out_mask) | (out_word & out_mask));
        }
        if (dst_inc) {
            c.cur_dst += 4;
            c.cur_dst = gdma_wrap(c.cur_dst, c.dst_loop_start, c.dst_loop_end, dst_loop);
        }
        c.remaining -= w;
        budget -= (int)w;
        advanced = true;

        u32 moved = c.cycle_len - c.remaining;
        if (!c.hfin_done && moved > 0 && moved * 2 >= c.cycle_len) {
            c.hfin_done = 1;
            if (c.hfin_cnt < 15)
                c.hfin_cnt++;
            if (c.conf & (1u << 2))
                g.int_status |= (1u << (8 + ch));
        }
        if (c.remaining == 0) {
            if (c.fin_cnt < 15)
                c.fin_cnt++;
            if (c.conf & (1u << 1))
                g.int_status |= (1u << ch);
            if (repeat) {
                c.remaining = c.cycle_len;
                c.hfin_done = 0;
                if (budget <= 0)
                    break;
            } else {
                c.active = 0;
                c.conf &= ~1u;
                break;
            }
        }
    }
    return advanced;
}

void BekenEmulator::bk_gdma_v1_run(int budget, bool audio_only)
{
    if (!chip->has_audio() || chip->is_gdma_v2())
        return;
    GdmaState &g = state.gdma;
    int left = budget;
    for (int pass = 0; pass < 4 && left > 0; pass++) {
        bool any = false;
        for (int ch = 0; ch < BK_GDMA_CHANNELS && left > 0; ch++) {
            if (!g.ch[ch].active)
                continue;
            int before = left;
            if (bk_gdma_v1_step(ch, left, audio_only))
                any = true;
            (void)before;
        }
        if (!any)
            break;
    }
    bk_gdma_v1_sync_irq();
}
