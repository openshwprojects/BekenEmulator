#include "esp32/esp32_ledc.h"
#include "esp/esp_machine.h"
#include <stdio.h>

namespace {
int checks;
#define CHECK(x) do {++checks;if(!(x)){printf("[FAIL] ESP32 LEDC line %d: %s\n",__LINE__,#x);return false;}} while(0)
const u32 BASE=0x3ff59000,APB=1u<<25,RESET=1u<<24,PAUSE=1u<<23,UPDATE=1u<<26;
const u32 TIMER0=BASE+0x140,LS_TIMER0=BASE+0x160;
const u32 RAW=BASE+0x180,STATUS=BASE+0x184,ENABLE=BASE+0x188,CLEAR=BASE+0x18c;

bool registers_and_counter()
{
    Esp32Ledc d;u32 v;u64 a,b;
    CHECK(d.read(TIMER0,0,0,v) && v==RESET);
    CHECK(d.read(BASE+12,0,0,v) && v==0x40000000);
    CHECK(d.read(BASE+0x1fc,0,0,v) && v==0x16031700);
    CHECK(!Esp32Ledc::handles(BASE+0x194) && !Esp32Ledc::handles(BASE+1));
    CHECK(!d.write(RAW,0,0,1) && !d.write(STATUS,0,0,1));
    CHECK(!d.write(BASE+16,0,0,1) && !d.write(TIMER0+4,0,0,1));
    CHECK(d.write(TIMER0,0,0,APB|(384<<5)|4)); /* fractional divider 1.5 */
    CHECK(d.read(TIMER0+4,30,0,v) && v==0); /* peripheral clock gated by reset default */
    d.control(true,false,30,0);
    CHECK(d.read(TIMER0+4,31,0,v) && v==0);
    CHECK(d.read(TIMER0+4,32,0,v) && v==1);
    CHECK(d.read(TIMER0+4,33,0,v) && v==2);
    CHECK(d.read(TIMER0+4,54,0,v) && v==0);
    CHECK(d.read(RAW,54,0,v) && v==1);
    CHECK(!d.next_event(54,0,a,b)); /* disabled IRQ does not generate idle work */
    CHECK(d.write(CLEAR,54,0,1));
    CHECK(d.write(ENABLE,54,0,1));
    CHECK(d.next_event(54,0,a,b) && a==24 && b==~u64(0));
    d.advance_if_due(77,0);CHECK(!d.interrupt());
    d.advance_if_due(78,0);CHECK(d.interrupt());
    CHECK(d.read(0x60019184,78,0,v) && v==1);
    CHECK(d.write(CLEAR,78,0,1) && !d.interrupt());
    CHECK(d.write(TIMER0,78,0,APB|(384<<5)|4|PAUSE));
    CHECK(d.read(TIMER0+4,10000,10,v) && v==0);
    CHECK(!d.next_event(10000,10,a,b));
    CHECK(d.write(TIMER0,10000,10,APB|(384<<5)|4));
    CHECK(d.read(TIMER0+4,10003,10,v) && v==2);
    d.control(false,false,10003,10);
    CHECK(d.read(TIMER0+4,20000,20,v) && v==2);
    d.control(true,false,20000,20);
    CHECK(d.read(TIMER0+4,20003,20,v) && v==4);
    d.control(true,true,20003,20);
    CHECK(d.write(TIMER0,20003,20,APB|(256<<5)|4));
    CHECK(d.read(TIMER0,20003,20,v) && v==RESET);
    d.control(true,false,20003,20);
    CHECK(d.read(BASE+12,20003,20,v) && v==0x40000000);
    CHECK(d.read(ENABLE,20003,20,v) && v==0);
    return true;
}

bool waveform_and_fade()
{
    Esp32Ledc d;u32 v;bool level;d.control(true,false,0,0);
    CHECK(d.write(TIMER0,0,0,APB|(256<<5)|4));
    CHECK(d.write(BASE+4,0,0,2));
    CHECK(d.write(BASE+8,0,0,4<<4));
    CHECK(d.write(BASE,0,0,4));
    CHECK(d.write(BASE+12,0,0,0xc0000000));
    CHECK(!d.output(70,0,0,level) && !d.output(87,0,0,level));
    for(unsigned i=0;i<48;++i) {
        CHECK(d.output(71,i,0,level));
        CHECK(level==((i%16)>=2 && (i%16)<6));
    }
    CHECK(d.read(BASE+12,16,0,v) && !(v&0x80000000));
    CHECK(d.read(RAW,16,0,v) && v==0x101); /* overflow and constant duty update */
    CHECK(d.write(BASE,16,0,8));
    CHECK(d.output(71,20,0,level) && level); /* disabled channel drives configured idle */
    CHECK(d.write(BASE,16,0,0));
    CHECK(d.output(71,20,0,level) && !level);
    CHECK(d.write(BASE,16,0,4));
    CHECK(d.write(BASE+4,16,0,14));
    CHECK(d.write(BASE+12,16,0,0xc0000000));
    CHECK(d.output(71,16,0,level) && level); /* HPOINT wraps across period */
    CHECK(d.output(71,18,0,level) && !level);
    CHECK(d.output(71,30,0,level) && level);
    CHECK(d.write(BASE+4,16,0,0));
    CHECK(d.write(BASE+8,16,0,(2<<4)|8));
    CHECK(d.write(BASE+12,16,0,0xc0000000));
    unsigned highs=0;
    for(unsigned i=16;i<272;++i) {CHECK(d.output(71,i,0,level));if(level)++highs;}
    CHECK(highs==40); /* 2.5 counts per 16-cycle period */
    CHECK(d.write(BASE+8,272,3,4<<4));
    CHECK(d.write(BASE+12,272,3,0xc0000000|(3<<20)|(2<<10)|2));
    CHECK(d.write(CLEAR,272,3,0xffffff));
    CHECK(d.write(ENABLE,272,3,1<<8));
    u64 a,b;CHECK(d.next_event(272,3,a,b) && a==96);
    CHECK(d.read(BASE+16,303,3,v) && v==4*16);
    CHECK(d.read(BASE+16,304,3,v) && v==6*16);
    CHECK(d.read(BASE+16,336,4,v) && v==8*16);
    CHECK(d.write(CLEAR,336,4,0xffffff));
    CHECK(d.read(BASE+16,367,4,v) && v==8*16);
    CHECK(!d.interrupt());
    d.advance_if_due(368,4);CHECK(d.interrupt());
    CHECK(d.read(BASE+16,368,4,v) && v==10*16);
    CHECK(d.read(BASE+12,368,4,v) && !(v&0x80000000));
    CHECK(d.write(CLEAR,368,4,0xffffff) && !d.interrupt());
    CHECK(d.write(BASE+8,368,4,8<<4));
    CHECK(d.write(BASE+12,368,4,0x80000000|(2<<20)|(1<<10)|3));
    CHECK(d.read(BASE+16,384,4,v) && v==5*16);
    CHECK(d.read(BASE+16,400,5,v) && v==2*16);
    return true;
}

bool low_speed_and_long_time()
{
    Esp32Ledc d;u32 v;bool level;u64 a,b;d.control(true,false,0,0);
    CHECK(d.write(LS_TIMER0,0,0,APB|(256<<5)|4));
    CHECK(d.read(LS_TIMER0+4,800,10,v) && v==0); /* LS divider awaits update */
    CHECK(d.write(LS_TIMER0,800,10,APB|(256<<5)|4|UPDATE));
    CHECK(d.read(LS_TIMER0,800,10,v) && v==(APB|(256<<5)|4));
    CHECK(d.read(LS_TIMER0+4,880,11,v) && v==8); /* default 8 MHz LS source */
    CHECK(d.write(BASE+0xa0+8,880,11,4<<4));
    CHECK(d.write(BASE+0xa0,880,11,4));
    CHECK(d.write(BASE+0xa0+12,880,11,0xc0000000));
    CHECK(d.read(BASE+0xa0+16,880,11,v) && v==0); /* channel needs its own update */
    CHECK(d.write(BASE+0xa0,880,11,4|16));
    CHECK(d.read(BASE+0xa0+16,880,11,v) && v==64);
    CHECK(d.output(79,960,12,level) && level);
    CHECK(d.write(BASE+0x190,960,12,1)); /* APB source for all LS timers */
    CHECK(d.read(LS_TIMER0+4,964,12,v) && v==4);
    CHECK(d.write(LS_TIMER0,964,12,(256<<5)|4|UPDATE|RESET));
    CHECK(d.write(LS_TIMER0,964,12,(256<<5)|4|UPDATE)); /* 1 MHz reference */
    CHECK(d.write(CLEAR,964,12,0xffffff));
    CHECK(d.write(ENABLE,964,12,1<<4));
    CHECK(d.next_event(964,12,a,b) && a==~u64(0) && b==16);
    CHECK(d.read(LS_TIMER0+4,2000,17,v) && v==5);
    CHECK(d.read(LS_TIMER0+4,0x10000000000ull,0x100000000ull+17,v) && v==5);
    CHECK(d.read(RAW,0x10000000000ull,0x100000000ull+17,v) && (v&(1<<4)));
    /* Independent channel/timer banks: exercise every signal index. */
    d.reset();d.control(true,false,0,0);
    for(unsigned i=0;i<8;++i)CHECK(d.write(TIMER0+i*8,0,0,APB|(256<<5)|4|(i>=4?UPDATE:0)));
    CHECK(d.write(BASE+0x190,0,0,1));
    for(unsigned i=0;i<16;++i) {
        const u32 ch=BASE+i*20;
        CHECK(d.write(ch,0,0,4|(i&3)));
        CHECK(d.write(ch+8,0,0,(i+1)<<4));
        CHECK(d.write(ch+12,0,0,0xc0000000));
        if(i>=8)CHECK(d.write(ch,0,0,4|16|(i&3)));
        CHECK(d.output(71+i,i,0,level) && level);
        CHECK(d.output(71+i,i+1,0,level) && (level==(i==15)));
    }
    return true;
}

bool high_speed_update_boundary()
{
    Esp32Ledc d;u32 v;u64 apb,us;d.control(true,false,0,0);
    CHECK(d.write(TIMER0,0,0,APB|(256<<5)|4));
    CHECK(d.read(TIMER0+4,6,0,v) && v==6);
    CHECK(d.write(TIMER0,6,0,APB|(512<<5)|3));
    CHECK(d.read(TIMER0,6,0,v) && v==(APB|(512<<5)|3));
    CHECK(d.next_event(6,0,apb,us) && apb==10); /* one internal update event */
    CHECK(d.read(TIMER0+4,15,0,v) && v==15); /* old period completes */
    CHECK(d.read(TIMER0+4,16,0,v) && v==0);
    CHECK(d.read(TIMER0+4,18,0,v) && v==1);
    CHECK(!d.next_event(18,0,apb,us)); /* no per-period work with interrupts masked */
    CHECK(d.read(TIMER0+4,31,0,v) && v==7);
    CHECK(d.read(TIMER0+4,32,0,v) && v==0);
    return true;
}

bool machine_gpio_and_wait()
{
    esp::FlashImage layout;layout.chip=esp::CHIP_ESP32;layout.app_index=layout.boot_index=0;
    esp::Image image;image.chip=layout.chip;image.entry_point=0x40080000;
    esp::Segment segment;segment.address=image.entry_point;segment.data.assign(0x400,'\0');
    segment.data.replace(0,3,"\x00\x70\x00",3); /* WAITI 0 */
    image.segments.push_back(segment);layout.images.push_back(image);
    EspMachine m(layout.chip);u32 v;bool in,out,en;
    CHECK(m.load(Bytes(0x100000,'\xff'),layout,false));
    CHECK(m.write(0x3ff000c0,4,1<<11));
    CHECK(m.write(TIMER0,4,APB|(256<<5)|4));
    CHECK(m.write(BASE,4,4) && m.write(BASE+8,4,8<<4) && m.write(BASE+12,4,0xc0000000));
    CHECK(m.write(0x3ff44530+18*4,4,71)); /* LEDC high-speed channel0 -> GPIO18 */
    CHECK(m.gpio_state(18,in,out,en) && in && out && en);
    CHECK(m.write(0x3ff44530+18*4,4,71|(1<<9)));
    CHECK(m.gpio_state(18,in,out,en) && !in && !out && en);
    CHECK(m.write(0x3ff44530+18*4,4,71|(1<<10)));
    CHECK(m.gpio_state(18,in,out,en) && out && !en); /* GPIO-controlled output enable */
    CHECK(m.write(0x3ff44024,4,1<<18));
    CHECK(m.gpio_state(18,in,out,en) && in && out && en);
    CHECK(m.write(0x3ff44530+34*4,4,71));
    CHECK(m.gpio_state(34,in,out,en) && !en); /* physical input-only pad */
    CHECK(!m.gpio_state(20,in,out,en));
    CHECK(m.write(ENABLE,4,1<<8));
    CHECK(m.write(0x3ff00104+43*4,4,0));
    CHECK(m.write(0x3ff00218+43*4,4,2));
    CHECK(!(m.cpu(1).special(XT_SR_INTERRUPT)&4));
    /* A core held in reset is detached from the interrupt matrix. Release
     * APP's clock/reset; with no boot address it remains parked in ROM. */
    CHECK(m.write(0x3ff00030,4,1) && m.write(0x3ff0002c,4,0));
    m.cpu().set_special(XT_SR_VECBASE,image.entry_point);
    m.cpu().set_special(XT_SR_PS,0x40000);m.cpu().set_special(XT_SR_INTENABLE,1);
    CHECK(m.step()==XTENSA_OK);
    CHECK(m.cpu().pc()==image.entry_point+0x300);
    CHECK(m.cpu().special(XT_SR_CCOUNT)==16 && m.instructions()==1);
    CHECK(m.cpu().special(XT_SR_INTERRUPT)&1);
    CHECK(m.cpu(1).special(XT_SR_INTERRUPT)&4);
    CHECK(m.read(STATUS,4,v,false) && v==(1<<8));
    CHECK(m.write(CLEAR,4,1<<8) && !(m.cpu().special(XT_SR_INTERRUPT)&1));
    CHECK(!(m.cpu(1).special(XT_SR_INTERRUPT)&4));
    CHECK(m.write(0x3ff000c4,4,1<<11));
    CHECK(m.read(TIMER0,4,v,false) && v==RESET);
    CHECK(m.read(BASE+16,4,v,false) && v==0);
    CHECK(m.load(Bytes(0x100000,'\xff'),layout,false));
    CHECK(m.read(ENABLE,4,v,false) && v==0);
    CHECK(m.step()==XTENSA_WAIT);
    /* A PWM falling edge loops through the input pad and wakes WAITI via
     * GPIO, with the LEDC interrupt completely disabled. */
    CHECK(m.load(Bytes(0x100000,'\xff'),layout,false));
    CHECK(m.write(0x3ff000c0,4,1<<11));
    CHECK(m.write(TIMER0,4,APB|(256<<5)|4));
    CHECK(m.write(BASE,4,4) && m.write(BASE+8,4,8<<4) && m.write(BASE+12,4,0xc0000000));
    CHECK(m.write(0x3ff44530+18*4,4,71));
    CHECK(m.write(0x3ff44088+18*4,4,(4<<13)|(2<<7))); /* PRO falling edge */
    CHECK(m.write(0x3ff00104+22*4,4,0));
    m.cpu().set_special(XT_SR_VECBASE,image.entry_point);
    m.cpu().set_special(XT_SR_PS,0x40000);m.cpu().set_special(XT_SR_INTENABLE,1);
    CHECK(m.step()==XTENSA_OK && m.cpu().pc()==image.entry_point+0x300);
    CHECK(m.cpu().special(XT_SR_CCOUNT)==8 && m.instructions()==1);
    CHECK(m.read(0x3ff44044,4,v,false) && v==(1<<18));
    CHECK(m.write(0x3ff4404c,4,1<<18));
    CHECK(!(m.cpu().special(XT_SR_INTERRUPT)&1));
    m.cpu().set_pc(image.entry_point);m.cpu().set_special(XT_SR_PS,0x40000);
    CHECK(m.step()==XTENSA_OK && m.cpu().special(XT_SR_CCOUNT)==24);
    CHECK(m.instructions()==2);
    CHECK(m.write(0x3ff4404c,4,1<<18));
    CHECK(m.set_gpio_input(18,0)); /* externally clamped pads have no PWM input edges */
    m.cpu().set_pc(image.entry_point);m.cpu().set_special(XT_SR_PS,0x40000);
    CHECK(m.step()==XTENSA_WAIT);
    /* A ROM delay can skip whole periods, returning to the same pin level.
     * Its intervening falling edge must still latch without per-edge work. */
    CHECK(m.load(Bytes(0x100000,'\xff'),layout,false));
    CHECK(m.write(0x3ff000c0,4,1<<11));
    CHECK(m.write(TIMER0,4,APB|(256<<5)|4));
    CHECK(m.write(BASE,4,4) && m.write(BASE+8,4,8<<4) && m.write(BASE+12,4,0xc0000000));
    CHECK(m.write(0x3ff44530+18*4,4,71));
    CHECK(m.write(0x3ff44088+18*4,4,(4<<13)|(2<<7)));
    m.cpu().set_pc(0x40008534);m.cpu().set_reg(0,image.entry_point);m.cpu().set_reg(2,10);
    m.cpu().set_special(XT_SR_PS,0x40000);
    CHECK(m.step()==XTENSA_OK && m.elapsed_us()==10);
    CHECK(m.gpio_state(18,in,out,en) && in);
    CHECK(m.read(0x3ff44044,4,v,false) && (v&(1<<18)));
    CHECK(m.write(0x3ff4404c,4,1<<18));
    CHECK(m.read(0x3ff44044,4,v,false) && !(v&(1<<18)));
    /* RTC hold must capture the routed PWM level, not the GPIO_OUT latch. */
    CHECK(m.write(0x3ff44530+4*4,4,71));
    CHECK(m.gpio_state(4,in,out,en) && out && en);
    CHECK(m.write(0x3ff480c8,4,1<<8));
    CHECK(m.write(0x3ff48474,4,1<<11)); /* digital-only GPIO18 holds routed PWM */
    CHECK(m.write(BASE,4,0));
    CHECK(m.gpio_state(4,in,out,en) && out && en);
    CHECK(m.gpio_state(18,in,out,en) && out && en);
    CHECK(m.read(0x3ff44044,4,v,false) && !(v&(1<<18))); /* held PWM has no falling edge */
    CHECK(m.write(0x3ff480c8,4,0));
    CHECK(m.gpio_state(4,in,out,en) && !out && en);
    CHECK(m.write(0x3ff48474,4,0));
    CHECK(m.gpio_state(18,in,out,en) && !out && en);
    CHECK(m.read(0x3ff44044,4,v,false) && (v&(1<<18)));
    return true;
}
}

int esp32_ledc_tests()
{
    checks=0;
    return registers_and_counter() && waveform_and_fade() && low_speed_and_long_time() && high_speed_update_boundary() &&
        machine_gpio_and_wait()?checks:-1;
}
