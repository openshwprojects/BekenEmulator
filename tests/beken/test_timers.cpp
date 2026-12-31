/* Port of tests/timers.py: Hardware timer banks (0x802A00 / 0x802A40). */
#include "beken/pytests.h"
#include "beken/chips.h"

static int pt_checks;

typedef PyTestAccess A;

static const u32 ICU_BIT_TIMER = 1u << 8;
static const u32 BANK0_COUNTER = 0x00802A00u, BANK0_CTL = 0x00802A0Cu;
static const u32 BANK1_COUNTER = 0x00802A40u, BANK1_CTL = 0x00802A4Cu;
static const u32 STATUS0 = 1u << 7;
static const u64 SECOND = BekenEmulator::TIMER_INSNS_PER_SEC;

static BekenEmulator *make_emu(const char *name = "BK7252")
{
    BuildOptions opt;
    opt.only_uart = true;
    opt.chip = name;
    const Chip *c = find_chip(name);
    ChipId cid;
    cid.chip = c ? c->chip_id : default_chip().chip_id;
    cid.device = c ? c->dev_id : default_chip().dev_id;
    BekenEmulator *emu = new BekenEmulator(Bytes(0x20000, (char)0xFF), Bytes(), Bytes(), opt, cid, 0, c);
    emu->setup();
    emu->state.icu_int_enable |= ICU_BIT_TIMER;
    return emu;
}

static void wr(BekenEmulator &emu, u32 address, u32 value)
{
    emu.mmio_write(address, 4, value);
}

static u32 ctl_of(BekenEmulator &emu, int bank)
{
    return bank == 0 ? emu.state.timer0_2_ctl : emu.state.timer3_5_ctl;
}

static void step(BekenEmulator &emu, u64 insns)
{
    emu.state.insn_count += insns;
    A::pacing(emu);
}

static bool test_period_follows_the_counter()
{
    BekenEmulator *emu = make_emu();
    u64 period = SECOND / 1000;
    wr(*emu, BANK0_COUNTER, 26000);
    wr(*emu, BANK0_CTL, 0x1);
    step(*emu, period - 1);
    PT_CHECK((ctl_of(*emu, 0) & STATUS0) == 0, "not fired before period");
    step(*emu, 1);
    PT_CHECK((ctl_of(*emu, 0) & STATUS0) != 0, "fired at period");
    PT_CHECK((emu->state.pending_irqs & ICU_BIT_TIMER) != 0, "ICU_BIT_TIMER pending");
    delete emu;
    return true;
}

static bool test_one_second_gives_a_thousand_ticks()
{
    BekenEmulator *emu = make_emu();
    wr(*emu, BANK0_COUNTER, 26000);
    wr(*emu, BANK0_CTL, 0x1);
    int ticks = 0;
    for (u64 i = 0; i < SECOND / 1000; i++) {
        step(*emu, 1000);
        if (ctl_of(*emu, 0) & STATUS0) {
            ticks++;
            wr(*emu, BANK0_CTL, 0x1 | STATUS0);
        }
    }
    PT_CHECK(ticks == 1000, "ticks == 1000");
    delete emu;
    return true;
}

static bool test_divider_and_32k_bank()
{
    BekenEmulator *emu = make_emu();
    wr(*emu, BANK1_COUNTER, 32);
    wr(*emu, BANK1_CTL, 0x1 | (1u << 3));
    u64 period = 32ULL * 2ULL * SECOND / 32000ULL;
    step(*emu, period - 1);
    PT_CHECK((ctl_of(*emu, 1) & STATUS0) == 0, "bank 1 not fired before period");
    step(*emu, 1);
    PT_CHECK((ctl_of(*emu, 1) & STATUS0) != 0, "bank 1 fired at period");
    delete emu;
    return true;
}

static bool test_timers_are_independent()
{
    BekenEmulator *emu = make_emu();
    wr(*emu, BANK0_COUNTER + 8, 26000);
    wr(*emu, BANK0_CTL, 0x4);
    step(*emu, SECOND / 1000);
    PT_CHECK((ctl_of(*emu, 0) & (1u << 9)) != 0, "timer 2 status set");
    PT_CHECK((ctl_of(*emu, 0) & (STATUS0 | (1u << 8))) == 0, "timers 0 & 1 status clear");
    delete emu;
    return true;
}

static bool test_disabled_timer_never_fires()
{
    BekenEmulator *emu = make_emu();
    wr(*emu, BANK0_COUNTER, 26000);
    step(*emu, SECOND);
    PT_CHECK((ctl_of(*emu, 0) & (0x7u << 7)) == 0, "disabled timer never fires");
    wr(*emu, BANK0_CTL, 0x1);
    step(*emu, SECOND / 2000);
    wr(*emu, BANK0_CTL, 0x0);
    step(*emu, SECOND);
    PT_CHECK((ctl_of(*emu, 0) & (0x7u << 7)) == 0, "stopped timer never fires");
    delete emu;
    return true;
}

