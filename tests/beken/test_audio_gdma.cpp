/* SPDX-License-Identifier: GPL-3.0-only */
/* BK7252 audio block (0x00802B00) and GDMA v1 (0x00809000) model tests. */
#include "beken/pytests.h"
#include "beken/chips.h"

static int pt_checks;
typedef PyTestAccess A;

static const u32 AUDIO_BASE = 0x00802B00u;
static const u32 AUDIO_CONFIG = AUDIO_BASE + 0x00;
static const u32 AUDIO_FIFO_CFG = AUDIO_BASE + 0x28;
static const u32 AUDIO_STATUS = AUDIO_BASE + 0x38;
static const u32 AUDIO_ADC_PORT = AUDIO_BASE + 0x44;
static const u32 AUDIO_DAC_PORT = AUDIO_BASE + 0x48;

static const u32 GDMA_BASE = 0x00809000u;
static const u32 GDMA0_CONF = GDMA_BASE + 0x00;
static const u32 GDMA0_DST = GDMA_BASE + 0x04;
static const u32 GDMA0_SRC = GDMA_BASE + 0x08;
static const u32 GDMA0_SRC_LOOP_END = GDMA_BASE + 0x14;
static const u32 GDMA0_SRC_LOOP_START = GDMA_BASE + 0x18;
static const u32 GDMA0_MUX = GDMA_BASE + 0x1C;
static const u32 GDMA_INT_STATUS = GDMA_BASE + 0xE0;
static const u32 GDMA0_INT_CNTS = GDMA_BASE + 0xC0;

static BekenEmulator *make_emu()
{
    BuildOptions opt;
    opt.only_uart = true;
    opt.chip = "BK7252";
    const Chip *c = find_chip("BK7252");
    ChipId cid;
    cid.chip = c->chip_id;
    cid.device = c->dev_id;
    BekenEmulator *emu = new BekenEmulator(Bytes(0x20000, (char)0xFF), Bytes(), Bytes(), opt, cid, 0, c);
    emu->setup();
    return emu;
}

static void wr(BekenEmulator &emu, u32 address, u32 value)
{
    emu.mmio_write(address, 4, value);
}

static u32 rd(BekenEmulator &emu, u32 address)
{
    emu.mmio_read(address, 4);
    return emu.memory().phys_read(address, 4);
}

static void step(BekenEmulator &emu, u64 insns)
{
    emu.state.insn_count += insns;
    A::pacing(emu);
}

static Bytes pcm_from(const s16 *v, int n)
{
    Bytes b;
    for (int i = 0; i < n; i++) {
        u16 u = (u16)v[i];
        b += (char)(u & 0xFF);
        b += (char)((u >> 8) & 0xFF);
    }
    return b;
}

static u32 sample_word(s16 v)
{
    u16 u = (u16)v;
    return (u32)u | ((u32)u << 16);
}

static bool test_adc_fifo_and_rate()
{
    BekenEmulator *emu = make_emu();
    const s16 in[16] = {100, 200, -300, 400, -500, 600, 700, -800,
                        900, -1000, 1100, -1200, 1300, 1400, -1500, 1600};
    emu->set_audio_input(pcm_from(in, 16), true);
    wr(*emu, AUDIO_CONFIG, 0x08 | 3); /* ADC enable, 48 kSa/s */
    step(*emu, 1000);                  /* 1000 * 48k / 5M = 9.6 -> 9 samples */
    PT_CHECK((rd(*emu, AUDIO_STATUS) & (1u << 14)) == 0, "ADC FIFO not empty");
    for (int i = 0; i < 9; i++) {
        u32 got = rd(*emu, AUDIO_ADC_PORT);
        PT_CHECK(got == sample_word(in[i]), "ADC sample matches injected stream");
    }
    PT_CHECK(rd(*emu, AUDIO_STATUS) & (1u << 14), "ADC FIFO empty after 9 pops");
    PT_CHECK(rd(*emu, AUDIO_ADC_PORT) == 0, "empty FIFO reads 0");
    delete emu;
    return true;
}

