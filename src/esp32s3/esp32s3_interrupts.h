#ifndef BK_ESP32S3_INTERRUPTS_H
#define BK_ESP32S3_INTERRUPTS_H

#include "arch/xtensa/xtensa_cpu.h"

/* ESP32-S3 99-source dual-core Interrupt Matrix, 16 MHz 52-bit SYSTIMER,
 * and 54-bit Timer Group 0/1 counters. Register offsets and bitfields follow
 * ESP-IDF components/soc/esp32s3/include/soc/{interrupt_core0,systimer,timer_group}_reg.h. */
class Esp32s3Interrupts {
public:
    enum { SOURCE_COUNT = 99 };
    explicit Esp32s3Interrupts(XtensaCpu &cpu0);
    void attach_cpu(unsigned core, XtensaCpu *cpu);
    void reset();
    bool handles(u32 address) const;
    bool read(u32 address, u64 apb_ticks, u64 systimer_ticks, unsigned xtal_mhz, unsigned apb_mhz, u32 &value);
    bool write(u32 address, u64 apb_ticks, u64 systimer_ticks, unsigned xtal_mhz, unsigned apb_mhz, u32 value);
    void advance(u64 apb_ticks, u64 systimer_ticks, unsigned xtal_mhz, unsigned apb_mhz);
    void set_source(unsigned source, bool active);
    void set_core_source(unsigned core, unsigned source, bool active);
    void raise_timg_wdt(unsigned group);
    bool source_can_wake(unsigned source) const;
    bool source_can_wake(unsigned source, unsigned core) const;
    bool next_event_ticks(u64 &apb_delta, u64 &systimer_delta, unsigned xtal_mhz, unsigned apb_mhz) const;

private:
    struct TimgTimer {
        u64 counter, captured, load, alarm, phase, last_apb;
        u32 config;
    } timg_[2][2];
    u32 timg_ena_[2], timg_raw_[2], timg_regclk_[2], timg_date_[2];
    u32 rtccali_cfg_[2], rtccali_cfg1_[2], rtccali_cfg2_[2];

    u32 systimer_conf_, systimer_date_;
    u32 systimer_op_[2];
    u64 systimer_counter_[2], systimer_captured_[2], systimer_load_[2];
    u64 systimer_target_[3], systimer_real_target_[3];
    u32 systimer_target_conf_[3];
    bool systimer_target_armed_[3];
    u32 systimer_ena_, systimer_raw_;

    XtensaCpu *cpus_[2];
    u8 matrix_[2][SOURCE_COUNT];
    bool sources_[2][SOURCE_COUNT];
    u32 matrix_clk_[2], matrix_date_[2];
    u32 previous_edges_[2];
public:
    /* Tick values at which advance() next has work to do. */
    void next_sync(u64 &apb, u64 &sys) const { apb = next_apb_; sys = next_sys_; }
private:
    u64 observed_apb_, synced_apb_, next_apb_;
    u64 observed_sys_, synced_sys_, next_sys_;

    void synchronize(u64 apb_ticks, u64 systimer_ticks, unsigned xtal_mhz, unsigned apb_mhz);
    void arm_systimer_target(unsigned index);
    void update_timer_sources();
    void schedule_next(u64 apb_ticks, u64 systimer_ticks, unsigned xtal_mhz, unsigned apb_mhz);
    void route();
};

#endif
