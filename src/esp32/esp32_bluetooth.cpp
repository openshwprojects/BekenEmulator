#include "esp32/esp32_bluetooth.h"
#include "esp/esp_state.h"

namespace {
typedef std::map<u32,u32> Registers;
const u32 STATE=esp_state::BLUETOOTH_ESP32;
const u32 ORIGIN=STATE,BIAS=STATE+8; /* two clock records, 16 bytes each */
const u32 PHASE=STATE+32,SLEEP_START=STATE+36,LP_HZ=STATE+44,LP_DIV=STATE+48;
const u32 WAKE_AT=STATE+52,CORRECT_AT=STATE+60;
const u32 TIMER_CLOCK=STATE+68,TIMER_AT=STATE+76,TIMER_ARMED=STATE+100;
const u32 CONTROL=0x3ff71030,MASK=0x3ff7100c,STATUS=0x3ff71010;
enum Phase { AWAKE=0,SLEEPING,WAKING,CORRECTING };
u32 get(const Registers &r,u32 a) {
    Registers::const_iterator i=r.find(a);return i==r.end()?0:i->second;
}
u64 get64(const Registers &r,u32 a) {return get(r,a)|(u64(get(r,a+4))<<32);}
void set64(Registers &r,u32 a,u64 v) {r[a]=(u32)v;r[a+4]=(u32)(v>>32);}
void erase64(Registers &r,u32 a) {r.erase(a);r.erase(a+4);}
u64 deadline(const Registers &r,u32 a) {return r.find(a)==r.end()?~u64(0):get64(r,a);}
u32 canonical(u32 a) {return a>=0x60000000u && a<0x60040000u?0x3ff40000u+a-0x60000000u:a;}
u64 clock_value(const Registers &r,unsigned core,u64 now) {
    const u64 origin=get64(r,ORIGIN+core*16),bias=get64(r,BIAS+core*16);
    /* RWBT sleep/correction controls its native clock. RWBLE has its own
     * timing generator; do not invent BLE sleep events from RWBT offsets. */
    return bias+((core || !get(r,PHASE)) && now>=origin?now-origin:0);
}
u32 timer_mask(unsigned timer) {return timer?0x07ffffffu:0x007fffffu;}
u32 timer_unit(unsigned timer) {return timer?625:10000;}
u32 timer_irq(unsigned timer) {return timer?0x200:0x400;}
void refresh_timers(Registers &r,u64 now) {
    const u64 clock=clock_value(r,0,now);
    for(unsigned i=0;i<2;++i) {
        const u32 at=TIMER_AT+i*16;
        if(!(get(r,TIMER_ARMED)&(1u<<i)) || get(r,PHASE)) {erase64(r,at);continue;}
        const u64 match=get64(r,TIMER_CLOCK+i*16),delta=match>clock?match-clock:0;
        if(delta>=~u64(0)-now)erase64(r,at);
        else set64(r,at,now+delta);
    }
}
void advance_timers(Registers &r,u64 now) {
    if(get(r,PHASE))return;
    bool changed=false;
    const u64 clock=clock_value(r,0,now);
    for(unsigned i=0;i<2;++i) {
        const u64 at=deadline(r,TIMER_AT+i*16);
        if(at==~u64(0) || now<at)continue;
        r[STATUS]=get(r,STATUS)|timer_irq(i);changed=true;
        /* A fixed comparator matches again after its counter wraps. ACK
         * clears the latch; it must not retrigger throughout the same slot. */
        const u64 match=get64(r,TIMER_CLOCK+i*16);
        const u64 period=(u64(timer_mask(i))+1)*timer_unit(i);
        const u64 delta=period-(clock-match)%period;
        if(delta>=~u64(0)-clock)r[TIMER_ARMED]=get(r,TIMER_ARMED)&~(1u<<i);
        else set64(r,TIMER_CLOCK+i*16,clock+delta);
    }
    if(changed)refresh_timers(r,now);
}
void pause(Registers &r,u64 now) {
    set64(r,BIAS,clock_value(r,0,now));set64(r,ORIGIN,now);
}
u32 lp_elapsed(const Registers &r,u64 now) {
    const u64 start=get64(r,SLEEP_START),elapsed=now>=start?now-start:0;
    const u64 divisor=u64(get(r,LP_DIV))*1000000u;
    if(!divisor)return 0;
    const u64 hz=get(r,LP_HZ);
    const u32 duration=get(r,0x3ff71034);
    if(!hz)return 0;
    const u64 numerator=u64(duration)*divisor;
    if(elapsed>=numerator/hz+(numerator%hz!=0))return duration;
    const u64 ticks=(elapsed/divisor)*hz+(elapsed%divisor)*hz/divisor;
    return ticks>duration?duration:(u32)ticks;
}
bool sleep_clock(const Registers &r,unsigned xtal_mhz,u32 &hz,u32 &div,std::string &error) {
    const u32 config=get(r,0x3ff000d8);
    /* IDF btdm_low_power_mode_init and libbtdm_lpclk_select_src program
     * XTAL/((DIV_NUM)+1), with fractional A cleared. At40MHz DIV_NUM79
     * gives the SDK's documented2us low-power clock period. */
    if((config&0x0f000000)!=0x04000000 || (config&0x00fff000) || !xtal_mhz || xtal_mhz>80) {
        error="unsupported ESP32 Bluetooth low-power clock source/divider";return false;
    }
    hz=xtal_mhz*1000000u;div=(get(r,0x3ff000d4)&4095)+1;return true;
}
void clear_power(Registers &r) {
    r[PHASE]=AWAKE;erase64(r,WAKE_AT);erase64(r,CORRECT_AT);
    r[CONTROL]=get(r,CONTROL)&~0x80008018u;
}
}

