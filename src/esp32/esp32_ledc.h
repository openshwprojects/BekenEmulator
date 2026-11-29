#ifndef BK_ESP32_LEDC_H
#define BK_ESP32_LEDC_H

#include "common.h"

/* Classic ESP32 LEDC. Time is supplied by the machine, never wall time.
 * Counters and fades advance arithmetically, independent of PWM frequency.
 * Register layout: ESP-IDF v4.4 soc/esp32/include/soc/ledc_reg.h. */
class Esp32Ledc {
public:
    Esp32Ledc() { reset(); }
    void reset();
    static bool handles(u32 address);
    bool read(u32 address,u64 apb,u64 us,u32 &value);
    bool write(u32 address,u64 apb,u64 us,u32 value);
    void control(bool clock_enabled,bool held_reset,u64 apb,u64 us);
    bool output(unsigned signal,u64 apb,u64 us,bool &level) const;
    bool next_edge(unsigned signal,u64 apb,u64 us,u64 &apb_delta,u64 &us_delta) const;
    bool next_transition(unsigned signal,int level,u64 apb,u64 us,u64 &apb_delta,u64 &us_delta) const;
    void advance(u64 apb,u64 us);
    void advance_if_due(u64 apb,u64 us) {
        if(apb>=next_apb_ || us>=next_us_)advance(apb,us);
    }
    bool interrupt() const { return (raw_&enable_)!=0; }
    bool has_scheduled_event() const { return next_apb_!=~u64(0) || next_us_!=~u64(0); }
    bool next_event(u64 apb,u64 us,u64 &apb_delta,u64 &us_delta) const;
    bool channel_info(unsigned channel,unsigned apb_hz,u64 apb,u64 us,double &freq_hz,double &duty_pct) const;

private:
    struct Timer {
        u32 conf,active,phase,pending;
        u64 counter,cycles,stamp;
    } timers_[8];
    struct Channel {
        u32 conf0,hpoint,duty,conf1,live_hpoint,live_duty;
        u64 fade_origin;
        unsigned remaining;
    } channels_[16];
    u32 raw_,enable_,conf_,date_;
    bool clock_enabled_,held_reset_;
    u64 next_apb_,next_us_;

    unsigned source(unsigned timer) const;
    u64 source_time(unsigned timer,u64 apb,u64 us) const;
    bool running(unsigned timer) const;
    u64 period(unsigned timer) const;
    Timer projected(unsigned timer,u64 apb,u64 us) const;
    u32 projected_duty(unsigned channel,u64 counter) const;
    unsigned channel_timer(unsigned channel) const;
    void start(unsigned channel);
    void schedule(u64 apb,u64 us);
    void schedule_timer(unsigned timer,u64 counts,u64 apb,u64 us);
    bool edge_counts(unsigned signal,u64 apb,u64 us,u64 &counts) const;
};

#endif