static bool test_dac_cpu_output()
{
    BekenEmulator *emu = make_emu();
    wr(*emu, AUDIO_CONFIG, (1u << 2) | (3u << 6)); /* DAC enable, 48 k */
    const u32 words[4] = {0x00010002u, 0x0003FFFCu, 0x12345678u, 0x7FFF8000u};
    for (int i = 0; i < 4; i++)
        wr(*emu, AUDIO_DAC_PORT, words[i]);
    PT_CHECK((rd(*emu, AUDIO_STATUS) & ((1u << 12) | (1u << 13))) == 0, "DAC FIFO not empty");
    step(*emu, 1000);
    Bytes cap = emu->audio_capture();
    PT_CHECK(cap.size() == 16, "four DAC samples captured");
    for (int i = 0; i < 4; i++) {
        u32 got = (u8)cap[i * 4] | ((u32)(u8)cap[i * 4 + 1] << 8)
                  | ((u32)(u8)cap[i * 4 + 2] << 16) | ((u32)(u8)cap[i * 4 + 3] << 24);
        PT_CHECK(got == words[i], "captured DAC word");
    }
    PT_CHECK(rd(*emu, AUDIO_STATUS) & (1u << 12), "DAC FIFO empty at end");
    delete emu;
    return true;
}

static bool test_audio_irq_thresholds()
{
    BekenEmulator *emu = make_emu();
    /* ADC write threshold 8, ADC interrupt enable */
    wr(*emu, AUDIO_FIFO_CFG, (1u << 23) | (8u << 15));
    wr(*emu, AUDIO_CONFIG, 0x08 | 3);
    step(*emu, 3000); /* 28.8 -> 28 samples */
    u32 st = rd(*emu, AUDIO_STATUS);
    PT_CHECK(st & (1u << 18), "ADC threshold flag set");
    PT_CHECK(st & (1u << 2), "ADC near-full set at 28 samples");
    PT_CHECK(emu->state.pending_irqs & (1u << 10), "audio IRQ 10 pending");
    /* disable the interrupt enable: flag and IRQ line drop */
    wr(*emu, AUDIO_FIFO_CFG, (8u << 15));
    st = rd(*emu, AUDIO_STATUS);
    PT_CHECK((st & (1u << 18)) == 0, "ADC flag clears when interrupt disabled");
    PT_CHECK((emu->state.pending_irqs & (1u << 10)) == 0, "audio IRQ 10 clears");

    /* DAC read threshold 16 with both channel interrupts enabled */
    BekenEmulator *d = make_emu();
    wr(*d, AUDIO_FIFO_CFG, (1u << 20) | (1u << 21) | 16u | (16u << 5));
    wr(*d, AUDIO_CONFIG, (1u << 2) | (3u << 6));
    u32 ds = rd(*d, AUDIO_STATUS);
    PT_CHECK(ds & ((1u << 16) | (1u << 17)), "DAC refill flags set while empty");
    PT_CHECK(d->state.pending_irqs & (1u << 10), "DAC IRQ 10 pending");
    for (int i = 0; i < 17; i++)
        wr(*d, AUDIO_DAC_PORT, (u32)i);
    ds = rd(*d, AUDIO_STATUS);
    PT_CHECK((ds & ((1u << 16) | (1u << 17))) == 0, "DAC refill flags clear above threshold");
    PT_CHECK((d->state.pending_irqs & (1u << 10)) == 0, "DAC IRQ 10 clears");
    delete emu;
    delete d;
    return true;
}

static bool test_gdma_memcpy_and_ints()
{
    BekenEmulator *emu = make_emu();
    Bytes src;
    for (int i = 0; i < 32; i++)
        src += (char)(i * 7 + 1);
    emu->memory().write_bytes(0x00420000, src);
    emu->memory().write_bytes(0x00421000, Bytes(32, (char)0));
    wr(*emu, GDMA0_SRC, 0x00420000);
    wr(*emu, GDMA0_DST, 0x00421000);
    u32 conf = (2u << 4) | (2u << 6) | (1u << 8) | (1u << 9) | (1u << 1) | (1u << 2) | (31u << 16);
    wr(*emu, GDMA0_CONF, conf);
    wr(*emu, GDMA0_CONF, conf | 1u);
    PT_CHECK(emu->memory().read_bytes(0x00421000, 32) == src, "GDMA copied 32 bytes");
    u32 cnts = rd(*emu, GDMA0_INT_CNTS);
    PT_CHECK((cnts & 0x1FFFF) == 0, "remain_len == 0 after finish");
    PT_CHECK(((cnts >> 24) & 0xF) == 1 && ((cnts >> 28) & 0xF) == 1, "fin/hfin counters 1");
    u32 is = rd(*emu, GDMA_INT_STATUS);
    PT_CHECK((is & 1u) && (is & (1u << 8)), "finish + half-finish status bits");
    PT_CHECK(emu->state.pending_irqs & (1u << 15), "GDMA IRQ 15 pending");
    PT_CHECK((rd(*emu, GDMA0_CONF) & 1u) == 0, "single-shot clears enable");
    wr(*emu, GDMA_INT_STATUS, is);
    PT_CHECK((rd(*emu, GDMA_INT_STATUS) & 0x3F3F) == 0, "int status is W1C");
    PT_CHECK((emu->state.pending_irqs & (1u << 15)) == 0, "GDMA IRQ 15 clears");
    delete emu;
    return true;
}

