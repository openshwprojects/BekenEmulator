#include "esp32/esp32_ledc.h"
#include <string.h>

namespace {
const u32 BASE=0x3ff59000,START=0x80000000u,RESET=1u<<24,PAUSE=1u<<23;
const u64 NEVER=~u64(0);
u32 offset(u32 address) {
    if(address>=0x60019000 && address<0x60019200)address-=0x60019000-BASE;
    return address-BASE;
}
u64 add_saturated(u64 a,u64 b) { return a>NEVER-b?NEVER:a+b; }
}

void Esp32Ledc::reset()
{
    memset(timers_,0,sizeof(timers_));memset(channels_,0,sizeof(channels_));
    for(unsigned i=0;i<8;++i)timers_[i].conf=timers_[i].active=RESET;
    for(unsigned i=0;i<16;++i)channels_[i].conf1=1u<<30;
    raw_=enable_=conf_=0;date_=0x16031700;
    clock_enabled_=held_reset_=false;next_apb_=next_us_=NEVER;
}

bool Esp32Ledc::handles(u32 address)
{
    const u32 off=offset(address);
    return !(off&3) && (off<=0x190 || off==0x1fc);
}

unsigned Esp32Ledc::source(unsigned timer) const
{
    if(!(timers_[timer].active&(1u<<25)))return 1; /* 1 MHz reference */
    return timer<4 || (conf_&1)?0:8; /* APB or nominal internal 8 MHz */
}

u64 Esp32Ledc::source_time(unsigned timer,u64 apb,u64 us) const
{
    const unsigned clock=source(timer);
    return clock?us*clock:apb;
}

bool Esp32Ledc::running(unsigned timer) const
{
    const u32 conf=timers_[timer].active;
    return clock_enabled_ && !held_reset_ && !(conf&(RESET|PAUSE)) &&
        (conf&31)>0 && (conf&31)<=20 && ((conf>>5)&0x3ffff)!=0;
}

u64 Esp32Ledc::period(unsigned timer) const
{
    const unsigned bits=timers_[timer].active&31;
    return bits<=20?u64(1)<<bits:1;
}

Esp32Ledc::Timer Esp32Ledc::projected(unsigned timer,u64 apb,u64 us) const
{
    Timer t=timers_[timer];
    const u64 now=source_time(timer,apb,us);
    if(running(timer) && now>=t.stamp) {
        u32 div=(t.active>>5)&0x3ffff;
        u64 elapsed=now-t.stamp;
        if(t.pending) {
            const u64 remaining=period(timer)-t.counter;
            const u64 until=(remaining*div-t.phase+255)/256;
            if(elapsed>=until) {
                elapsed-=until;++t.cycles;t.counter=t.phase=0;
                t.active=(t.active&~0x7fffffu)|(t.pending&0x7fffff);
                t.pending=0;div=(t.active>>5)&0x3ffff;
            }
        }
        const unsigned bits=t.active&31;
        if(!div || bits==0 || bits>20) {t.stamp=now;return t;}
        /* Divide before multiplying: long sleeps never overflow delta*256. */
        const u64 fraction=(elapsed%div)*256+t.phase;
        t.counter+=(elapsed/div)*256+fraction/div;
        t.phase=(u32)(fraction%div);
        const u64 span=u64(1)<<bits;
        t.cycles+=t.counter/span;t.counter%=span;
    }
    t.stamp=now;
    return t;
}

unsigned Esp32Ledc::channel_timer(unsigned channel) const
{
    return (channel>=8?4:0)+(channels_[channel].conf0&3);
}

u32 Esp32Ledc::projected_duty(unsigned channel,u64 counter) const
{
    const Channel &c=channels_[channel];
    if(!c.remaining || counter<c.fade_origin)return c.live_duty;
    const unsigned cycles=(c.conf1>>10)&1023;
    const u64 interval=cycles?cycles:1;
    u64 steps=(counter-c.fade_origin)/interval;
    if(steps>c.remaining)steps=c.remaining;
    const u64 change=steps*(c.conf1&1023)*16;
    if(c.conf1&(1u<<30)) {
        const u64 duty=c.live_duty+change;
        return duty>0x1ffffff?0x1ffffff:(u32)duty;
    }
    return change>c.live_duty?0:c.live_duty-(u32)change;
}