static bool test_missed_periods_coalesce_into_one_tick()
{
    BekenEmulator *emu = make_emu();
    u64 period = SECOND / 1000;
    wr(*emu, BANK0_COUNTER, 26000);
    wr(*emu, BANK0_CTL, 0x1);
    step(*emu, 10 * period);
    PT_CHECK((ctl_of(*emu, 0) & STATUS0) != 0, "fired after 10 periods");
    wr(*emu, BANK0_CTL, 0x1 | STATUS0);
    PT_CHECK((ctl_of(*emu, 0) & STATUS0) == 0, "W1C cleared status");
    step(*emu, period - 1);
    PT_CHECK((ctl_of(*emu, 0) & STATUS0) == 0, "coalesced: not fired before next period");
    step(*emu, 1);
    PT_CHECK((ctl_of(*emu, 0) & STATUS0) != 0, "fires at next period");
    delete emu;
    return true;
}

static bool test_acknowledged_status_drops_the_interrupt()
{
    BekenEmulator *emu = make_emu();
    wr(*emu, BANK0_COUNTER, 26000);
    wr(*emu, BANK0_CTL, 0x1);
    step(*emu, SECOND / 1000);
    PT_CHECK((emu->state.pending_irqs & ICU_BIT_TIMER) != 0, "IRQ pending");
    wr(*emu, BANK0_CTL, 0x1 | STATUS0);
    step(*emu, 1);
    PT_CHECK((emu->state.pending_irqs & ICU_BIT_TIMER) == 0, "IRQ dropped after W1C");
    delete emu;
    return true;
}

static bool test_next_timer_due_bounds_idle_skipping()
{
    BekenEmulator *emu = make_emu();
    u64 due = 0;
    PT_CHECK(!A::next_timer_due(*emu, emu->state, due), "next_timer_due is None initially");
    wr(*emu, BANK0_COUNTER, 26000);
    wr(*emu, BANK0_CTL, 0x1);
    PT_CHECK(A::next_timer_due(*emu, emu->state, due) && due == emu->state.insn_count + SECOND / 1000,
             "next_timer_due == insn_count + SECOND/1000");
    wr(*emu, BANK0_CTL, 0x0);
    PT_CHECK(!A::next_timer_due(*emu, emu->state, due), "next_timer_due is None after disable");
    delete emu;
    return true;
}

static u32 rd(BekenEmulator &emu, u32 address)
{
    emu.mmio_read(address, 4);
    return emu.memory().phys_read(address, 4);
}

static BekenEmulator *make_v1(const char *chip, const char *setting = 0)
{
    std::string saved = env_get("EMU_V1_TIMERS");
    env_set("EMU_V1_TIMERS", setting);
    BekenEmulator *emu = make_emu(chip);
    env_set("EMU_V1_TIMERS", saved.empty() ? 0 : saved.c_str());
    return emu;
}

static bool test_v1_fast_bank()
{
    const char *names[] = {"BK7231", "BK7231U", "BK7231N", "BK7238"};
    for (int i = 0; i < 4; ++i) {
        BekenEmulator *legacy = make_v1(names[i], "0");
        BekenEmulator *emu = make_v1(names[i]);
        wr(*legacy, BANK0_COUNTER, 26000);
        wr(*legacy, BANK0_CTL, 1);
        step(*legacy, SECOND / 500);
        u64 next = 0;
        PT_CHECK(!A::next_timer_due(*legacy, legacy->state, next), "v1 timers disabled");
        PT_CHECK(!(ctl_of(*legacy, 0) & STATUS0), "no fast tick when disabled");
        legacy->state.hw_timer_due[0] = legacy->state.insn_count + 1;
        PT_CHECK(!A::next_timer_due(*legacy, legacy->state, next), "ignore restored deadline when off");
        step(*legacy, 1);
        PT_CHECK(!(ctl_of(*legacy, 0) & STATUS0), "ignore restored fast timer when off");
        delete legacy;
        for (int ch = 0; ch < 3; ++ch) {
            u32 enable = 1u << ch, status = STATUS0 << ch;
            wr(*emu, BANK0_COUNTER + ch * 4, 26000);
            PT_CHECK(rd(*emu, BANK0_COUNTER + ch * 4) == 26000, "reload before enable");
            wr(*emu, BANK0_CTL, enable | 8); // divide by two
            u64 due = 0;
            PT_CHECK(A::next_timer_due(*emu, emu->state, due) &&
                     due == emu->state.insn_count + SECOND / 500, names[i]);
            step(*emu, SECOND / 1000);
            wr(*emu, BANK0_COUNTER + 0x10, 1 | (ch << 2));
            PT_CHECK(!(rd(*emu, BANK0_COUNTER + 0x10) & 1), "read request complete");
            PT_CHECK(rd(*emu, BANK0_COUNTER + 0x14) == 13000, "selected counter with divider");
            step(*emu, SECOND / 1000 - 1);
            PT_CHECK(!(ctl_of(*emu, 0) & status), "no early interrupt");
            step(*emu, 1);
            PT_CHECK((ctl_of(*emu, 0) & (7u << 7)) == status, names[i]);
            wr(*emu, BANK0_CTL, status);
            PT_CHECK(rd(*emu, BANK0_COUNTER + ch * 4) == 26000, "reload after disable");
            step(*emu, SECOND / 500);
            PT_CHECK(!(ctl_of(*emu, 0) & status), "ack and disable");
            PT_CHECK(ctl_of(*emu, 1) & STATUS0, "fixed tick still running");
        }
        delete emu;
    }
    return true;
}

