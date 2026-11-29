#include "esp8266/esp8266_hspi.h"
#include "esp/esp_machine.h"
#include "esp/esp_spi.h"
#include <stdio.h>

namespace {
int checks;
#define CHECK(x) do {++checks;if(!(x)){printf("[FAIL] ESP8266 HSPI line %d: %s\n",__LINE__,#x);return false;}}while(0)
const u32 USR=1u<<18;
struct TestBus:Esp8266Hspi::Bus {
    unsigned selects,exchanges,releases;
    u64 completed;
    Esp32Spi::Transfer transfer;
    Bytes reply;
    TestBus():selects(0),exchanges(0),releases(0),completed(0) {}
    void select(unsigned,unsigned,unsigned,u64){++selects;}
    void exchange(const Esp32Spi::Transfer &x,Bytes &rx,u64 ticks){++exchanges;transfer=x;rx=reply;completed=ticks;}
    void deselect(u64){++releases;}
};

bool duplex_and_reset()
{
    Esp8266Hspi spi;TestBus bus;u32 value;u64 delta;
    // The reset USER1 packed MOSI/MISO fields both encode one bit, matching
    // the shared engine's separate length registers before any USER1 write.
    CHECK(spi.read(0x20,0,value) && value==0x5c000007);
    CHECK(spi.write(0x1c,0,0x08000041) && spi.write(0x40,0,0));
    CHECK(spi.write(0,0,USR) && spi.read(0,0,value) && value==USR);
    CHECK(spi.read(0,1,value) && value==0);
    CHECK(spi.read(0x40,1,value) && value==0x80);
    spi.reset();
    CHECK(spi.attach(&bus));bus.reply=H("a5 5a");
    CHECK(spi.read(0x30,0,value) && value==0);
    CHECK(spi.read(0x14,0,value) && value==0);
    CHECK(spi.write(0x34,0,0x12345678) && spi.read(0x34,0,value) && value==0x12345678);
    CHECK(!spi.read(0x80,0,value) && !spi.read(0x3fc,0,value) && !spi.write(0xf8,0,1));
    CHECK(spi.write(0x1c,0,0x08000041)); // Arduino duplex: no USR_MISO phase
    CHECK(spi.write(0x20,0,(15u<<17)|(15u<<8)));
    CHECK(spi.write(0x18,0,0x1001) && spi.write(0x30,0,0x200));
    CHECK(spi.write(0x40,0,0x78563412) && spi.write(0,10,USR));
    CHECK(spi.read(0x1c,10,value) && value==0x08000041);
    CHECK(spi.read(0x20,10,value) && value==((15u<<17)|(15u<<8)));
    CHECK(spi.next_event(10,delta) && delta==32);
    CHECK(spi.read(0,41,value) && value==USR && !spi.interrupt());
    CHECK(spi.read(0,42,value) && value==0 && spi.interrupt());
    CHECK(spi.read(0x40,42,value) && value==0x78565aa5);
    CHECK(bus.transfer.tx==H("12 34") && bus.transfer.rx_bits==16 && bus.transfer.full_duplex);
    CHECK(bus.completed==42 && bus.selects==1 && bus.exchanges==1 && bus.releases==1);
    CHECK(spi.write(0x30,42,0x200) && !spi.interrupt());
    CHECK(spi.write(0,50,USR));
    CHECK(spi.write(0x30,51,0x80000200) && !spi.interrupt());
    CHECK(spi.read(0x30,51,value) && value==0x200); // reset is self-clearing
    CHECK(spi.read(0,100,value) && value==0 && bus.exchanges==1 && bus.releases==2);
    CHECK(spi.write(0,100,USR) && spi.read(0,132,value) && value==0);
    CHECK(bus.exchanges==2 && bus.releases==3 && spi.interrupt());
    CHECK(spi.read(0xf8,132,value) && value==0);
    return true;
}

bool phases_and_modes()
{
    Esp8266Hspi spi;TestBus bus;u32 value;
    CHECK(spi.attach(&bus));bus.reply=H("96 80");
    CHECK(spi.write(0x1c,0,0xfb000000)); // high-half FIFO, half duplex, all phases
    CHECK(spi.write(0x20,0,(39u<<26)|(12u<<17)|(8u<<8)|2));
    CHECK(spi.write(0x24,0,0xb000c0ab));
    CHECK(spi.write(4,0,0x12345678) && spi.write(0x28,0,0x9a000000));
    CHECK(spi.write(0x60,0,0xffffc3a5) && spi.write(0,0,USR));
    CHECK(spi.read(0,76,value) && value==USR);
    CHECK(spi.read(0,77,value) && value==0);
    CHECK(bus.transfer.command==H("ab c0") && bus.transfer.address==H("12 34 56 78 9a"));
    CHECK(bus.transfer.tx==H("a5 c0") && bus.transfer.tx_bits==13 && bus.transfer.rx_bits==9);
    CHECK(!bus.transfer.full_duplex && bus.transfer.dummy_cycles==3);
    CHECK(spi.read(0x60,77,value) && value==0xffffc396);
    CHECK(spi.write(0x20,80,(7u<<17)|(7u<<8)));
    for(unsigned mode=0;mode<4;++mode) {
        const u64 now=100+mode*20;
        CHECK(spi.write(0x1c,now,0x08000041|(((mode&1)^(mode>>1))<<7)));
        CHECK(spi.write(0x2c,now,6|((mode>>1)<<29)));
        CHECK(spi.write(8,now,(mode&1?1u<<26:0)|(mode&2?1u<<25:0)));
        CHECK(spi.write(0x40,now,0x12345696) && spi.write(0,now,USR));
        CHECK(spi.read(0x40,now+8,value) && value==(mode&2?0x12345669u:0x12345696u));
        CHECK(bus.transfer.mode==mode && bus.transfer.tx==(mode&1?H("69"):H("96")));
    }
    CHECK(!spi.write(0x2c,200,1u<<19) && !spi.write(0x30,200,1u<<30));
    CHECK(spi.write(0x2c,200,(1u<<30)|6) && spi.read(0x2c,200,value) && value==6);
    CHECK(!spi.write(0x1c,200,4) && !spi.write(0,200,1u<<30));
    CHECK(spi.write(0x1c,200,0x08001001) && !spi.write(0,200,USR));
    CHECK(spi.write(0x1c,200,0x0b000001));
    CHECK(spi.write(0x20,200,(256u<<17)|(256u<<8)) && !spi.write(0,200,USR));
    return true;
}

esp::FlashImage layout()
{
    esp::FlashImage result;result.chip=esp::CHIP_ESP8266;result.app_index=result.boot_index=0;
    esp::Image image;image.chip=result.chip;image.entry_point=0x40100000;
    esp::Segment segment;segment.address=image.entry_point;segment.data.assign(0x400,'\0');
    segment.data.replace(0,3,"\x00\x70\x00",3); // WAITI0
    image.segments.push_back(segment);result.images.push_back(image);return result;
}

bool machine_interrupts_and_flash()
{
    const esp::FlashImage image=layout();
    const Bytes original(0x100000,'\xa5');
    for(unsigned fast=0;fast<2;++fast) {
        EspMachine m(image.chip);u32 value;
        CHECK(m.load(original,image,false));
        CHECK(m.set_spi_bus(1,0) && !m.set_spi_bus(0,0) && !m.set_spi_bus(2,0));
        CHECK(m.write(0x3ff00014,4,fast));
        CHECK(m.write(0x60000200,4,1u<<30)); // NOR write-enable belongs to SPI0 only
        CHECK(m.write(0x6000011c,4,0x08000041));
        CHECK(m.write(0x60000120,4,(31u<<17)|(31u<<8)));
        CHECK(m.write(0x60000118,4,0x3043) && m.write(0x60000130,4,0x200));
        CHECK(m.write(0x60000140,4,0x04020206)); // includes NOR command bytes, still an external bus
        m.cpu().set_special(XT_SR_PS,0);m.cpu().set_special(XT_SR_INTENABLE,4);
        m.cpu().set_special(XT_SR_VECBASE,0x40100000);
        CHECK(m.write(0x60000100,4,USR));
        CHECK(m.step()==XTENSA_OK && m.cpu().pc()==0x40100030);
        CHECK(m.cpu().special(XT_SR_CCOUNT)==128u*(fast+1));
        CHECK(m.read(0x60000140,4,value,false) && value==~0u);
        CHECK(m.read(0x3ff00020,4,value,false) && (value&128));
        CHECK(m.cpu().special(XT_SR_INTERRUPT)&4);
        CHECK(m.write(0x60000130,4,0x200) && !(m.cpu().special(XT_SR_INTERRUPT)&4));
        CHECK(m.read(0x3ff00020,4,value,false) && !(value&128));
        CHECK(m.write(0x60000200,4,1u<<27));
        CHECK(m.read(0x60000210,4,value,false) && (value&2));
        CHECK(m.flash()==original);
        CHECK(m.write(0x3ff00028,4,128) && !m.write(0x60000100,4,USR));
    }
    std::map<u32,u32> registers;Bytes flash=original;u32 value;
    CHECK(esp_spi::write(image.chip,registers,flash,0x60000100,1u<<22)==esp_spi::UNHANDLED);
    CHECK(esp_spi::read(image.chip,registers,flash,0x60000140,value)==esp_spi::UNHANDLED);
    CHECK(flash==original && registers.empty());
    return true;
}
}

int esp8266_hspi_tests()
{
    checks=0;return duplex_and_reset() && phases_and_modes() && machine_interrupts_and_flash()?checks:-1;
}
