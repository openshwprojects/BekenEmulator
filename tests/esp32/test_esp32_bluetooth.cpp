#include "esp32/esp32_bluetooth.h"
#include "esp32/esp32_phy.h"
#include <cstdio>

namespace {
typedef std::map<u32,u32> Registers;
const u32 CONTROL=0x3ff71030,MASK=0x3ff7100c,STATUS=0x3ff71010;
void init(Registers &r) {
    r.clear();esp32_phy::reset_bluetooth(r,0);
    r[0x3ff000d8]=0x04000001;r[0x3ff000d4]=79;r[0x3ff71034]=1000;
}
bool put(Registers &r,u32 address,u32 value,u64 now=0,unsigned xtal=40) {
    std::string error;
    return esp32_phy::write(r,address,value,error,now,xtal)==esp32_phy::OK;
}
u32 peek(Registers &r,u32 address,u64 now=0) {
    u32 value=0xdeadbeef;esp32_phy::read(r,address,value,now);return value;
}
}

int esp32_bluetooth_tests() {
    int checks=0;
#define BT_CHECK(x) do { ++checks; if(!(x)) { std::printf("ESP32 Bluetooth failure line %d: %s\n",__LINE__,#x);return -1; } } while(0)
    Registers r;init(r);
    BT_CHECK(esp32_bluetooth::next_event(r)==~u64(0));
    BT_CHECK(peek(r,CONTROL)==0);
    BT_CHECK(put(r,CONTROL,0x8000)); /* Hardware acknowledgement is read-only. */
    BT_CHECK(peek(r,CONTROL)==0);
    BT_CHECK(put(r,CONTROL,0x80000007,1000));
    BT_CHECK(peek(r,CONTROL,1000)==0x80008007);
    BT_CHECK(esp32_bluetooth::next_event(r)==3000);
    BT_CHECK(peek(r,0x3ff71038,1001)==0);
    BT_CHECK(peek(r,0x3ff71038,1002)==1);
    BT_CHECK(peek(r,0x3ff71038,1501)==250);
    BT_CHECK(put(r,0x3ff7101c,0x80000000,1500));
    BT_CHECK(peek(r,0x3ff7101c)==3 && peek(r,0x3ff71020)==249);
    BT_CHECK(put(r,0x3ff7121c,0x80000000,1500));
    BT_CHECK(peek(r,0x3ff7121c)==2 && peek(r,0x3ff71220)==374);
    esp32_bluetooth::advance(r,2999);
    BT_CHECK(peek(r,STATUS,2999)==0 && !esp32_bluetooth::interrupt(r));
    esp32_bluetooth::advance(r,3000);
    BT_CHECK(peek(r,STATUS,3000)==4 && !esp32_bluetooth::interrupt(r));
    BT_CHECK(peek(r,0x3ff71038,3000)==1000);
    BT_CHECK(esp32_bluetooth::next_event(r)==~u64(0));
    BT_CHECK(put(r,MASK,4,3000) && esp32_bluetooth::interrupt(r));
    BT_CHECK(!put(r,STATUS,0,3000));
    BT_CHECK(!put(r,0x3ff71038,0,3000));
    BT_CHECK(peek(r,0x3ff71038,5000)==1000); /* Wake count is latched. */

    /* ROM r_rwbt_sleep_wakeup converts 1000 LP cycles to 2000 us, then
     * writes a relative correction of 6 halfslots plus 125 us. */
    BT_CHECK(put(r,CONTROL,7,3001));
    BT_CHECK(put(r,0x3ff71044,0x80000006,3001));
    BT_CHECK(put(r,0x3ff71040,500,3001));
    BT_CHECK(put(r,0x3ff71018,~0u,3001));
    BT_CHECK(put(r,MASK,5,3001));
    BT_CHECK(put(r,CONTROL,15,3001));
    BT_CHECK(esp32_bluetooth::next_event(r)==3002);
    BT_CHECK(peek(r,CONTROL,3001)==0x800f && !esp32_bluetooth::interrupt(r));
    esp32_bluetooth::advance(r,3002);
    BT_CHECK(peek(r,CONTROL,3002)==7);
    BT_CHECK(peek(r,STATUS,3002)==1 && esp32_bluetooth::interrupt(r));
    BT_CHECK(put(r,0x3ff7101c,0x80000000,3002));
    BT_CHECK(peek(r,0x3ff7101c)==9 && peek(r,0x3ff71020)==124);
    BT_CHECK(put(r,0x60031018,1,3002) && !esp32_bluetooth::interrupt(r));
    BT_CHECK(peek(r,0x3ff71018)==0);
    BT_CHECK(put(r,0x3ff7101c,0x80000000,3627));
    BT_CHECK(peek(r,0x3ff7101c)==11 && peek(r,0x3ff71020)==124);

    /* A real POWCT trace requests wake well before its long sleep duration.
     * Deliver the IRQ only at the next supported LP clock boundary. */
    init(r);BT_CHECK(put(r,MASK,4));
    BT_CHECK(put(r,CONTROL,0x80000007,1000));
    BT_CHECK(put(r,CONTROL,0x80000017,1010));
    BT_CHECK(esp32_bluetooth::next_event(r)==1012);
    esp32_bluetooth::advance(r,1011);
    BT_CHECK(!esp32_bluetooth::interrupt(r));
    esp32_bluetooth::advance(r,1012);
    BT_CHECK(esp32_bluetooth::interrupt(r));
    BT_CHECK(peek(r,0x3ff71038,1012)==6);
    BT_CHECK(peek(r,CONTROL,1012)==0x80008007);
    BT_CHECK(put(r,CONTROL,7,1013));
    BT_CHECK(put(r,0x3ff71044,0x80000000,1013));
    BT_CHECK(put(r,0x3ff71040,613,1013));
    BT_CHECK(put(r,CONTROL,15,1013));
    esp32_bluetooth::advance(r,1014);
    BT_CHECK(put(r,0x3ff7101c,0x80000000,1014));
    BT_CHECK(peek(r,0x3ff7101c)==3 && peek(r,0x3ff71020)==237);
    BT_CHECK(peek(r,STATUS)==5); /* Distinct causes survive until acknowledged. */

    /* Absolute correction is used by the real controller's vendor clock
     * command. Even coarse halfslots with fine 624 start at the slot edge. */
    init(r);BT_CHECK(put(r,0x3ff71044,8,20));
    BT_CHECK(put(r,0x3ff71040,624,20));
    BT_CHECK(put(r,CONTROL,8,20));
    BT_CHECK(peek(r,CONTROL,20)==0x8008);
    BT_CHECK(peek(r,CONTROL,21)==0);
    BT_CHECK(put(r,0x3ff7101c,0x80000000,21));
    BT_CHECK(peek(r,0x3ff7101c)==8 && peek(r,0x3ff71020)==624);
    BT_CHECK(put(r,0x3ff7101c,0x80000000,334));
    BT_CHECK(peek(r,0x3ff7101c)==9 && peek(r,0x3ff71020)==311);

    /* Unsupported clock sources and malformed compound commands fail
     * transactionally, before starting clocks or exposing interrupts. */
    for(unsigned mode=0;mode<5;++mode) {
        init(r);
        if(mode==0)r[0x3ff000d8]=0;
        if(mode==1)r[0x3ff000d8]=0x05000000;
        if(mode==2)r[0x3ff000d8]=0x04001000;
        if(mode==3)r[0x3ff71040]=625;
        const Registers before=r;
        BT_CHECK(!put(r,CONTROL,mode>=3?0x80000008:0x80000000,100));
        BT_CHECK(r==before);
    }
    init(r);r[0x3ff71044]=0x10000000;
    Registers before=r;
    BT_CHECK(!put(r,CONTROL,8,100) && r==before);
    init(r);before=r;
    BT_CHECK(!put(r,CONTROL,0x80000000,~u64(0)-1) && r==before);
    BT_CHECK(!put(r,CONTROL,0x80000000,100,0) && r==before);
    BT_CHECK(!put(r,CONTROL,0x80000000,100,81) && r==before);

    /* Wide timestamps and maximum duration/divider must neither wrap nor
     * overflow elapsed-cycle arithmetic. */
    init(r);r[0x3ff000d4]=4095;r[0x3ff71034]=~0u;
    const u64 start=u64(1)<<40;
    BT_CHECK(put(r,CONTROL,0x80000000,start,1));
    const u64 end=start+u64(0xffffffffu)*4096;
    BT_CHECK(esp32_bluetooth::next_event(r)==end);
    BT_CHECK(peek(r,0x3ff71038,end-1)==0xfffffffeu);
    esp32_bluetooth::advance(r,~u64(0));
    BT_CHECK(peek(r,0x3ff71038,~u64(0))==0xffffffffu);
    BT_CHECK(peek(r,STATUS)==4);

    /* TG reset and DPORT reset both cancel pending sleep work. BLE's TG
     * reset remains independent of the classic MAC's native clock. */
    init(r);BT_CHECK(put(r,CONTROL,0x80000007,1000));
    BT_CHECK(put(r,0x3ff71000,0x4000700c,1200));
    BT_CHECK(esp32_bluetooth::next_event(r)==~u64(0));
    BT_CHECK(peek(r,CONTROL)==7);
    BT_CHECK(put(r,0x3ff7101c,0x80000000,1825));
    BT_CHECK(peek(r,0x3ff7101c)==2);
    BT_CHECK(put(r,CONTROL,0x80000000,2000));
    esp32_phy::reset_bluetooth(r,2200);
    BT_CHECK(esp32_bluetooth::next_event(r)==~u64(0));
    BT_CHECK(peek(r,CONTROL)==0 && peek(r,STATUS)==0);
    BT_CHECK(put(r,0x3ff7101c,0x80000000,2825));
    BT_CHECK(peek(r,0x3ff7101c)==2);
    BT_CHECK(put(r,0x3ff71200,0x40000000,3000));
    BT_CHECK(put(r,0x3ff7101c,0x80000000,3450));
    BT_CHECK(peek(r,0x3ff7101c)==4);
    BT_CHECK(put(r,0x3ff7121c,0x80000000,3450));
    BT_CHECK(peek(r,0x3ff7121c)==0);

    /* Exact SDK5.3.6 advertising trace: ea_prog_timer arms slot3 after a
     * native-clock reset at377869us. Command acceptance alone previously
     * passed while this required scheduler interrupt never occurred. */
    init(r);BT_CHECK(put(r,0x3ff71000,0x40007007,377869));
    BT_CHECK(put(r,0x3ff710b8,3,378587));
    BT_CHECK(esp32_bluetooth::next_event(r)==379744);
    esp32_bluetooth::advance(r,379743);BT_CHECK(peek(r,STATUS)==0);
    esp32_bluetooth::advance(r,379744);
    BT_CHECK(peek(r,STATUS)==0x200 && !esp32_bluetooth::interrupt(r));
    BT_CHECK(put(r,MASK,0x200,379744) && esp32_bluetooth::interrupt(r));
    BT_CHECK(put(r,0x3ff71018,0x200,379745) && !esp32_bluetooth::interrupt(r));
    esp32_bluetooth::advance(r,379746);BT_CHECK(peek(r,STATUS)==0);
    const u64 wrap_period=u64(0x08000000)*625;
    BT_CHECK(esp32_bluetooth::next_event(r)==379744+wrap_period);
    esp32_bluetooth::advance(r,379744+wrap_period);
    BT_CHECK(peek(r,STATUS)==0x200);

    /* Independent counters and masks: kernel timer3 is30ms, scheduler
     * timer24 is15ms; an IRQ mask suppresses the line, not the status latch. */
    init(r);BT_CHECK(put(r,0x3ff710b4,3,12500));
    BT_CHECK(put(r,0x3ff710b8,24,12500));
    BT_CHECK(put(r,MASK,0x400,12500));
    BT_CHECK(esp32_bluetooth::next_event(r)==15000);
    esp32_bluetooth::advance(r,15000);
    BT_CHECK(peek(r,STATUS)==0x200 && !esp32_bluetooth::interrupt(r));
    BT_CHECK(esp32_bluetooth::next_event(r)==30000);
    esp32_bluetooth::advance(r,30000);
    BT_CHECK(peek(r,STATUS)==0x600 && esp32_bluetooth::interrupt(r));
    BT_CHECK(put(r,0x3ff71018,0x400,30000));
    BT_CHECK(peek(r,STATUS)==0x200 && !esp32_bluetooth::interrupt(r));
    before=r;
    BT_CHECK(!put(r,0x3ff710b4,0x00800000,30000) && r==before);
    BT_CHECK(!put(r,0x3ff710b8,0x08000000,30000) && r==before);
    BT_CHECK(put(r,0x3ff712b4,0x4dc,30000));
    BT_CHECK(put(r,0x3ff712b8,0xc0c,30000));
    BT_CHECK(peek(r,0x3ff71210)==0); /* These BLE offsets are RF timing. */

    /* Modular targets wrap in their actual counter width, and rewriting
     * the target replaces the previous event without leaving a stale IRQ. */
    init(r);const u64 near_wrap=u64(0x07fffffe)*625+100;
    BT_CHECK(put(r,0x3ff710b8,1,near_wrap));
    BT_CHECK(esp32_bluetooth::next_event(r)==wrap_period+625);
    BT_CHECK(put(r,0x3ff710b8,2,near_wrap));
    BT_CHECK(esp32_bluetooth::next_event(r)==wrap_period+1250);
    esp32_bluetooth::advance(r,wrap_period+625);BT_CHECK(peek(r,STATUS)==0);
    esp32_bluetooth::advance(r,wrap_period+1250);BT_CHECK(peek(r,STATUS)==0x200);
    init(r);BT_CHECK(put(r,0x3ff710b4,0,u64(0x007fffff)*10000+9999));
    BT_CHECK(esp32_bluetooth::next_event(r)==u64(0x00800000)*10000);

    /* Native-clock timers pause with modem sleep. Relative clock
     * correction accounts for elapsed sleep and preserves the comparator. */
    init(r);BT_CHECK(put(r,0x3ff710b8,8,0));
    BT_CHECK(put(r,CONTROL,0x80000007,1000));
    BT_CHECK(esp32_bluetooth::next_event(r)==3000);
    esp32_bluetooth::advance(r,3000);BT_CHECK(peek(r,STATUS)==4);
    BT_CHECK(put(r,CONTROL,7,3001));
    BT_CHECK(put(r,0x3ff71044,0x80000006,3001));
    BT_CHECK(put(r,0x3ff71040,500,3001));
    BT_CHECK(put(r,CONTROL,15,3001));
    esp32_bluetooth::advance(r,3002);
    BT_CHECK(esp32_bluetooth::next_event(r)==5002);
    esp32_bluetooth::advance(r,5001);BT_CHECK((peek(r,STATUS)&0x200)==0);
    esp32_bluetooth::advance(r,5002);BT_CHECK((peek(r,STATUS)&0x200)!=0);
    BT_CHECK(put(r,0x3ff71200,0x40000000,5003));
    BT_CHECK(esp32_bluetooth::next_event(r)!=~u64(0));
    BT_CHECK(put(r,0x3ff71000,0x40000000,5004));
    BT_CHECK(esp32_bluetooth::next_event(r)==~u64(0));
    BT_CHECK(put(r,0x3ff710b8,4,5005));
    esp32_phy::reset_bluetooth(r,5006);
    BT_CHECK(esp32_bluetooth::next_event(r)==~u64(0));

    /* A wake correction that crosses the programmed target must deliver
     * its pending timer instead of delaying it until the next counter wrap. */
    init(r);BT_CHECK(put(r,0x3ff710b8,2,0));
    BT_CHECK(put(r,CONTROL,0x80000007,1000));
    esp32_bluetooth::advance(r,3000);
    BT_CHECK(put(r,CONTROL,7,3001));
    BT_CHECK(put(r,0x3ff71044,0x80000006,3001));
    BT_CHECK(put(r,0x3ff71040,500,3001));
    BT_CHECK(put(r,CONTROL,15,3001));
    esp32_bluetooth::advance(r,3002);
    BT_CHECK(peek(r,STATUS)==0x205);
    BT_CHECK(esp32_bluetooth::next_event(r)==wrap_period+1252);
    init(r);before=r;
    BT_CHECK(!put(r,0x3ff710b8,0,~u64(0)-1) && r==before);
#undef BT_CHECK
    return checks;
}
#ifdef ESP32_BLUETOOTH_TEST_MAIN
int main() {int n=esp32_bluetooth_tests();if(n<0)return 1;std::printf("ESP32 Bluetooth: %d checks passed\n",n);return 0;}
#endif