namespace esp32_bluetooth {
u64 clock_us(const Registers &r,bool ble,u64 now) {return clock_value(r,ble?1:0,now);}
u64 next_event(const Registers &r) {
    const u64 wake=deadline(r,WAKE_AT),correct=deadline(r,CORRECT_AT);
    u64 next=wake<correct?wake:correct;
    for(unsigned i=0;i<2;++i) {
        const u64 at=deadline(r,TIMER_AT+i*16);if(at<next)next=at;
    }
    return next;
}
bool interrupt(const Registers &r) {return (get(r,MASK)&get(r,STATUS))!=0;}
void advance(Registers &r,u64 now) {
    const u64 wake=deadline(r,WAKE_AT);
    if(get(r,PHASE)==SLEEPING && wake!=~u64(0) && now>=wake) {
        r[0x3ff71038]=lp_elapsed(r,wake);r[PHASE]=WAKING;
        r[CONTROL]=get(r,CONTROL)&~16u;
        r[STATUS]=get(r,STATUS)|4u;erase64(r,WAKE_AT);
    }
    const u64 correction=deadline(r,CORRECT_AT);
    if(get(r,PHASE)==CORRECTING && correction!=~u64(0) && now>=correction) {
        const u32 base=get(r,0x3ff71044),fine=get(r,0x3ff71040);
        const u64 coarse=u64(base&0x0fffffffu)*625/2;
        const u64 value=(base&0x80000000u)?get64(r,BIAS)+coarse+(625-fine)%625:
            coarse+624-fine;
        /* ROM r_rwbt_sleep_wakeup supplies relative elapsed time (bit31).
         * libbtdm hci_vendor_bt_clk_upd_cmd_handler supplies an absolute
         * native clock with bit31 clear. Bit3 polls until correction ends. */
        set64(r,BIAS,value);set64(r,ORIGIN,correction);
        clear_power(r);r[STATUS]=get(r,STATUS)|1u;
        refresh_timers(r,correction);
    }
    advance_timers(r,now);
}
Result read(Registers &r,u32 address,u32 &value,u64 now) {
    address=canonical(address);
    if(address!=CONTROL && address!=0x3ff71038 && address!=STATUS && address!=0x3ff71210)return UNHANDLED;
    advance(r,now);value=get(r,address);
    if(address==CONTROL)value=(value&~0x8000u)|(get(r,PHASE)?0x8000u:0u);
    if(address==0x3ff71038 && get(r,PHASE)==SLEEPING)value=lp_elapsed(r,now);
    return OK;
}
Result write(Registers &r,u32 address,u32 value,std::string &error,u64 now,unsigned xtal_mhz) {
    address=canonical(address);
    if(address==0x3ff710b4 || address==0x3ff710b8) {
        /* Official ESP32 rev300 ROM ke_timer_hw_set (4001a948) checks a
         * 23-bit 10ms target and IRQ10. ea_prog_timer (40014f88) checks a
         * 27-bit 625us target and IRQ9. The BLE registers at +0x200 have
         * different RF timing meanings and are deliberately excluded. */
        const unsigned timer=address==0x3ff710b8?1:0;
        const u32 mask=timer_mask(timer),unit=timer_unit(timer);
        if(value&~mask) {error="unsupported ESP32 Bluetooth timer target bits";return ERROR;}
        advance(r,now);
        const u64 clock=clock_value(r,0,now);
        const u64 slots=(value-u32(clock/unit))&mask;
        const u64 delta=slots?slots*unit-clock%unit:0;
        if(delta>=~u64(0)-clock || delta>=~u64(0)-now) {
            error="ESP32 Bluetooth timer deadline overflow";return ERROR;
        }
        r[address]=value;
        set64(r,TIMER_CLOCK+timer*16,clock+delta);
        r[TIMER_ARMED]=get(r,TIMER_ARMED)|(1u<<timer);
        refresh_timers(r,now);return OK;
    }
    if(address==STATUS || address==0x3ff71210 || address==0x3ff71038) {
        error="ESP32 Bluetooth hardware status is read-only";return ERROR;
    }
    if(address==0x3ff71018 || address==0x3ff71218) {
        advance(r,now);r[address-8]=get(r,address-8)&~value;r.erase(address);return OK;
    }
    if(address==0x3ff71000 || address==0x3ff71200) {
        const unsigned core=address==0x3ff71000?0:1;
        advance(r,now);
        if(value&0x40000000u) {
            set64(r,ORIGIN+core*16,now);set64(r,BIAS+core*16,0);
            r[address+0x1c]=0;r[address+0x20]=624;
            if(!core) {
                clear_power(r);r[TIMER_ARMED]=0;refresh_timers(r,now);
            }
        }
        r[address]=value&~0xc0000000u;return OK;
    }
    if(address==0x3ff7101c || address==0x3ff7121c) {
        advance(r,now);
        if(value&0x80000000u) {
            const unsigned core=address==0x3ff7101c?0:1;
            const u64 elapsed=clock_value(r,core,now),slots=elapsed/625;
            const u32 fine=(u32)(elapsed%625);
            const u32 base=core?(u32)(slots&0x07ffffffu):(u32)((slots*2+fine*2/625)&0x0fffffffu);
            value=(value&0x70000000u)|base;r[address+4]=624-fine;
        }
        r[address]=value;return OK;
    }
    if(address!=CONTROL)return UNHANDLED;
    advance(r,now);
    const u32 old=get(r,CONTROL),phase=get(r,PHASE);
    value&=~0x8000u; /* SLEEPSTAT is supplied by hardware, never by software. */
    const bool sleep=(value&0x80000000u) && !(old&0x80000000u);
    const bool early=(value&16) && !(old&16) && (sleep || phase==SLEEPING);
    const bool correct=(value&8) && !(old&8);
    u32 hz=get(r,LP_HZ),div=get(r,LP_DIV);
    u64 sleep_at=0,early_at=0;
    /* Validate the whole command before modifying clocks or event state. */
    if(sleep) {
        if(phase!=AWAKE){error="ESP32 Bluetooth sleep transition is busy";return ERROR;}
        if(!sleep_clock(r,xtal_mhz,hz,div,error))return ERROR;
        const u64 duration=u64(get(r,0x3ff71034))*div*1000000u;
        const u64 delta=duration/hz+(duration%hz!=0);
        if(delta>=~u64(0)-now){error="ESP32 Bluetooth sleep deadline overflow";return ERROR;}
        sleep_at=now+delta;
    }
    if(early) {
        const u64 num=u64(div)*1000000u;
        const u64 tick=num/hz+(num%hz!=0);
        if(tick>=~u64(0)-now){error="ESP32 Bluetooth wake deadline overflow";return ERROR;}
        early_at=now+tick;
    }
    if(correct) {
        if(get(r,0x3ff71040)>624 || (get(r,0x3ff71044)&0x70000000u)) {
            error="unsupported ESP32 Bluetooth clock correction";return ERROR;
        }
        if(sleep || phase==SLEEPING || phase==CORRECTING || now>=~u64(0)-1) {
            error="ESP32 Bluetooth clock correction is busy";return ERROR;
        }
    }
    if(sleep) {
        pause(r,now);r[LP_HZ]=hz;r[LP_DIV]=div;r[PHASE]=SLEEPING;
        set64(r,SLEEP_START,now);set64(r,WAKE_AT,sleep_at);r[0x3ff71038]=0;
        refresh_timers(r,now);
    }
    if(early && early_at<deadline(r,WAKE_AT)) {
        set64(r,WAKE_AT,early_at);
    }
    if(correct) {
        if(!get(r,PHASE))pause(r,now);
        /* Functional completion boundary; analog wake-up latency is not
         * modeled. Never complete synchronously in the command write. */
        r[PHASE]=CORRECTING;set64(r,CORRECT_AT,now+1);
        refresh_timers(r,now);
    }
    r[CONTROL]=value;return OK;
}
void reset(Registers &r,u64 now) {
    r.erase(r.lower_bound(STATE),r.lower_bound(STATE+0x10000));
    set64(r,ORIGIN,now);set64(r,ORIGIN+16,now);
}
}