void Esp32Ledc::advance(u64 apb,u64 us)
{
    for(unsigned i=0;i<8;++i) {
        const Timer next=projected(i,apb,us);
        if(next.cycles!=timers_[i].cycles)raw_|=1u<<i;
        timers_[i]=next;
    }
    for(unsigned i=0;i<16;++i) {
        Channel &c=channels_[i];
        if(!c.remaining)continue;
        const unsigned timer=channel_timer(i),cycles=(c.conf1>>10)&1023;
        const u64 count=timers_[timer].cycles;
        if(count<c.fade_origin)continue;
        const u64 interval=cycles?cycles:1;
        u64 steps=(count-c.fade_origin)/interval;
        if(steps>c.remaining)steps=c.remaining;
        c.live_duty=projected_duty(i,count);
        c.fade_origin+=steps*interval;c.remaining-=(unsigned)steps;
        if(!c.remaining) {c.conf1&=~START;raw_|=1u<<(8+i);}
    }
    schedule(apb,us);
}

void Esp32Ledc::schedule_timer(unsigned timer,u64 counts,u64 apb,u64 us)
{
    if(!running(timer))return;
    const Timer &t=timers_[timer];
    const u64 div=(t.active>>5)&0x3ffff;
    if(counts>NEVER/div)return;
    const u64 numerator=counts*div;
    const u64 ticks=numerator>t.phase?(numerator-t.phase+255)/256:0;
    const unsigned clock=source(timer);
    if(clock) {
        const u64 deadline=add_saturated(us,(ticks+clock-1)/clock);
        if(deadline<next_us_)next_us_=deadline;
    } else {
        const u64 deadline=add_saturated(apb,ticks);
        if(deadline<next_apb_)next_apb_=deadline;
    }
}

void Esp32Ledc::schedule(u64 apb,u64 us)
{
    next_apb_=next_us_=NEVER;
    const u32 pending=enable_&~raw_;
    if(!clock_enabled_ || held_reset_)return;
    /* High-speed divider/resolution changes latch at the next overflow,
     * even if its interrupt is masked. Only this single internal event is
     * scheduled; ordinary masked PWM cycles cost no interpreter work. */
    for(unsigned i=0;i<4;++i)if(timers_[i].pending)
        schedule_timer(i,period(i)-timers_[i].counter,apb,us);
    if(!pending)return;
    for(unsigned i=0;i<8;++i)if(pending&(1u<<i))
        schedule_timer(i,period(i)-timers_[i].counter,apb,us);
    for(unsigned i=0;i<16;++i)if((pending&(1u<<(8+i))) && channels_[i].remaining) {
        const Channel &c=channels_[i];const unsigned timer=channel_timer(i);
        const unsigned cycles=(c.conf1>>10)&1023;
        const u64 end=c.fade_origin+(cycles?cycles:1)*c.remaining;
        const u64 remaining=end>timers_[timer].cycles?end-timers_[timer].cycles:0;
        schedule_timer(timer,remaining?remaining*period(timer)-timers_[timer].counter:0,apb,us);
    }
}

bool Esp32Ledc::next_event(u64 apb,u64 us,u64 &apb_delta,u64 &us_delta) const
{
    apb_delta=next_apb_==NEVER?NEVER:(next_apb_>apb?next_apb_-apb:0);
    us_delta=next_us_==NEVER?NEVER:(next_us_>us?next_us_-us:0);
    return next_apb_!=NEVER || next_us_!=NEVER;
}

void Esp32Ledc::control(bool enabled,bool reset_asserted,u64 apb,u64 us)
{
    advance(apb,us);
    if(reset_asserted)reset();
    clock_enabled_=enabled;held_reset_=reset_asserted;
    for(unsigned i=0;i<8;++i)timers_[i].stamp=source_time(i,apb,us);
    schedule(apb,us);
}

void Esp32Ledc::start(unsigned channel)
{
    Channel &c=channels_[channel];
    c.live_hpoint=c.hpoint;c.live_duty=c.duty;
    if(!(c.conf1&START))return;
    c.remaining=(c.conf1>>20)&1023;
    /* A constant-duty update is still a one-period hardware operation. */
    if(!c.remaining)c.remaining=1;
    c.fade_origin=timers_[channel_timer(channel)].cycles;
}