static bool test_v1_live_reload()
{
    BekenEmulator *emu = make_v1("BK7231");
    wr(*emu, BANK0_CTL, 2);
    step(*emu, 1000);
    wr(*emu, BANK0_COUNTER + 0x10, 5);
    PT_CHECK(rd(*emu, BANK0_COUNTER + 0x14) == 5200, "Woox free-running timer 1");
    u64 next = 0;
    PT_CHECK(!A::next_timer_due(*emu, emu->state, next), "no IRQ for zero reload");
    wr(*emu, BANK0_COUNTER + 4, 26000);
    step(*emu, 1000);
    PT_CHECK(emu->state.hw_timer_due[1] == 6000, "reload after enable arms timer");
    wr(*emu, BANK0_COUNTER + 4, 13000);
    wr(*emu, BANK0_COUNTER + 0x10, 5);
    PT_CHECK(!rd(*emu, BANK0_COUNTER + 0x14), "shorter reload restarts counter");
    wr(*emu, BANK0_CTL, 2 | (15u << 3));
    step(*emu, 4000);
    wr(*emu, BANK0_COUNTER + 0x10, 5);
    PT_CHECK(rd(*emu, BANK0_COUNTER + 0x14) == 1300, "four-bit divider");
    PT_CHECK(emu->state.hw_timer_due[1] == 42000, "new deadline follows divider");
    wr(*emu, BANK0_COUNTER + 4, 0);
    step(*emu, 50000);
    PT_CHECK(!A::next_timer_due(*emu, emu->state, next) && !(ctl_of(*emu, 0) & (7u << 7)),
             "zero reload cancels the deadline");
    delete emu;
    return true;
}

static bool test_v1_pwm_irq()
{
    const u32 pwm = BANK0_COUNTER + 0x80, irq = 1u << 9, icu = 0x0080204C;
    BekenEmulator *emu = make_v1("BK7231");
    emu->state.icu_int_enable |= irq;
    wr(*emu, BANK0_COUNTER, 0x7000);
    wr(*emu, BANK0_CTL, 1);
    step(*emu, SLOW_TICK_INSNS);
    PT_CHECK(!(rd(*emu, icu) & irq), "timer reload must not trigger PWM3");
    wr(*emu, BANK0_CTL, STATUS0);
    PT_CHECK(rd(*emu, icu) & ICU_BIT_TIMER, "slow bank IRQ survives fast ACK");
    wr(*emu, BANK1_CTL, STATUS0);
    PT_CHECK(!(rd(*emu, icu) & ICU_BIT_TIMER), "last timer ACK drops IRQ immediately");
    wr(*emu, BANK0_COUNTER + 4, 26000);
    emu->state.icu_int_enable &= ~irq;
    for (int ch = 0; ch < 5; ++ch)
        wr(*emu, pwm + 8 + 12 * ch, 26000);
    wr(*emu, pwm, 0x1FB73);
    step(*emu, SLOW_TICK_INSNS);
    PT_CHECK(rd(*emu, pwm + 4) == 3, "period flags exclude capture and IRQ-disabled channels");
    PT_CHECK(!(rd(*emu, icu) & irq), "ICU masks delivery");
    emu->state.icu_int_enable |= irq;
    PT_CHECK(rd(*emu, icu) & irq, "latched IRQ after unmask");
    wr(*emu, pwm + 4, 1);
    PT_CHECK(rd(*emu, pwm + 4) == 2 && (rd(*emu, icu) & irq), "partial PWM ACK");
    wr(*emu, pwm + 4, 2);
    PT_CHECK(!rd(*emu, pwm + 4) && !(rd(*emu, icu) & irq), "last PWM ACK drops IRQ immediately");
    PT_CHECK(rd(*emu, BANK0_COUNTER + 4) == 26000, "PWM ACK preserves timer 1");
    wr(*emu, BANK0_COUNTER + 0x100, 9);
    step(*emu, SLOW_TICK_INSNS);
    PT_CHECK(!(rd(*emu, icu) & irq), "grouped PWM suppresses old period flags");
    delete emu;
    return true;
}

