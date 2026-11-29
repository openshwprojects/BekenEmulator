#include "esp32/esp32_spi.h"
#include "esp/esp_machine.h"
#include <stdio.h>

namespace {
int checks;
#define CHECK(x) do {++checks;if(!(x)){printf("[FAIL] ESP32 SPI line %d: %s\n",__LINE__,#x);return false;}}while(0)
const u32 USR=1u<<18,DONE=16;
struct TestBus:Esp32Spi::Bus {
    unsigned selects,exchanges,releases,cs,polarity,mode;
    u64 selected_at,completed_at,released_at;
    Esp32Spi::Transfer transfer;
    Bytes reply;
    TestBus():selects(0),exchanges(0),releases(0),cs(0),polarity(0),mode(0),selected_at(0),completed_at(0),released_at(0) {}
    void select(unsigned c,unsigned p,unsigned m,u64 t){++selects;cs=c;polarity=p;mode=m;selected_at=t;}
    void exchange(const Esp32Spi::Transfer &x,Bytes &rx,u64 t){++exchanges;transfer=x;rx=reply;completed_at=t;}
    void deselect(u64 t){++releases;released_at=t;}
};
bool full_duplex()
{
    Esp32Spi spi;TestBus bus;u32 value;u64 delta;
    CHECK(Esp32Spi::controller(0x3ff64000)==0 && Esp32Spi::controller(0x3ff653fc)==1);
    CHECK(Esp32Spi::controller(0x60024000)==0 && Esp32Spi::controller(0x600253fc)==1);
    CHECK(Esp32Spi::controller(0x3ff66000)==-1);
    CHECK(spi.read(0x3fc,0,value) && value==0x01604270);
    CHECK(!spi.write(0x3fc,0,1) && !spi.read(0x74,0,value) && !spi.write(0x84+1,0,0));
    CHECK(spi.attach(&bus));bus.reply=H("a5 5a");
    CHECK(spi.write(0x1c,0,0x18000001));
    CHECK(spi.write(0x18,0,0x00001001)); // APB/2
    CHECK(spi.write(0x28,0,15) && spi.write(0x2c,0,15));
    CHECK(spi.write(0x38,0,0x200));
    CHECK(spi.write(0x80,0,0x78563412));
    CHECK(spi.write(0,10,USR));
    CHECK(!spi.attach(0) && bus.selects==1 && bus.exchanges==0 && bus.selected_at==10);
    CHECK(spi.next_event(10,delta) && delta==32);
    CHECK(spi.read(0,41,value) && value==USR && !spi.interrupt());
    CHECK(spi.read(0x80,41,value) && value==0x78563412);
    CHECK(spi.read(0,42,value) && value==0 && spi.interrupt());
    CHECK(bus.exchanges==1 && bus.releases==1 && bus.completed_at==42 && bus.released_at==42);
    CHECK(bus.transfer.tx==H("12 34") && bus.transfer.tx_bits==16 && bus.transfer.rx_bits==16 && bus.transfer.full_duplex);
    CHECK(spi.read(0x80,42,value) && value==0x78565aa5);
    CHECK(spi.read(0x38,42,value) && (value&(DONE|(15u<<23)))==(DONE|(1u<<23)));
    CHECK(spi.write(0x38,42,0x200) && !spi.interrupt()); // RW raw latch, not W1C
    CHECK(spi.write(0x38,42,0x210) && spi.interrupt());
    CHECK(spi.write(0x38,42,0) && !spi.interrupt());
    CHECK(spi.attach(0));
    CHECK(spi.write(0,50,USR) && spi.read(0x80,82,value) && value==0x7856ffff);
    return true;
}

bool phases_and_order()
{
    Esp32Spi spi;TestBus bus;u32 value;
    CHECK(spi.attach(&bus));bus.reply=H("81 80");
    CHECK(spi.write(0x1c,0,0xf8000030)); // half duplex: command/address/dummy/TX/RX, CS setup/hold
    CHECK(spi.write(0x14,0,0x31)); // 2 setup cycles, 3 hold cycles
    CHECK(spi.write(0x18,0,0x00003043)); // APB/4
    CHECK(spi.write(0x20,0,(39u<<26)|2));
    CHECK(spi.write(0x24,0,0xb000c0ab)); // 12 command bits: ABC
    CHECK(spi.write(4,0,0x12345678) && spi.write(0x30,0,0x9a000000));
    CHECK(spi.write(0x28,0,12) && spi.write(0x2c,0,8));
    CHECK(spi.write(0x80,0,0xffffc3a5));
    CHECK(spi.write(0,0,USR));
    CHECK(spi.read(0,327,value) && value==USR);
    CHECK(spi.read(0,328,value) && value==0);
    CHECK(bus.transfer.command_bits==12 && bus.transfer.command==H("ab c0"));
    CHECK(bus.transfer.address_bits==40 && bus.transfer.address==H("12 34 56 78 9a"));
    CHECK(bus.transfer.tx_bits==13 && bus.transfer.tx==H("a5 c0") && bus.transfer.rx_bits==9);
    CHECK(bus.transfer.dummy_cycles==3 && !bus.transfer.full_duplex);
    CHECK(spi.read(0x80,328,value) && value==0xffffc381); // only the nine sampled bits change
    // Separate high-half FIFO windows, LSB-first command/address/data and all modes.
    CHECK(spi.write(8,330,0x06000000));
    CHECK(spi.write(0x1c,330,0xdb000001));
    CHECK(spi.write(0x20,330,7u<<26));
    CHECK(spi.write(0x24,330,0x70000096) && spi.write(4,330,0x96000000));
    CHECK(spi.write(0x28,330,7) && spi.write(0x2c,330,7));
    CHECK(spi.write(0xa0,330,0x12345696));
    bus.reply=H("96");
    for(unsigned mode=0;mode<4;++mode) {
        const u64 now=400+mode*200;
        CHECK(spi.write(0x34,now,6|((mode>>1)<<29)));
        CHECK(spi.write(0x1c,now,0xdb000001|(((mode&1)^(mode>>1))<<7)));
        CHECK(spi.write(0xa0,now,0x12345696));
        CHECK(spi.write(0,now,USR));
        CHECK(spi.read(0xa0,now+100,value) && value==0x12345669);
        CHECK(bus.transfer.tx==H("69") && bus.transfer.command==H("69") && bus.transfer.address==H("69"));
        CHECK(bus.transfer.mode==mode && bus.mode==mode);
    }
    return true;
}

bool independent_bit_orders()
{
    Esp32Spi spi;TestBus bus;u32 value;
    CHECK(spi.attach(&bus));bus.reply=H("d2 a8");
    CHECK(spi.write(0x1c,0,0xd8000001)); // command/address plus simultaneous TX/RX
    CHECK(spi.write(0x20,0,39u<<26) && spi.write(0x24,0,0xb000a695));
    CHECK(spi.write(4,0,0x12345678) && spi.write(0x30,0,0x9a000000));
    CHECK(spi.write(0x28,0,12) && spi.write(0x2c,0,12));
    for(unsigned order=0;order<4;++order) {
        const bool tx_lsb=(order&1)!=0,rx_lsb=(order&2)!=0;
        const u64 now=order*100;
        CHECK(spi.write(8,now,(tx_lsb?1u<<26:0)|(rx_lsb?1u<<25:0)));
        CHECK(spi.write(0x80,now,0xffff9e12));
        CHECK(spi.write(0,now,USR) && spi.read(0,now+64,value) && value==USR);
        CHECK(spi.read(0,now+65,value) && value==0);
        CHECK(bus.transfer.command_bits==12 && bus.transfer.command==(tx_lsb?H("a9 60"):H("95 a0")));
        CHECK(bus.transfer.address_bits==40 && bus.transfer.address==(tx_lsb?H("48 2c 6a 1e 59"):H("12 34 56 78 9a")));
        CHECK(bus.transfer.tx_bits==13 && bus.transfer.tx==(tx_lsb?H("48 78"):H("12 98")));
        CHECK(spi.read(0x80,now+65,value) && value==(rx_lsb?0xffff954bu:0xffffaed2u));
    }
    return true;
}

bool retained_cs_configuration()
{
    Esp32Spi spi;TestBus bus;u32 value;
    CHECK(spi.attach(&bus));
    CHECK(spi.write(0x1c,0,0x18000001) && spi.write(0x28,0,7) && spi.write(0x2c,0,7));
    CHECK(spi.write(0x34,0,0x40000006)); // CS0 stays asserted
    CHECK(spi.write(0,0,USR) && spi.read(0,8,value) && value==0);
    CHECK(bus.selects==1 && bus.releases==0 && !bus.transfer.continued && bus.transfer.mode==0);
    CHECK(spi.write(0x1c,9,0x18000081)); // clock phase changes, CS remains asserted
    CHECK(spi.write(0,10,USR) && spi.read(0,18,value) && value==0);
    CHECK(bus.selects==1 && bus.releases==0 && bus.transfer.continued && bus.transfer.mode==1);
    CHECK(spi.write(0x34,19,0x40000186)); // only disabled CS1/CS2 change polarity
    CHECK(spi.write(0,20,USR) && spi.read(0,28,value) && value==0);
    CHECK(bus.selects==1 && bus.releases==0 && bus.transfer.continued && bus.transfer.active_high==6);
    CHECK(spi.write(0x34,29,0x186) && bus.releases==1 && bus.released_at==29);
    return true;
}

bool clock_reset_and_validation()
{
    Esp32Spi spi;TestBus bus;u32 value;u64 delta;
    CHECK(spi.attach(&bus));
    CHECK(spi.write(0x1c,0,0x18000001) && spi.write(0x28,0,31) && spi.write(0x2c,0,31));
    CHECK(spi.write(0x34,0,0x40000085)); // CS1 active high, keep selected
    CHECK(spi.write(0x38,0,0x200) && spi.write(0,0,USR));
    spi.control(false,false,10);
    CHECK(!spi.next_event(100,delta) && spi.read(0,100,value) && value==USR && bus.exchanges==0);
    spi.control(true,false,100);
    CHECK(spi.next_event(100,delta) && delta==22);
    CHECK(spi.read(0,122,value) && value==0 && bus.exchanges==1 && bus.releases==0);
    CHECK(bus.cs==2 && bus.polarity==2 && !spi.attach(0));
    CHECK(spi.write(0,130,USR) && spi.read(0,162,value) && value==0);
    CHECK(bus.selects==1 && bus.transfer.continued && bus.releases==0);
    CHECK(spi.write(0x34,162,0x85) && bus.releases==1);
    CHECK(spi.write(0,170,USR));
    spi.control(true,true,180);
    CHECK(bus.releases==2 && bus.exchanges==2 && !spi.interrupt());
    CHECK(!spi.write(0,190,USR) && spi.read(0,190,value) && value==0);
    spi.control(true,false,200);
    CHECK(spi.write(0x1c,200,0x18000001) && spi.write(0,200,USR));
    CHECK(!spi.write(0,200,USR));
    CHECK(spi.write(0x38,200,0x80000200));
    CHECK(spi.read(0,300,value) && value==0 && !spi.interrupt());
    CHECK(!spi.write(0,300,USR)); // held software reset
    CHECK(spi.write(0x38,300,0x200));
    CHECK(spi.write(0,300,USR) && spi.read(0,301,value) && value==0);
    CHECK(!spi.write(0x38,301,1u<<30));
    CHECK(spi.write(0x104,301,1u<<29) && spi.write(0x108,301,1u<<30));
    CHECK(!spi.write(0,301,USR)); // DMA requires a mapped, enabled channel
    CHECK(spi.write(0x104,301,1u<<28) && spi.write(0x108,301,1u<<28));
    CHECK(!spi.write(0x100,301,1u<<16));
    CHECK(!spi.write(0,301,1u<<31));
    CHECK(spi.write(0x1c,310,0x1b000001) && spi.write(0x28,310,256));
    CHECK(!spi.write(0,310,USR)); // high-half capacity is 256 bits
    CHECK(spi.write(0x28,310,7));
    const u32 rejected[]={0x18001001,0x18010001,0x18000401,0x18000801};
    for(unsigned i=0;i<sizeof(rejected)/sizeof(*rejected);++i) {
        CHECK(spi.write(0x1c,310,rejected[i]));
        CHECK(!spi.write(0,310,USR) && spi.error());
    }
    return true;
}

bool machine_interrupts()
{
    esp::FlashImage layout;layout.chip=esp::CHIP_ESP32;layout.app_index=layout.boot_index=0;
    esp::Image image;image.chip=layout.chip;image.entry_point=0x40080000;
    esp::Segment segment;segment.address=image.entry_point;segment.data.assign(0x400,'\0');
    segment.data.replace(0,3,"\x00\x70\x00",3); // WAITI0
    image.segments.push_back(segment);layout.images.push_back(image);
    EspMachine machine(layout.chip);u32 value;
    CHECK(!machine.set_spi_bus(0,0) && !machine.set_spi_bus(4,0));
    for(unsigned controller=0;controller<2;++controller) {
        CHECK(machine.load(Bytes(0x100000,'\xff'),layout,false));
        const u32 base=0x3ff64000+controller*0x1000,alias=0x60024000+controller*0x1000;
        CHECK(machine.set_spi_bus(controller+2,0));
        CHECK(machine.write(0x3ff000c0,4,1u<<(controller?16:6)));
        CHECK(machine.write(base+0x1c,4,0x18000001) && machine.write(alias+0x18,4,0x3043));
        CHECK(machine.write(base+0x28,4,31) && machine.write(alias+0x2c,4,31));
        CHECK(machine.write(alias+0x38,4,0x200));
        CHECK(machine.write(0x3ff00104+(30+controller)*4,4,0));
        machine.cpu().set_special(XT_SR_VECBASE,image.entry_point);
        machine.cpu().set_special(XT_SR_PS,0x40000);machine.cpu().set_special(XT_SR_INTENABLE,1);
        CHECK(machine.write(base,4,USR));
        CHECK(machine.step()==XTENSA_OK && machine.cpu().pc()==image.entry_point+0x300);
        CHECK(machine.cpu().special(XT_SR_CCOUNT)==128 && machine.instructions()==1);
        CHECK(machine.read(alias+0x80,4,value,false) && value==~0u);
        CHECK(machine.write(base+0x38,4,0x200) && !(machine.cpu().special(XT_SR_INTERRUPT)&1));
        CHECK(machine.write(0x3ff000c4,4,1u<<(controller?16:6)));
        CHECK(machine.read(base+0x38,4,value,false) && value==0x20);
        CHECK(machine.read(alias+0x3fc,4,value,false) && value==0x01604270);
    }
    EspMachine other(esp::CHIP_ESP8266);CHECK(!other.set_spi_bus(2,0));
    return true;
}
}

int esp32_spi_tests()
{
    checks=0;return full_duplex() && phases_and_order() && independent_bit_orders() && retained_cs_configuration() && clock_reset_and_validation() && machine_interrupts()?checks:-1;
}