bool Esp32Ledc::read(u32 address,u64 apb,u64 us,u32 &value)
{
    if(!handles(address))return false;
    advance(apb,us);const u32 off=offset(address);
    if(off<0x140) {
        const Channel &c=channels_[off/20];
        switch(off%20) {
        case 0:value=c.conf0;break;
        case 4:value=c.hpoint;break;
        case 8:value=c.duty;break;
        case 12:value=c.conf1;break;
        default:value=c.live_duty;break;
        }
    } else if(off<0x180) {
        const unsigned timer=(off-0x140)/8;
        value=(off&4)?(u32)timers_[timer].counter:timers_[timer].conf;
    } else switch(off) {
    case 0x180:value=raw_;break;
    case 0x184:value=raw_&enable_;break;
    case 0x188:value=enable_;break;
    case 0x18c:value=0;break;
    case 0x190:value=conf_;break;
    default:value=date_;break;
    }
    return true;
}

bool Esp32Ledc::write(u32 address,u64 apb,u64 us,u32 value)
{
    if(!handles(address))return false;
    const u32 off=offset(address);
    if((off<0x140 && off%20==16) || (off>=0x140 && off<0x180 && (off&4)) ||
        off==0x180 || off==0x184)return false;
    if(held_reset_)return true;
    advance(apb,us);
    if(off<0x140) {
        const unsigned ch=off/20;Channel &c=channels_[ch];
        switch(off%20) {
        case 0:
            c.conf0=value&(ch==0?0x8000000fu:ch>=8?0x1fu:0xfu);
            if(ch>=8 && (value&16)) {start(ch);c.conf0&=~16u;}
            break;
        case 4:c.hpoint=value&0xfffff;break;
        case 8:c.duty=value&0x1ffffff;break;
        case 12:
            c.conf1=value;
            if(ch<8 && (value&START))start(ch);
            if(!(value&START))c.remaining=0;
            break;
        }
    } else if(off<0x180) {
        const unsigned i=(off-0x140)/8;Timer &t=timers_[i];
        const bool was_running=running(i);
        const u32 old_active=t.active;
        t.conf=value&(i<4?0x03ffffff:0x07ffffff);
        if(i<4) {
            t.active=(t.active&0x7fffff)|(t.conf&~0x7fffffu);
            if(was_running && !(t.active&(RESET|PAUSE)) && (t.active&0x7fffff)!=(t.conf&0x7fffff))
                t.pending=(t.conf&0x7fffff)|0x80000000u;
            else {t.active=t.conf;t.pending=0;}
        } else if(value&(1u<<26))t.active=t.conf&0x03ffffff;
        else t.active=(t.active&~(RESET|PAUSE))|(t.conf&(RESET|PAUSE));
        t.conf&=~(1u<<26);
        if((t.active^old_active)&0x027fffe0)t.phase=0;
        if(t.active&RESET) {
            t.counter=t.phase=0;
            for(unsigned c=0;c<16;++c)if(channel_timer(c)==i)channels_[c].fade_origin=t.cycles;
        }
        else t.counter%=period(i);
        t.stamp=source_time(i,apb,us);
    } else switch(off) {
    case 0x188:enable_=value&0xffffff;break;
    case 0x18c:raw_&=~value;break;
    case 0x190:
        conf_=value&1;
        for(unsigned i=4;i<8;++i)timers_[i].stamp=source_time(i,apb,us);
        break;
    default:date_=value;break;
    }
    schedule(apb,us);return true;
}

bool Esp32Ledc::output(unsigned signal,u64 apb,u64 us,bool &level) const
{
    if(signal<71 || signal>86)return false;
    const unsigned ch=signal-71,timer=channel_timer(ch);
    const Channel &c=channels_[ch];
    if(!(c.conf0&4)) {level=(c.conf0&8)!=0;return true;}
    const Timer t=projected(timer,apb,us);
    const unsigned bits=t.active&31;
    const u64 span=bits<=20?u64(1)<<bits:1,phase=t.counter;
    const u32 duty=projected_duty(ch,t.cycles);
    /* Four fractional bits distribute one extra high count across 16 PWM
     * periods, so the mean duty is preserved without generating edges. */
    const u64 cycle=t.cycles&15;
    const unsigned extra=unsigned(((cycle+1)*(duty&15))/16-(cycle*(duty&15))/16);
    const u64 width=(duty>>4)+extra;
    level=width>=span || (c.live_hpoint<span && ((phase+span-c.live_hpoint)%span)<width);
    return true;
}