static bool test_v1_pwm_layout()
{
    BekenEmulator *emu = make_v1("BK7231");
    emu->state.icu_int_enable |= 1u << 9;
    wr(*emu, BANK0_COUNTER, 0x7007);
    wr(*emu, BANK0_COUNTER + 8, 52000);
    wr(*emu, BANK0_COUNTER + 0x20, 26000);
    wr(*emu, BANK0_COUNTER + 0x10, 5);
    PT_CHECK(rd(*emu, BANK0_COUNTER + 0x10) == 5, "legacy PWM1 period is not a read request");
    step(*emu, SLOW_TICK_INSNS);
    PT_CHECK(rd(*emu, BANK0_COUNTER + 4) == 9, "legacy PWM0 and PWM3 flags");
    wr(*emu, BANK0_COUNTER + 4, 1);
    PT_CHECK(rd(*emu, BANK0_COUNTER + 4) == 8, "legacy partial ACK preserves sibling");
    wr(*emu, BANK0_COUNTER, 0);
    for (int i = 0; i < 2; ++i) {
        wr(*emu, BANK0_COUNTER + 4, 8);
        PT_CHECK(!rd(*emu, BANK0_COUNTER + 4), "legacy ACK after stopping the last channel");
    }
    wr(*emu, BANK0_COUNTER, 0x7007);
    step(*emu, SLOW_TICK_INSNS);
    wr(*emu, BANK0_CTL, 0);
    step(*emu, SLOW_TICK_INSNS);
    PT_CHECK(!(emu->state.pending_irqs & (1u << 9)), "zero control write disambiguates timer bank");
    delete emu;
    emu = make_v1("BK7252N");
    wr(*emu, BANK0_COUNTER, 26000);
    wr(*emu, BANK0_CTL, 1);
    step(*emu, SLOW_TICK_INSNS);
    PT_CHECK(!(ctl_of(*emu, 0) & STATUS0) && (ctl_of(*emu, 1) & STATUS0), "BK7252N fixed tick");
    delete emu;
    return true;
}

static bool test_other_chips_keep_the_fixed_tick()
{
    const char *names[3] = {"BK7231", "BK7231N", "BK7238"};
    for (int i = 0; i < 3; i++) {
        BekenEmulator *emu = make_emu(names[i]);
        step(*emu, SLOW_TICK_INSNS);
        PT_CHECK((emu->state.timer3_5_ctl & STATUS0) != 0, names[i]);
        delete emu;
    }
    BekenEmulator *emu = make_emu("BK7252");
    step(*emu, 10 * SLOW_TICK_INSNS);
    PT_CHECK((emu->state.timer3_5_ctl & (0x7u << 7)) == 0, "BK7252 needs an enabled timer");
    delete emu;
    return true;
}

int timers_tests()
{
    pt_checks = 0;
    struct T {
        const char *name;
        bool (*fn)();
    } tests[] = {
        {"test_period_follows_the_counter", test_period_follows_the_counter},
        {"test_one_second_gives_a_thousand_ticks", test_one_second_gives_a_thousand_ticks},
        {"test_divider_and_32k_bank", test_divider_and_32k_bank},
        {"test_timers_are_independent", test_timers_are_independent},
        {"test_disabled_timer_never_fires", test_disabled_timer_never_fires},
        {"test_missed_periods_coalesce_into_one_tick", test_missed_periods_coalesce_into_one_tick},
        {"test_acknowledged_status_drops_the_interrupt", test_acknowledged_status_drops_the_interrupt},
        {"test_next_timer_due_bounds_idle_skipping", test_next_timer_due_bounds_idle_skipping},
        {"test_v1_fast_bank", test_v1_fast_bank},
        {"test_v1_live_reload", test_v1_live_reload},
        {"test_v1_pwm_irq", test_v1_pwm_irq},
        {"test_v1_pwm_layout", test_v1_pwm_layout},
        {"test_other_chips_keep_the_fixed_tick", test_other_chips_keep_the_fixed_tick},
    };
    int n = (int)(sizeof(tests) / sizeof(tests[0]));
    for (int i = 0; i < n; i++) {
        if (!tests[i].fn())
            return -1;
        pt_pass(tests[i].name);
    }
    printf("All timer tests passed.\n");
    return pt_checks;
}