static bool test_gdma_source_loop()
{
    BekenEmulator *emu = make_emu();
    Bytes pat;
    for (int i = 0; i < 4; i++) pat += p32le(0x1000u + (u32)i);
    emu->memory().write_bytes(0x00420000, pat);
    emu->memory().write_bytes(0x00421000, Bytes(64, (char)0));
    wr(*emu, GDMA0_SRC, 0x00420000);
    wr(*emu, GDMA0_DST, 0x00421000);
    wr(*emu, GDMA0_SRC_LOOP_START, 0x00420000);
    wr(*emu, GDMA0_SRC_LOOP_END, 0x00420010);
    u32 conf = (2u << 4) | (2u << 6) | (1u << 8) | (1u << 9) | (1u << 10) | (63u << 16);
    wr(*emu, GDMA0_CONF, conf | 1u);
    Bytes out = emu->memory().read_bytes(0x00421000, 64);
    for (int i = 0; i < 16; i++) {
        u32 got = g32le(out, i * 4);
        PT_CHECK(got == 0x1000u + (u32)(i & 3), "source loop repeats window");
    }
    PT_CHECK(rd(*emu, GDMA_BASE + 0x140) == 0x00420000, "src_rd telemetry wraps to loop start");
    PT_CHECK(rd(*emu, GDMA_BASE + 0x160) == 0x00421040, "dst_wr telemetry advanced");
    delete emu;
    return true;
}

static bool test_audio_dac_gdma_stream()
{
    BekenEmulator *emu = make_emu();
    Bytes ring;
    const u32 words[4] = {0x00010002u, 0x00030004u, 0x00050006u, 0x00070008u};
    for (int i = 0; i < 4; i++) ring += p32le(words[i]);
    emu->memory().write_bytes(0x00420000, ring);
    wr(*emu, AUDIO_CONFIG, (1u << 2) | (3u << 6)); /* DAC 48k */
    wr(*emu, GDMA0_DST, AUDIO_DAC_PORT);
    wr(*emu, GDMA0_SRC, 0x00420000);
    wr(*emu, GDMA0_SRC_LOOP_START, 0x00420000);
    wr(*emu, GDMA0_SRC_LOOP_END, 0x00420010);
    wr(*emu, GDMA0_MUX, (2u << 4)); /* dst request: AUDIO_RX_REQ */
    u32 conf = (2u << 4) | (2u << 6) | (1u << 8) | (1u << 10) | (1u << 3) | (1u << 1) | (15u << 16);
    wr(*emu, GDMA0_CONF, conf);
    wr(*emu, GDMA0_CONF, conf | 1u);
    PT_CHECK(emu->state.audio.dac_count == 32, "DMA fills DAC FIFO");
    step(*emu, 1000);
    Bytes cap = emu->audio_capture();
    PT_CHECK(cap.size() >= 9 * 4, "nine samples drained by DAC rate");
    for (int i = 0; i < 9; i++) {
        u32 got = (u8)cap[i * 4] | ((u32)(u8)cap[i * 4 + 1] << 8)
                  | ((u32)(u8)cap[i * 4 + 2] << 16) | ((u32)(u8)cap[i * 4 + 3] << 24);
        PT_CHECK(got == words[i & 3], "DAC stream loops through source window");
    }
    PT_CHECK(emu->state.audio.dac_count == 32, "DMA refills behind the drain");
    /* stop via enable clear */
    wr(*emu, GDMA0_CONF, conf);
    PT_CHECK(emu->state.gdma.ch[0].active == 0, "clearing enable stops channel");
    delete emu;
    return true;
}

