#include "esp32/esp32_i2c.h"
#include "esp/esp_machine.h"
#include <stdio.h>

namespace {
int checks;
#define CHECK(x) do {++checks;if(!(x)){printf("[FAIL] ESP32 I2C line %d: %s\n",__LINE__,#x);return false;}} while(0)
const u32 CMD=0x58,WRITE=(1<<11)|(1<<8),READ=2<<11,STOP=3<<11,END=4<<11,DONE=0x80000000u;
const u32 CONTROL=0x113,START_CONTROL=CONTROL|32;

struct MemoryBus:Esp32I2c::Bus {
    u8 memory[256];unsigned pointer,starts,restarts,stops,aborts,addresses,writes,reads,nacks;
    u32 stretch;bool lose,need_pointer;unsigned device;
    std::vector<u64> times;
    MemoryBus():pointer(0),starts(0),restarts(0),stops(0),aborts(0),addresses(0),writes(0),reads(0),nacks(0),
        stretch(0),lose(false),need_pointer(false),device(0x50) {
        for(unsigned i=0;i<256;++i)memory[i]=(u8)(i^0x69);
    }
    virtual void start(bool repeated,u64 ticks) {++starts;if(repeated)++restarts;times.push_back(ticks);}
    virtual bool address(unsigned a,bool read,bool ten_bit,u64 ticks) {
        ++addresses;times.push_back(ticks);need_pointer=!read;
        return a==device && ten_bit==(device>127);
    }
    virtual bool address_prefix(unsigned high,u64 ticks) {(void)ticks;return device>127 && high==(device>>8);}
    virtual bool write(u8 value,u64 ticks) {
        ++writes;times.push_back(ticks);
        if(need_pointer){pointer=value;need_pointer=false;}else {memory[pointer]=value;pointer=(pointer+1)&255;}
        return true;
    }
    virtual u8 read(bool ack,u64 ticks) {
        ++reads;if(!ack)++nacks;times.push_back(ticks);
        const u8 value=memory[pointer];pointer=(pointer+1)&255;return value;
    }
    virtual void stop(u64 ticks) {++stops;times.push_back(ticks);}
    virtual void abort() {++aborts;}
    virtual u32 stretch_ticks() const {return stretch;}
    virtual bool arbitration_lost() const {return lose;}
};

bool setup(Esp32I2c &d)
{
    d.control(true,false,0);
    CHECK(d.write(0x00,0,4) && d.write(0x38,0,4));
    CHECK(d.write(0x40,0,2) && d.write(0x44,0,2));
    CHECK(d.write(0x48,0,2) && d.write(0x4c,0,2));
    CHECK(d.write(0x0c,0,100) && d.write(0x04,0,CONTROL));
    return true;
}

bool registers()
{
    Esp32I2c d;u32 v;u64 delta;
    CHECK(d.read(0x04,0,v) && v==3);
    CHECK(d.read(0x18,0,v) && v==0x0155408b);
    CHECK(d.read(0xf8,0,v) && v==0x16042000);
    CHECK(d.read(0x20,0,v) && v==0);
    CHECK(!d.next_event(0,delta) && !d.interrupt());
    CHECK(!d.read(0x3c,0,v) && !d.read(0x98,0,v) && !d.read(0x01,0,v));
    CHECK(!d.write(0x08,0,1) && !d.write(0x14,0,1) && !d.write(0x20,0,1) && !d.write(0x2c,0,1));
    CHECK(d.write(0x00,0,~0u) && d.read(0x00,0,v) && v==0x3fff);
    CHECK(d.write(0x10,0,~0u) && d.read(0x10,0,v) && v==0x80007fffu);
    CHECK(d.write(0x0c,0,~0u) && d.read(0x0c,0,v) && v==0xfffff);
    CHECK(d.write(0x50,0,~0u) && d.read(0x50,0,v) && v==15);
    CHECK(d.write(CMD,0,~0u) && d.read(CMD,0,v) && v==(DONE|0x3fff));
    CHECK(d.write(0xf8,0,42) && d.read(0xf8,0,v) && v==42);
    CHECK(Esp32I2c::controller(0x3ff53000)==0 && Esp32I2c::controller(0x6001301c)==0);
    CHECK(Esp32I2c::controller(0x3ff67000)==1 && Esp32I2c::controller(0x6002701c)==1);
    CHECK(Esp32I2c::controller(0x3ff54000)==-1 && Esp32I2c::controller(0x60028000)==-1);
    d.reset();CHECK(setup(d));
    CHECK(d.write(CMD,0,STOP));
    CHECK(!d.write(0x04,0,32) && d.error());
    CHECK(d.write(0x18,0,1<<10));
    CHECK(!d.write(0x04,0,START_CONTROL) && d.error());
    CHECK(d.write(0x18,0,0) && d.write(CMD,0,5<<11));
    CHECK(!d.write(0x04,0,START_CONTROL) && d.error());
    return true;
}

bool write_and_repeated_read()
{
    MemoryBus bus;Esp32I2c d;u32 v;u64 delta;
    CHECK(d.attach(&bus) && setup(d));
    CHECK(d.write(0x1c,0,0xa0) && d.write(0x1c,0,0x12) && d.write(0x1c,0,0x5a));
    CHECK(d.write(CMD,0,0) && d.write(CMD+4,0,WRITE|3) && d.write(CMD+8,0,STOP));
    CHECK(d.write(0x28,0,128) && d.write(0x04,0,START_CONTROL));
    CHECK(!d.attach(0));
    CHECK(d.next_event(0,delta) && delta==4 && !d.interrupt());
    d.advance(75);CHECK(bus.addresses==0 && bus.starts==1);
    d.advance(76);CHECK(bus.addresses==1 && bus.times[1]==76);
    d.advance(219);CHECK(bus.writes==1 && bus.memory[0x12]!=(u8)0x5a);
    d.advance(223);CHECK(bus.memory[0x12]==0x5a && bus.stops==0 && !d.interrupt());
    CHECK(d.next_event(223,delta) && delta==1);
    d.advance(224);CHECK(bus.stops==1 && d.interrupt() && !d.next_event(224,delta));
    CHECK(d.read(0x08,224,v) && !(v&16) && ((v>>18)&63)==0);
    for(unsigned i=0;i<3;++i)CHECK(d.read(CMD+4*i,224,v) && (v&DONE));
    CHECK(d.write(0x24,224,128) && !d.interrupt());
    CHECK(d.write(0x1c,224,0xa0) && d.write(0x1c,224,0x12) && d.write(0x1c,224,0xa1));
    const u32 commands[]={0,WRITE|2,0,WRITE|1,READ|2,READ|(1<<10)|1,STOP};
    for(unsigned i=0;i<7;++i)CHECK(d.write(CMD+4*i,224,commands[i]));
    CHECK(d.write(0x04,224,START_CONTROL));
    d.advance(224+444);
    CHECK(bus.starts==3 && bus.restarts==1 && bus.stops==2 && bus.reads==3 && bus.nacks==1);
    CHECK(d.read(0x08,668,v) && ((v>>8)&63)==3);
    CHECK(d.read(0x1c,668,v) && v==0x5a);
    CHECK(d.read(0x1c,668,v) && v==(0x13^0x69));
    CHECK(d.read(0x1c,668,v) && v==(0x14^0x69));
    CHECK(d.read(0x08,668,v) && ((v>>8)&63)==0);
    CHECK(d.attach(0));
    return true;
}

bool nack_and_end()
{
    Esp32I2c d;u32 v;u64 delta;CHECK(setup(d));
    CHECK(d.write(0x1c,0,0xa0) && d.write(CMD,0,0) && d.write(CMD+4,0,WRITE|1) && d.write(CMD+8,0,STOP));
    CHECK(d.write(0x28,0,1024) && d.write(0x04,0,START_CONTROL));
    d.advance(1000);
    CHECK(d.interrupt() && !d.next_event(1000,delta));
    CHECK(d.read(0x20,1000,v) && (v&1024) && !(v&128));
    CHECK(d.read(0x08,1000,v) && (v&1) && (v&16));
    CHECK(d.read(CMD,1000,v) && (v&DONE));
    CHECK(d.read(CMD+4,1000,v) && !(v&DONE));
    CHECK(d.write(CMD,1000,STOP) && d.write(0x04,1000,START_CONTROL));
    d.advance(1004);CHECK(d.read(0x08,1004,v) && !(v&16));
    CHECK(d.write(0x24,1004,1024) && !d.interrupt());
    /* ACK_EXP=1 deliberately accepts the absent slave's NACK. Reads then
     * sample the released data line, rather than invented sensor bytes. */
    CHECK(d.write(0x1c,1004,0xa1));
    const u32 absent[]={0,WRITE|(1<<9)|1,READ|(1<<10)|1,STOP};
    for(unsigned i=0;i<4;++i)CHECK(d.write(CMD+4*i,1004,absent[i]));
    CHECK(d.write(0x04,1004,START_CONTROL));
    d.advance(1200);CHECK(d.read(0x1c,1200,v) && v==255);
    CHECK(d.read(0x20,1200,v) && !(v&1024) && (v&128));
    MemoryBus bus;CHECK(d.attach(&bus));
    CHECK(d.write(0x1c,1200,0xa0) && d.write(0x1c,1200,0x20));
    CHECK(d.write(CMD,1200,0) && d.write(CMD+4,1200,WRITE|2) && d.write(CMD+8,1200,END));
    CHECK(d.write(0x24,1200,0x1fff) && d.write(0x04,1200,START_CONTROL));
    d.advance(1400);CHECK(bus.stops==0 && d.read(0x08,1400,v) && (v&16));
    CHECK(d.read(0x20,1400,v) && (v&8) && !(v&128));
    CHECK(!d.attach(0));
    CHECK(d.write(0x1c,1400,0x7c));
    CHECK(d.write(CMD,1400,WRITE|1) && d.write(CMD+4,1400,STOP) && d.write(0x04,1400,START_CONTROL));
    d.advance(1476);CHECK(bus.memory[0x20]==0x7c && bus.stops==1 && bus.starts==1);
    CHECK(d.attach(0));
    return true;
}

bool ten_bit_and_bit_order()
{
    MemoryBus bus;bus.device=0x2a5;Esp32I2c d;u32 v;
    CHECK(d.attach(&bus) && setup(d));
    const u8 tx[]={0xf4,0xa5,0x10,0xf5};
    for(unsigned i=0;i<4;++i)CHECK(d.write(0x1c,0,tx[i]));
    const u32 commands[]={0,WRITE|3,0,WRITE|1,READ|(1<<10)|1,STOP};
    for(unsigned i=0;i<6;++i)CHECK(d.write(CMD+4*i,0,commands[i]));
    CHECK(d.write(0x04,0,START_CONTROL));d.advance(400);
    CHECK(bus.addresses==2 && bus.reads==1 && bus.restarts==1 && bus.stops==1);
    CHECK(d.read(0x1c,400,v) && v==(0x10^0x69));
    CHECK(d.read(0x20,400,v) && !(v&1024));
    d.reset();bus.device=0x50;CHECK(setup(d));
    /* 0x85 sent LSB-first is the 0xa1 address byte on the wire. */
    CHECK(d.write(0x1c,0,0x85));
    CHECK(d.write(CMD,0,0) && d.write(CMD+4,0,WRITE|1) && d.write(CMD+8,0,READ|(1<<10)|1) && d.write(CMD+12,0,STOP));
    bus.pointer=1;bus.memory[1]=0x96;
    CHECK(d.write(0x04,0,START_CONTROL|(3<<6)));d.advance(160);
    CHECK(d.read(0x1c,160,v) && v==0x69);
    CHECK(d.attach(0));return true;
}

bool fifo_limits_and_streaming()
{
    Esp32I2c d;u32 v;u64 delta;CHECK(setup(d));
    for(unsigned i=0;i<33;++i)CHECK(d.write(0x1c,0,i));
    CHECK(d.read(0x08,0,v) && ((v>>18)&63)==32);
    CHECK(d.write(0x18,0,1<<13) && d.write(0x1c,0,7));
    CHECK(d.read(0x08,0,v) && ((v>>18)&63)==0);
    CHECK(d.write(0x18,0,(4<<5)|3));
    MemoryBus bus;CHECK(d.attach(&bus));
    CHECK(d.write(CMD,0,0) && d.write(CMD+4,0,WRITE|3) && d.write(CMD+8,0,STOP));
    CHECK(d.write(0x04,0,START_CONTROL));d.advance(4);
    CHECK(d.next_event(4,delta) && delta==100);
    CHECK(d.write(0x1c,50,0xa0));d.advance(122);
    CHECK(bus.addresses==1 && d.next_event(122,delta) && delta==100);
    CHECK(d.write(0x1c,140,0x20) && d.write(0x1c,140,0x51));
    d.advance(288);CHECK(bus.memory[0x20]==0x51 && bus.stops==1);
    CHECK(d.write(0x1c,300,0xa1));
    CHECK(d.write(CMD,300,0) && d.write(CMD+4,300,WRITE|1) && d.write(CMD+8,300,READ|33) && d.write(CMD+12,300,STOP));
    CHECK(d.write(0x04,300,START_CONTROL));d.advance(3000);
    CHECK(d.read(0x08,3000,v) && ((v>>8)&63)==32);
    CHECK(d.read(0x20,3000,v) && (v&5)==5);
    CHECK(d.write(0x24,3000,1) && d.read(0x20,3000,v) && (v&1));
    for(unsigned i=0;i<32;++i)CHECK(d.read(0x1c,3000,v) && v==(((0x21+i)&255)^0x69));
    CHECK(d.write(0x24,3000,5) && d.read(0x20,3000,v) && !(v&5));
    CHECK(d.attach(0));
    return true;
}

bool timing_errors_and_reset()
{
    MemoryBus bus;Esp32I2c d;u32 v;u64 delta;CHECK(d.attach(&bus) && setup(d));
    CHECK(d.write(0x1c,0,0xa0) && d.write(CMD,0,0) && d.write(CMD+4,0,WRITE|1) && d.write(CMD+8,0,STOP));
    CHECK(d.write(0x04,0,START_CONTROL));d.control(false,false,10);
    d.advance(100);CHECK(bus.addresses==0 && !d.next_event(100,delta));
    d.control(true,false,100);CHECK(d.next_event(100,delta) && delta==66);
    d.advance(165);CHECK(bus.addresses==0);
    d.advance(170);CHECK(bus.addresses==1 && bus.stops==1);
    d.reset();CHECK(setup(d));
    CHECK(d.write(CMD,0,0) && d.write(CMD+4,0,WRITE|1) && d.write(CMD+8,0,STOP));
    CHECK(d.write(0x28,0,256) && d.write(0x04,0,START_CONTROL));
    d.advance(103);CHECK(!d.interrupt());d.advance(104);
    CHECK(d.interrupt() && d.read(0x08,104,v) && (v&4) && bus.stops==1);
    d.control(true,true,104);CHECK(bus.aborts==1);
    CHECK(d.read(0x20,104,v) && v==0 && !d.interrupt());
    CHECK(d.write(0x1c,105,0xa0) && d.read(0x08,105,v) && v==0);
    d.control(true,false,200);CHECK(setup(d));
    bus.stretch=200;
    CHECK(d.write(0x1c,200,0xa0) && d.write(CMD,200,0) && d.write(CMD+4,200,WRITE|1) && d.write(CMD+8,200,STOP));
    CHECK(d.write(0x04,200,START_CONTROL));d.advance(304);
    CHECK(d.read(0x20,304,v) && (v&256) && bus.addresses==1);
    d.reset();CHECK(setup(d));bus.stretch=20;
    CHECK(d.write(0x1c,0,0xa0) && d.write(CMD,0,0) && d.write(CMD+4,0,WRITE|1) && d.write(CMD+8,0,STOP));
    CHECK(d.write(0x04,0,START_CONTROL));d.advance(95);CHECK(bus.addresses==1);
    d.advance(100);CHECK(bus.addresses==2 && bus.stops==2);
    d.reset();CHECK(setup(d));bus.lose=true;
    CHECK(d.write(CMD,0,0) && d.write(CMD+4,0,STOP) && d.write(0x28,0,32));
    CHECK(d.write(0x04,0,START_CONTROL));d.advance(4);
    CHECK(d.interrupt() && d.read(0x08,4,v) && (v&8) && !(v&16));
    CHECK(d.attach(0));return true;
}

bool machine_interrupts_and_aliases()
{
    esp::FlashImage layout;layout.chip=esp::CHIP_ESP32;layout.app_index=layout.boot_index=0;
    esp::Image image;image.chip=layout.chip;image.entry_point=0x40080000;
    esp::Segment segment;segment.address=image.entry_point;segment.data.assign(0x400,'\0');
    segment.data.replace(0,3,"\x00\x70\x00",3);
    image.segments.push_back(segment);layout.images.push_back(image);
    EspMachine m(layout.chip);u32 v;
    CHECK(!m.set_i2c_bus(2,0));
    for(unsigned controller=0;controller<2;++controller) {
        CHECK(m.load(Bytes(0x100000,'\xff'),layout,false));
        const u32 base=0x3ff53000+controller*0x14000,alias=0x60013000+controller*0x14000;
        CHECK(m.write(0x3ff000c0,4,1u<<(controller?18:7)));
        CHECK(m.write(base,4,4) && m.write(alias+0x38,4,4));
        CHECK(m.write(base+0x40,4,2) && m.write(base+0x44,4,2) && m.write(base+0x0c,4,100));
        CHECK(m.write(alias+0x1c,4,0xa0));
        CHECK(m.read(base+0x08,4,v,false) && ((v>>18)&63)==1);
        CHECK(m.write(base+CMD,4,0) && m.write(base+CMD+4,4,WRITE|1) && m.write(base+CMD+8,4,STOP));
        CHECK(m.write(base+0x28,4,1024));
        CHECK(m.write(0x3ff00104+(49+controller)*4,4,0));
        m.cpu().set_special(XT_SR_VECBASE,image.entry_point);
        m.cpu().set_special(XT_SR_PS,0x40000);m.cpu().set_special(XT_SR_INTENABLE,1);
        CHECK(m.write(alias+0x04,4,START_CONTROL));
        CHECK(m.step()==XTENSA_OK && m.cpu().pc()==image.entry_point+0x300);
        CHECK(m.cpu().special(XT_SR_CCOUNT)==76 && m.instructions()==1);
        CHECK(m.read(alias+0x2c,4,v,false) && v==1024);
        CHECK(m.write(base+0x24,4,1024) && !(m.cpu().special(XT_SR_INTERRUPT)&1));
        CHECK(m.write(0x3ff000c4,4,1u<<(controller?18:7)));
        CHECK(m.read(base+0x08,4,v,false) && v==0);
    }
    EspMachine other(esp::CHIP_ESP8266);CHECK(!other.set_i2c_bus(0,0));
    return true;
}
}

int esp32_i2c_tests()
{
    checks=0;
    return registers() && write_and_repeated_read() && nack_and_end() && ten_bit_and_bit_order() &&
        fifo_limits_and_streaming() && timing_errors_and_reset() && machine_interrupts_and_aliases()?checks:-1;
}
