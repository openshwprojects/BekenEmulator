#include "esp32/esp32_spi.h"
#include "esp/esp_machine.h"
#include <stdio.h>
#include <string.h>

namespace {
int checks;
#define CHECK(x) do {++checks;if(!(x)){printf("[FAIL] ESP32 SPI DMA line %d: %s\n",__LINE__,#x);return false;}}while(0)
const u32 RAM=0x3ffb0000,USR=1u<<18;
struct Memory:Esp32SpiDma::Memory {
    Bytes bytes;
    Memory():bytes(65536,'\0') {}
    bool spi_dma_access(u32 address,void *data,unsigned length,bool write) {
        if(address<RAM || address>=RAM+bytes.size() || length>RAM+bytes.size()-address)return false;
        if(data && length) {
            if(write)memcpy(&bytes[address-RAM],data,length);
            else memcpy(data,&bytes[address-RAM],length);
        }
        return true;
    }
    void put(unsigned offset,u32 value) {for(unsigned i=0;i<4;++i)bytes[offset+i]=(char)(value>>(8*i));}
    u32 get(unsigned offset) const {u32 result=0;for(unsigned i=0;i<4;++i)result|=(u32)(u8)bytes[offset+i]<<(8*i);return result;}
    void desc(unsigned offset,unsigned size,unsigned length,unsigned buffer,u32 next,bool eof=true) {
        put(offset,0x80000000u|(eof?0x40000000u:0)|(length<<12)|size);
        put(offset+4,RAM+buffer);put(offset+8,next);
    }
};
struct Bus:Esp32Spi::Bus {
    unsigned selects,exchanges,releases;u64 completed;
    Esp32Spi::Transfer transfer;Bytes reply;
    Bus():selects(0),exchanges(0),releases(0),completed(0) {}
    void select(unsigned,unsigned,unsigned,u64) {++selects;}
    void exchange(const Esp32Spi::Transfer &t,Bytes &rx,u64 tick) {transfer=t;rx=reply;completed=tick;++exchanges;}
    void deselect(u64) {++releases;}
};
bool setup(Esp32Spi &spi,Memory &memory,Bus &bus,unsigned bits,bool lsb=false)
{
    spi.bind_dma(&memory);spi.dma_control(true,false,1,0);
    return spi.attach(&bus) && spi.write(0x1c,0,0x18000001) &&
        spi.write(8,0,lsb?0x06000000:0) && spi.write(0x28,0,bits-1) &&
        spi.write(0x2c,0,bits-1) && spi.write(0x38,0,0) && spi.write(0x110,0,0x1ff);
}
bool arm(Esp32Spi &spi,unsigned tx=0x100,unsigned rx=0x140)
{
    // Exact IDF ordering: RX reset/start, then TX reset/shared FIFO reset/start.
    return spi.write(0x100,0,0x204) && spi.write(0x100,0,0x200) &&
        spi.write(0x108,0,0x20000000|((RAM+rx)&0xfffff)) &&
        spi.write(0x100,0,0x208) && spi.write(0x100,0,0x200) &&
        spi.write(0x100,0,0x230) && spi.write(0x100,0,0x200) &&
        spi.write(0x104,0,0x20000000|((RAM+tx)&0xfffff));
}
bool chained_completion()
{
    Esp32Spi spi;Memory memory;Bus bus;u32 value;u64 delta;
    const unsigned bytes=4100,bits=bytes*8;
    memory.desc(0x100,4092,4092,0x1000,RAM+0x10c,false);
    memory.desc(0x10c,8,8,0x2000,0);
    memory.desc(0x140,4092,4095,0x3000,RAM+0x14c,false); // RX length is hardware output
    memory.desc(0x14c,8,0,0x4000,0);
    Bytes expected(bytes,'\0');bus.reply.resize(bytes);
    for(unsigned i=0;i<bytes;++i) {
        expected[i]=(char)(i*19+7);bus.reply[i]=(char)(i*13+5);
        memory.bytes[(i<4092?0x1000:0x2000-4092)+i]=expected[i];
    }
    memory.bytes.replace(0x3000,4092,4092,'\x55');memory.bytes.replace(0x4000,8,8,'\x55');
    CHECK(setup(spi,memory,bus,bits) && spi.write(0x18,0,0x1001));
    CHECK(arm(spi));
    CHECK(spi.read(0x104,0,value) && value==((RAM+0x100)&0xfffff));
    CHECK(spi.read(0x108,0,value) && value==((RAM+0x140)&0xfffff));
    CHECK(spi.write(0x80,0,0x12345678) && spi.write(0,10,USR));
    CHECK(spi.read(0x10c,10,value) && value==3);
    CHECK(spi.next_event(10,delta) && delta==bits*2);
    CHECK(spi.read(0,10+bits*2-1,value) && value==USR && !spi.dma_interrupt());
    CHECK((memory.get(0x100)&0x80000000u) && memory.bytes[0x3000]=='\x55');
    CHECK(spi.read(0,10+bits*2,value) && value==0 && spi.dma_interrupt() && !spi.interrupt());
    CHECK(bus.transfer.tx==expected && bus.transfer.tx_bits==bits && bus.transfer.rx_bits==bits);
    CHECK(bus.completed==10+bits*2 && bus.selects==1 && bus.exchanges==1 && bus.releases==1);
    CHECK(memory.bytes.substr(0x3000,4092)+memory.bytes.substr(0x4000,8)==bus.reply);
    CHECK(memory.get(0x100)==((4092u<<12)|4092) && memory.get(0x10c)==(0x40000000u|(8u<<12)|8));
    CHECK(memory.get(0x140)==((4092u<<12)|4092) && memory.get(0x14c)==(0x40000000u|(8u<<12)|8));
    CHECK(spi.read(0x114,10+bits*2,value) && value==0x1e8);
    CHECK(spi.read(0x118,10+bits*2,value) && value==0x1e8);
    CHECK(spi.read(0x124,10+bits*2,value) && value==RAM+0x14c);
    CHECK(spi.read(0x138,10+bits*2,value) && value==RAM+0x10c);
    CHECK(spi.read(0x10c,10+bits*2,value) && value==0);
    CHECK(spi.read(0x80,10+bits*2,value) && value==0x12345678);
    CHECK(spi.write(0x11c,10+bits*2,0x1ff) && !spi.dma_interrupt());
    CHECK(!spi.write(0x114,10+bits*2,~0u) && !spi.write(0x124,10+bits*2,~0u));
    return true;
}
bool odd_bytes_and_clock_reset()
{
    for(unsigned lsb=0;lsb<2;++lsb) {
        Esp32Spi spi;Memory memory;Bus bus;u32 value;u64 delta;
        memory.desc(0x100,3,3,0x1000,0);memory.desc(0x140,4,4095,0x2000,0);
        memory.bytes.replace(0x1000,3,H("96 f0 0f"));memory.bytes.replace(0x2000,4,H("22 22 33 44"));
        bus.reply=H("96 80 3c");
        CHECK(setup(spi,memory,bus,24,lsb!=0) && arm(spi) && spi.write(0,10,USR));
        spi.dma_control(false,false,1,12);
        CHECK(spi.read(0,100,value) && value==USR && !spi.next_event(100,delta));
        spi.dma_control(true,false,1,100);
        CHECK(spi.next_event(100,delta) && delta==22);
        CHECK(spi.read(0,122,value) && value==0);
        CHECK(bus.transfer.tx==(lsb?H("69 0f f0"):H("96 f0 0f")));
        CHECK(memory.bytes.substr(0x2000,4)==(lsb?H("69 01 3c 44"):H("96 80 3c 44")));
        CHECK((memory.get(0x140)&0x00fff000)==0x3000);
        memory.desc(0x100,3,3,0x1000,0);memory.desc(0x140,4,0,0x2000,0);
        CHECK(arm(spi) && spi.write(0,130,USR));
        spi.dma_control(true,true,1,131);
        CHECK(spi.read(0,200,value) && value==0 && !spi.dma_interrupt());
        CHECK(bus.exchanges==1 && bus.releases==2 && (memory.get(0x100)&0x80000000u));
        spi.dma_control(true,false,1,200);
        CHECK(spi.write(0x1c,200,0x18000001) && arm(spi) && spi.write(0,210,USR));
        CHECK(spi.read(0,234,value) && value==0 && bus.exchanges==2);
    }
    return true;
}
bool invalid_descriptors()
{
    for(unsigned kind=0;kind<9;++kind) {
        Esp32Spi spi;Memory memory;Bus bus;u32 value;
        memory.desc(0x100,4,4,0x1000,0);memory.desc(0x140,4,0,0x2000,0);
        CHECK(setup(spi,memory,bus,32) && arm(spi));
        if(kind==0)memory.put(0x100,0x40004004); // CPU owns TX
        if(kind==1)memory.put(0x100,0xc0005004); // length > size
        if(kind==2)memory.put(0x104,0x3ff40000); // MMIO
        if(kind==3)memory.put(0x104,0x3f800000); // PSRAM
        if(kind==4)memory.put(0x104,0xfffffffc); // wrap
        if(kind==5)memory.put(0x104,RAM+0x1001); // unaligned buffer
        if(kind==6)memory.put(0x140,0x40000004); // CPU owns RX; valid TX must remain untouched
        if(kind==7)memory.put(0x140,0xc0000003); // RX capacity not a word multiple
        if(kind==8)CHECK(spi.write(0x104,0,0x20000000|((RAM+0x101)&0xfffff)));
        const Bytes before=memory.bytes;
        CHECK(!spi.write(0,0,USR) && spi.error() && spi.dma_interrupt());
        CHECK(memory.bytes==before && bus.selects==0 && bus.exchanges==0);
        CHECK(spi.read(0x114,0,value) && value==(kind==6 || kind==7?4u:2u));
        CHECK(spi.write(0x11c,0,511) && !spi.dma_interrupt());
    }
    Esp32Spi spi;Memory memory;Bus bus;u32 value;
    memory.desc(0x100,4,4,0x1000,RAM+0x100,false);memory.desc(0x140,8,0,0x2000,0);
    CHECK(setup(spi,memory,bus,64) && arm(spi));
    CHECK(!spi.write(0,0,USR) && spi.error() && bus.selects==0);
    CHECK(spi.read(0x114,0,value) && value==2);
    for(unsigned kind=0;kind<2;++kind) {
        Esp32Spi limited;Memory ram;Bus peer;
        ram.desc(0x100,4,4,0x1000,0);ram.desc(0x140,4,0,0x2000,0);
        CHECK(setup(limited,ram,peer,kind?32:9) && arm(limited));
        if(kind)CHECK(limited.write(0x1c,0,0x18000000));
        CHECK(!limited.write(0,0,USR) && limited.error() && peer.selects==0);
        CHECK((ram.get(0x100)&0x80000000u) && (ram.get(0x140)&0x80000000u));
    }
    return true;
}
bool machine_dma_interrupt()
{
    esp::FlashImage layout;layout.chip=esp::CHIP_ESP32;layout.app_index=layout.boot_index=0;
    esp::Image image;image.chip=layout.chip;image.entry_point=0x40080000;
    esp::Segment segment;segment.address=image.entry_point;segment.data.assign(0x400,'\0');
    segment.data.replace(0,3,"\x00\x70\x00",3);image.segments.push_back(segment);layout.images.push_back(image);
    for(unsigned controller=0;controller<2;++controller) {
        EspMachine m(layout.chip);u32 value;const u32 base=0x3ff64000+controller*0x1000;
        CHECK(m.load(Bytes(0x100000,'\xff'),layout,false));
        CHECK(m.write(0x3ff000c0,4,(1u<<22)|(1u<<(controller?16:6))));
        CHECK(m.write(0x3ff005a8,4,(controller+1)<<(2+2*controller)));
        CHECK(m.write(RAM+0x100,4,0xc0000004) && m.write(RAM+0x104,4,0x3ffe1000) && m.write(RAM+0x108,4,0));
        CHECK(m.write(0x3ffe1000,4,0x12345678));
        CHECK(m.write(base+0x1c,4,1u<<28) && m.write(base+0x2c,4,31));
        CHECK(m.write(base+0x18,4,0x3043) && m.write(base+0x38,4,0));
        CHECK(m.write(base+0x110,4,32) && m.write(base+0x108,4,0x20000000|((RAM+0x100)&0xfffff)));
        CHECK(m.write(0x3ff00104+(53+controller)*4,4,0));
        m.cpu().set_special(XT_SR_VECBASE,image.entry_point);m.cpu().set_special(XT_SR_PS,0x40000);
        m.cpu().set_special(XT_SR_INTENABLE,1);
        CHECK(m.write(base,4,USR) && m.step()==XTENSA_OK);
        CHECK(m.cpu().pc()==image.entry_point+0x300 && m.cpu().special(XT_SR_CCOUNT)==128);
        CHECK(m.read(0x3ffe1000,4,value,false) && value==~0u);
        CHECK(m.read(0x400beffc,4,value,false) && value==~0u); // same SRAM word through IRAM
        CHECK(m.read(RAM+0x100,4,value,false) && value==0x40004004);
        CHECK(m.write(base+0x11c,4,511) && !(m.cpu().special(XT_SR_INTERRUPT)&1));
    }
    // The two controllers cannot simultaneously own one physical DMA channel.
    EspMachine m(layout.chip);u32 value;
    CHECK(m.load(Bytes(0x100000,'\xff'),layout,false));
    CHECK(m.write(0x3ff000c0,4,(1u<<22)|(1u<<16)|(1u<<6)));
    CHECK(m.write(0x3ff005a8,4,(1u<<2)|(1u<<4)));
    for(unsigned i=0;i<2;++i) {
        const u32 base=0x3ff64000+i*0x1000,desc=RAM+0x100+i*16;
        CHECK(m.write(desc,4,0xc0000004) && m.write(desc+4,4,RAM+0x1000+i*4) && m.write(desc+8,4,0));
        CHECK(m.write(base+0x1c,4,1u<<28) && m.write(base+0x2c,4,31));
        CHECK(m.write(base+0x108,4,0x20000000|(desc&0xfffff)));
    }
    CHECK(m.write(0x3ff64000,4,USR) && !m.write(0x3ff65000,4,USR));
    CHECK(m.read(0x3ff64000,4,value,false) && value==USR);
    CHECK(m.write(0x3ff005a8,4,(1u<<2)|(2u<<4)) && m.write(0x3ff65000,4,USR));
    CHECK(m.read(0x3ff65000,4,value,false) && value==USR);
    CHECK(m.write(0x3ff000c4,4,1u<<22));
    CHECK(m.read(0x3ff64000,4,value,false) && value==0 && m.read(0x3ff65000,4,value,false) && value==0);
    CHECK(m.read(RAM+0x100,4,value,false) && (value&0x80000000u));
    CHECK(m.write(0x3ff000c4,4,0) && m.write(0x3ff005a8,4,3u<<2));
    CHECK(m.write(0x3ff64108,4,0x20000000|((RAM+0x100)&0xfffff)) && !m.write(0x3ff64000,4,USR));
    return true;
}
}

int esp32_spi_dma_tests()
{
    checks=0;return chained_completion() && odd_bytes_and_clock_reset() && invalid_descriptors() && machine_dma_interrupt()?checks:-1;
}