static bool test_audio_adc_gdma_capture()
{
    BekenEmulator *emu = make_emu();
    const s16 in[8] = {10, 20, 30, 40, 50, 60, 70, 80};
    emu->set_audio_input(pcm_from(in, 8), true);
    emu->memory().write_bytes(0x00421000, Bytes(128, (char)0));
    wr(*emu, AUDIO_CONFIG, 0x08 | 3); /* ADC 48k */
    wr(*emu, GDMA0_SRC, AUDIO_ADC_PORT);
    wr(*emu, GDMA0_DST, 0x00421000);
    wr(*emu, GDMA0_MUX, 2u); /* src request: AUDIO_TX_REQ */
    wr(*emu, GDMA0_CONF, (2u << 4) | (2u << 6) | (1u << 9) | (1u << 11) | (15u << 16));
    /* dst loop window 128 bytes */
    wr(*emu, GDMA_BASE + 0x0C, 0x00421080);
    wr(*emu, GDMA_BASE + 0x10, 0x00421000);
    wr(*emu, GDMA0_CONF, (2u << 4) | (2u << 6) | (1u << 9) | (1u << 11) | (1u << 3) | (15u << 16) | 1u);
    step(*emu, 1000);
    Bytes got = emu->memory().read_bytes(0x00421000, 36);
    for (int i = 0; i < 8; i++)
        PT_CHECK(g32le(got, i * 4) == sample_word(in[i]), "ADC DMA wrote injected sample");
    PT_CHECK(emu->state.audio.adc_total == 9, "nine samples produced");
    PT_CHECK(g32le(got, 32) == sample_word(in[0]), "loop wraps to the first sample");
    delete emu;
    return true;
}

static bool test_manual_fractional_rates()
{
    /* SDK constants: CONST_DIV_48K = 0x043B5554 selects 12 kHz, so
     * rate = 12000 * CONST_DIV_48K / fracmod. The HF6853 firmware writes
     * ADC_FRACMOD = 0x021DAAAA (half) for 24 kSa/s. */
    BekenEmulator *emu = make_emu();
    const s16 in[8] = {101, 202, 303, 404, 505, 606, 707, 808};
    emu->set_audio_input(pcm_from(in, 8), true);
    wr(*emu, AUDIO_BASE + 0x60, 2); /* ADC_FRACMOD_MANUAL */
    wr(*emu, AUDIO_BASE + 0x68, 0x021DAAAAu);
    wr(*emu, AUDIO_CONFIG, 0x08 | 3);
    step(*emu, 1000); /* 1000 * 24000 / 5M = 4.8 -> 4 samples */
    PT_CHECK(emu->state.audio.adc_total == 4, "ADC fracmod half CONST_DIV_48K = 24 kHz");
    for (int i = 0; i < 4; i++)
        PT_CHECK(rd(*emu, AUDIO_ADC_PORT) == sample_word(in[i]), "24k sample matches input");
    delete emu;

    BekenEmulator *e8 = make_emu();
    const s16 one[4] = {111, 222, 333, 444};
    e8->set_audio_input(pcm_from(one, 4), true);
    wr(*e8, AUDIO_BASE + 0x60, 2);
    wr(*e8, AUDIO_BASE + 0x68, 0x06590000u); /* SDK CONST_DIV_16K -> 8 kHz */
    wr(*e8, AUDIO_CONFIG, 0x08 | 3);
    step(*e8, 1000); /* 1.6 -> 1 sample */
    PT_CHECK(e8->state.audio.adc_total == 1, "8 kHz manual rate produces one sample per 1000 insns");
    PT_CHECK(rd(*e8, AUDIO_ADC_PORT) == sample_word(one[0]), "8k sample matches");
    delete e8;

    /* DAC manual fractional divider has a 4x base: 0x0876AAA8
     * (CONST_DIV_48K << 1) is 24 kSa/s (seen in digital calibration TX). */
    BekenEmulator *d = make_emu();
    wr(*d, AUDIO_BASE + 0x60, 1); /* DAC_FRACMOD_MANUAL */
    wr(*d, AUDIO_BASE + 0x64, 0x0876AAA8u);
    const u32 words[4] = {0x01002000u, 0x02003000u, 0x03004000u, 0x04005000u};
    for (int i = 0; i < 4; i++)
        wr(*d, AUDIO_DAC_PORT, words[i]);
    wr(*d, AUDIO_CONFIG, 0xCF); /* ADC+DAC enable, 48k field, DAC manual 24k */
    step(*d, 1000); /* 1000 * 24000 / 5M = 4.8 -> 4 samples */
    Bytes cap = d->audio_capture();
    PT_CHECK(cap.size() == 16, "DAC manual 24k drains four samples");
    for (int i = 0; i < 4; i++) {
        u32 got = (u8)cap[i * 4] | ((u32)(u8)cap[i * 4 + 1] << 8)
                  | ((u32)(u8)cap[i * 4 + 2] << 16) | ((u32)(u8)cap[i * 4 + 3] << 24);
        PT_CHECK(got == words[i], "DAC 24k sample matches");
    }
    delete d;
    return true;
}

