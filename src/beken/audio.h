/* SPDX-License-Identifier: GPL-3.0-only */
/* BK7252 audio codec block (AUDIO_BASE 0x00802B00) and its GDMA v1 engine.
 *
 * Register and behaviour notes are derived from the public hardware facts in
 * specs/bk7252-audio.md and specs/bk7252-gdma.md (register addresses,
 * FIFO threshold/status/IRQ semantics, GDMA repeat/loop/half-finish rules).
 */
#ifndef BK_AUDIO_H
#define BK_AUDIO_H

#include "common.h"

static const u32 BK_AUDIO_BASE = 0x00802B00u;
static const u32 BK_AUDIO_END = 0x00802BC0u;

static const u32 BK_GDMA_BASE = 0x00809000u;
static const u32 BK_GDMA_END = 0x00809180u;
static const int BK_GDMA_CHANNELS = 6;
static const int BK_AUDIO_FIFO_DEPTH = 32;

/* Audio (ADC/DAC) sample FIFO level is in 32-bit L/R words. */
struct AudioState {
    u32 regs[0x30]; /* word registers 0x00..0x2F from AUDIO_BASE */
    u32 adc_fifo[BK_AUDIO_FIFO_DEPTH];
    u32 dac_fifo[BK_AUDIO_FIFO_DEPTH];
    int adc_head, adc_tail, adc_count;
    int dac_head, dac_tail, dac_count;
    u64 adc_acc, dac_acc;    /* sample-rate accumulators (rate * insn) */
    u64 last_tick_insn;
    u64 adc_total, dac_total;
    AudioState();
    void reset();
};

/* One BK7252 GDMA channel. Pointers are byte addresses; widths are 2^dw. */
struct GdmaChanState {
    u32 conf, dst_start, src_start;
    u32 dst_loop_end, dst_loop_start, src_loop_end, src_loop_start;
    u32 mux;
    u32 cur_src, cur_dst;
    u32 remaining;  /* bytes left in the current cycle */
    u32 cycle_len;  /* transfer_length + 1 */
    u32 acc;        /* little-endian byte accumulator */
    u8 acc_bytes;
    u8 active;
    u8 hfin_done;
    u32 fin_cnt, hfin_cnt;
    GdmaChanState();
};

struct GdmaState {
    GdmaChanState ch[BK_GDMA_CHANNELS];
    u32 prio_mode;
    u32 int_status; /* bits 0..5 finish, bits 8..13 half-finish (W1C) */
    u32 src_pause[BK_GDMA_CHANNELS];
    u32 dst_pause[BK_GDMA_CHANNELS];
    GdmaState();
    void reset();
};

#endif