bool Esp32Ledc::edge_counts(unsigned signal,u64 apb,u64 us,u64 &counts) const
{
    if(signal<71 || signal>86)return false;
    const unsigned ch=signal-71,timer=channel_timer(ch);
    const Channel &c=channels_[ch];
    if(!(c.conf0&4) || !running(timer))return false;
    const Timer t=projected(timer,apb,us);
    const unsigned bits=t.active&31;
    if(!bits || bits>20)return false;
    const u64 span=u64(1)<<bits,phase=t.counter;
    const u32 duty=projected_duty(ch,t.cycles);
    const unsigned fraction=duty&15,cycle=(unsigned)(t.cycles&15);
    const u64 width=(duty>>4)+((cycle+1)*fraction/16-cycle*fraction/16);
    counts=NEVER;
    if(width && width<span && c.live_hpoint<span) {
        const u64 rise=(c.live_hpoint+span-phase)%span;
        const u64 fall=(c.live_hpoint+width+span-phase)%span;
        counts=rise?rise:span;
        if((fall?fall:span)<counts)counts=fall?fall:span;
    }
    if((fraction || t.pending) && span-phase<counts)counts=span-phase;
    if(c.remaining) {
        const unsigned cycles=(c.conf1>>10)&1023,interval=cycles?cycles:1;
        const u64 elapsed=t.cycles>=c.fade_origin?t.cycles-c.fade_origin:0;
        const u64 steps=elapsed/interval;
        if(steps<c.remaining) {
            const u64 distance=(interval-elapsed%interval)*span-phase;
            if(distance<counts)counts=distance;
        }
    }
    return counts!=NEVER;
}

bool Esp32Ledc::next_edge(unsigned signal,u64 apb,u64 us,u64 &apb_delta,u64 &us_delta) const
{
    u64 counts;
    if(!edge_counts(signal,apb,us,counts))return false;
    const unsigned timer=channel_timer(signal-71),clock=source(timer);
    const Timer t=projected(timer,apb,us);
    const u64 div=(t.active>>5)&0x3ffff;
    if(!div || counts>NEVER/div)return false;
    const u64 numerator=counts*div;
    const u64 ticks=numerator>t.phase?(numerator-t.phase+255)/256:1;
    apb_delta=clock?NEVER:ticks;
    us_delta=clock?(ticks+clock-1)/clock:NEVER;
    return true;
}

bool Esp32Ledc::next_transition(unsigned signal,int level,u64 apb,u64 us,u64 &apb_delta,u64 &us_delta) const
{
    bool previous;
    if(!output(signal,apb,us,previous))return false;
    u64 next_apb=apb,next_us=us;
    /* Fractional duty repeats every sixteen periods. A fade step jumps
     * directly to its programmed cycle count, rather than polling cycles. */
    for(unsigned events=0;events<64;++events) {
        u64 a,b;bool current;
        if(!next_edge(signal,next_apb,next_us,a,b))return false;
        if(a!=NEVER)next_apb=add_saturated(next_apb,a?a:1);
        if(b!=NEVER)next_us=add_saturated(next_us,b?b:1);
        if(!output(signal,next_apb,next_us,current))return false;
        if(current!=previous && (level<0 || current==(level!=0))) {
            apb_delta=next_apb==apb?NEVER:next_apb-apb;
            us_delta=next_us==us?NEVER:next_us-us;
            return true;
        }
        previous=current;
    }
    return false;
}

bool Esp32Ledc::channel_info(unsigned channel,unsigned apb_hz,u64 apb,u64 us,double &freq_hz,double &duty_pct) const
{
    if(channel>=16 || !clock_enabled_ || held_reset_)return false;
    const Channel &c=channels_[channel];
    if(!(c.conf0&4))return false;
    const unsigned timer=channel_timer(channel);
    if(!running(timer))return false;
    const Timer t=projected(timer,apb,us);
    const unsigned bits=t.active&31;
    const u32 div=(t.active>>5)&0x3ffff;
    if(!bits || bits>20 || !div)return false;
    const u64 span=u64(1)<<bits;
    const unsigned src=source(timer);
    const double clk=src?double(src)*1000000.0:double(apb_hz);
    freq_hz=(clk*256.0)/(double(div)*double(span));
    const u32 duty=projected_duty(channel,t.cycles);
    duty_pct=(double(duty)*100.0)/(16.0*double(span));
    if(duty_pct>100.0)duty_pct=100.0;
    return true;
}