static bool test_snapshot_roundtrip()
{
    BekenEmulator *e = make_emu();
    const s16 in[8] = {11, 22, 33, 44, -55, -66, 77, 88};
    e->set_audio_input(pcm_from(in, 8), true);
    wr(*e, AUDIO_FIFO_CFG, (1u << 23) | (8u << 15));
    wr(*e, AUDIO_CONFIG, 0xCF); /* ADC + DAC at 48k */
    for (int i = 0; i < 5; i++)
        wr(*e, AUDIO_DAC_PORT, 0x1000u + (u32)i);
    step(*e, 1000);
    std::string path = make_temp_file("bkau", ".snap");
    A::save_snapshot(*e, path);

    BekenEmulator *r = make_emu();
    std::string err;
    PT_CHECK(r->load_snapshot(path, &err), "snapshot loads");
    for (int i = 0; i < 0x30; i++)
        PT_CHECK(r->state.audio.regs[i] == e->state.audio.regs[i], "audio register restored");
    PT_CHECK(r->state.audio.adc_count == e->state.audio.adc_count
             && r->state.audio.adc_total == e->state.audio.adc_total, "ADC FIFO/count restored");
    PT_CHECK(r->state.audio.dac_count == e->state.audio.dac_count
             && r->state.audio.dac_total == e->state.audio.dac_total, "DAC FIFO/count restored");
    PT_CHECK(r->state.gdma.ch[0].conf == e->state.gdma.ch[0].conf
             && r->state.gdma.ch[0].cur_src == e->state.gdma.ch[0].cur_src, "GDMA state restored");
    u32 before_adc = (u32)e->state.audio.adc_total;
    step(*e, 500);
    step(*r, 500);
    PT_CHECK(r->state.audio.adc_total == e->state.audio.adc_total
             && (u32)r->state.audio.adc_total > before_adc, "both continue identically");
    PT_CHECK(r->state.audio.dac_total == e->state.audio.dac_total, "DAC totals match after continue");
    remove(path.c_str());
    delete e;
    delete r;
    return true;
}

int audio_gdma_tests()
{
    pt_checks = 0;
    struct T { const char *name; bool (*fn)(); } tests[] = {
        {"test_adc_fifo_and_rate", test_adc_fifo_and_rate},
        {"test_dac_cpu_output", test_dac_cpu_output},
        {"test_audio_irq_thresholds", test_audio_irq_thresholds},
        {"test_gdma_memcpy_and_ints", test_gdma_memcpy_and_ints},
        {"test_gdma_source_loop", test_gdma_source_loop},
        {"test_audio_dac_gdma_stream", test_audio_dac_gdma_stream},
        {"test_audio_adc_gdma_capture", test_audio_adc_gdma_capture},
        {"test_manual_fractional_rates", test_manual_fractional_rates},
        {"test_snapshot_roundtrip", test_snapshot_roundtrip},
    };
    int n = (int)(sizeof(tests) / sizeof(tests[0]));
    for (int i = 0; i < n; i++) {
        if (!tests[i].fn())
            return -1;
        pt_pass(tests[i].name);
    }
    printf("All audio/GDMA tests passed.\n");
    return pt_checks;
}
