#include "esp/esp_machine.h"
#include "esp8266/esp8266_rom_phy.h"
#include <stdio.h>

namespace {
int checks;
#define CHECK(x) do { ++checks; if (!(x)) { printf("[FAIL] ESP machine %s:%d: %s\n",__FILE__,__LINE__,#x); return false; } } while(0)

esp::FlashImage image_for(esp::Chip chip,const Bytes &code=Bytes("\xf0\x20\x00",3))
{
    esp::FlashImage layout;layout.chip=chip;layout.boot_index=layout.app_index=0;
    esp::Image image;image.chip=chip;image.checksum_valid=true;
    image.entry_point=chip==esp::CHIP_ESP8266?0x40100000u:0x40080000u;
    esp::Segment segment;segment.address=image.entry_point;segment.data=code;
    image.segments.push_back(segment);layout.images.push_back(image);return layout;
}

bool memory_maps()
{
    const esp::Chip chips[]={esp::CHIP_ESP8266,esp::CHIP_ESP32};
    for(unsigned i=0;i<2;++i) {
        EspMachine m(chips[i]);std::string error;u32 value=0;
        CHECK(m.load(Bytes(0x100000,'\xff'),image_for(chips[i]),false,&error));
        CHECK(m.read(m.cpu().pc(),3,value,true) && value==0x0020f0);
        CHECK(m.write(0x3ffff000,4,0x12345678));
        CHECK(m.read(0x3ffff001,2,value,false) && value==0x3456);
        CHECK(!m.read(0x3ffff000,3,value,true));
        CHECK(!m.write(0xfffffffeu,4,1));
        CHECK(!m.read(0x12345678,4,value,false));
        CHECK(!m.diagnostic().empty());
        CHECK(m.load(Bytes(0x100000,'\xff'),image_for(chips[i]),false,&error));
        CHECK(m.diagnostic().empty() && m.instructions()==0);
        CHECK(m.read(0x3ffff000,4,value,false) && value==0);
    }
    EspMachine m(esp::CHIP_ESP32);u32 value;
    CHECK(m.write(0x3ff80000,4,0xabcdef01));
    CHECK(m.read(0x400c0000,4,value,false) && value==0xabcdef01);
    return true;
}

bool uart_mmio()
{
    const esp::Chip chips[]={esp::CHIP_ESP8266,esp::CHIP_ESP32};
    const u32 bases[]={0x60000000u,0x3ff40000u};
    for(unsigned i=0;i<2;++i) {
        EspMachine m(chips[i]);u32 value;
        CHECK(m.write(bases[i],4,'A'));
        CHECK(m.write(bases[i],4,'\n'));
        CHECK(m.uart()=="A\n");
        m.receive_uart(0,"xyz");
        CHECK(m.read(bases[i]+0x1c,4,value,false) && (value&255)==3);
        CHECK(m.read(bases[i],4,value,false) && value=='x');
        CHECK(m.read(bases[i]+0x1c,4,value,false) && (value&255)==2);
        CHECK(m.write(bases[i]+0x24,4,0x6002));
        CHECK(m.write(bases[i]+0x0c,4,3));
        CHECK(m.read(bases[i]+0x08,4,value,false) && value==3);
    }
    return true;
}

bool esp8266_phy_rom_table()
{
    EspMachine m(esp::CHIP_ESP8266);u32 value=0;
    const u32 pointer=0x3fffc730,table=0x3fffc734;
    CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
    CHECK(m.read(pointer,4,value,false) && value==table);
    /* Independent ROM ABI landmarks used by SDK phy_get_romfunc_addr:
     * ADC, MHz->channel, analog I2C and the final calibration entry. */
    const unsigned offsets[]={0,20,36,68,92,96,144,148,152,156,268,276,280};
    const u32 functions[]={0x400060c0,0,0x400062dc,0x400065a4,0,0,
        0x40007268,0x4000729c,0x400072d8,0x4000730c,0x40008b6c,0x40008d34,0};
    for(unsigned i=0;i<sizeof(offsets)/sizeof(offsets[0]);++i)
        CHECK(m.read(table+offsets[i],4,value,false) && value==functions[i]);
    m.cpu().set_reg(0,0x40100000);m.cpu().set_pc(0x40006b08);
    CHECK(m.step()==XTENSA_OK && m.cpu().reg(2)==table && m.diagnostic().empty());
    /* The getter must preserve guest function overrides and redirection.
     * SDK2/3 patches these slots rather than owning a private copy. */
    CHECK(m.write(table+268,4,0x40245c00));
    CHECK(m.write(pointer,4,0x3fff8000));
    m.cpu().set_pc(0x40006b08);
    CHECK(m.step()==XTENSA_OK && m.cpu().reg(2)==0x3fff8000 && m.diagnostic().empty());
    CHECK(m.read(table+268,4,value,false) && value==0x40245c00);
    CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
    CHECK(m.read(pointer,4,value,false) && value==table);
    CHECK(m.read(table+268,4,value,false) && value==0x40008b6c);
    /* The adjacent flash descriptor remains complete. */
    CHECK(m.read(0x3fffc718+20,4,value,false) && value==0xffff);
    return true;
}

bool esp8266_rom_analog_i2c()
{
    EspMachine m(esp::CHIP_ESP8266);u32 value=0;
    CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
    const unsigned hosts[]={0,2,7};
    for(unsigned i=0;i<3;++i) {
        const unsigned host=hosts[i];
        const u32 port=0x60000d00+host*4;
        m.cpu().set_reg(0,0x40100000);m.cpu().set_reg(2,0x6a);
        m.cpu().set_reg(3,host);m.cpu().set_reg(4,8);m.cpu().set_reg(5,0xa0+i);
        m.cpu().set_pc(0x400072d8);
        CHECK(m.step()==XTENSA_OK && m.cpu().pc()==0x40100000 && m.cpu().reg(2)==port-0x300);
        CHECK(m.read(port,4,value,false) && value==(0x01a0086au+(i<<16)));
    }
    for(unsigned i=0;i<3;++i) {
        const unsigned host=hosts[i];
        m.cpu().set_reg(0,0x40100000);m.cpu().set_reg(2,0x6a);
        m.cpu().set_reg(3,host);m.cpu().set_reg(4,8);m.cpu().set_pc(0x40007268);
        CHECK(m.step()==XTENSA_OK && m.cpu().reg(2)==0xa0+i);
        CHECK(m.read(0x60000d00+host*4,4,value,false) && value==(0x00a0086au+(i<<16)));
    }
    /* Native and HLE calls share the same device state in both directions. */
    CHECK(m.write(0x60000d08,4,0x0155086a));
    m.cpu().set_reg(0,0x40100000);m.cpu().set_reg(2,0x6a);
    m.cpu().set_reg(3,2);m.cpu().set_reg(4,8);m.cpu().set_pc(0x40007268);
    CHECK(m.step()==XTENSA_OK && m.cpu().reg(2)==0x55);
    CHECK(m.write(0x60000d08,4,0x0177096a));
    m.cpu().set_reg(2,0x6a);m.cpu().set_reg(3,2);m.cpu().set_reg(4,9);m.cpu().set_pc(0x40007268);
    CHECK(m.step()==XTENSA_OK && m.cpu().reg(2)==0x77);
    CHECK(m.write(0x60000d08,4,0x0000086a));
    CHECK(m.read(0x60000d08,4,value,false) && ((value>>16)&255)==0x55);
    /* Unknown analog state and writes to calibration-result registers must
     * retain the MMIO failure instead of returning fabricated success. */
    m.cpu().set_reg(2,0xff);m.cpu().set_reg(3,2);m.cpu().set_reg(4,0xff);m.cpu().set_pc(0x40007268);
    CHECK(m.step()==XTENSA_MEMORY_FAULT && m.diagnostic().find("unmodeled analog I2C reset value")!=std::string::npos);
    CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
    m.cpu().set_reg(0,0x40100000);m.cpu().set_reg(2,0x62);
    m.cpu().set_reg(3,1);m.cpu().set_reg(4,7);m.cpu().set_reg(5,1);m.cpu().set_pc(0x400072d8);
    CHECK(m.step()==XTENSA_MEMORY_FAULT && m.diagnostic().find("read-only")!=std::string::npos);
    return true;
}

bool call_esp8266_phy(EspMachine &m,u32 entry,unsigned msb,unsigned lsb,u32 data=0,u32 first=0x6a,u32 second=2,u32 third=8)
{
    m.cpu().set_reg(0,0x40100000);m.cpu().set_reg(1,0x3ffff000);
    m.cpu().set_reg(2,first);m.cpu().set_reg(3,second);m.cpu().set_reg(4,third);
    m.cpu().set_reg(5,msb);m.cpu().set_reg(6,lsb);m.cpu().set_reg(7,data);
    for(unsigned i=12;i<16;++i)m.cpu().set_reg(i,0x12340000+i);
    m.cpu().set_pc(entry);
    unsigned steps=0;
    while(m.cpu().pc()!=0x40100000 && steps++<1024)CHECK(m.step()==XTENSA_OK);
    CHECK(m.cpu().pc()==0x40100000 && m.cpu().reg(0)==0x40100000);
    CHECK(m.cpu().reg(1)==0x3ffff000);
    for(unsigned i=12;i<16;++i)CHECK(m.cpu().reg(i)==0x12340000+i);
    return true;
}

bool esp8266_rom_pbus()
{
    EspMachine m(esp::CHIP_ESP8266);u32 value=0,before=0;
    CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
    const unsigned blocks[]={0,2,4,7},indices[]={0,4,7,12};
    for(unsigned i=0;i<4;++i) {
        const unsigned data=0x81+i*43,index=indices[i];
        const u32 target=0x600005a4+(index/3)*4;
        const unsigned shift=index==12?0:18-9*(index%3);
        CHECK(m.read(target,4,before,false));
        CHECK(m.write(0x60000594,4,0xa5a50001));
        m.cpu().set_reg(0,0x40100000);m.cpu().set_reg(2,blocks[i]);
        m.cpu().set_reg(3,1);m.cpu().set_reg(4,data);m.cpu().set_pc(0x4000747c);
        CHECK(m.step()==XTENSA_OK && m.cpu().pc()==0x40100000 && m.cpu().reg(2)==0x60000200);
        CHECK(m.read(target,4,value,false) && value==((before&~(0x1ffu<<shift))|(data<<shift)));
        CHECK(m.read(0x60000594,4,value,false) && value==(0xa5a50001u|0x4000|(data<<5)|(blocks[i]<<2)));
        CHECK(m.read(0x600005a0,4,value,false) && !(value&0x80000000u));
    }
    m.cpu().set_reg(2,0);m.cpu().set_reg(3,0);m.cpu().set_reg(4,1);m.cpu().set_pc(0x4000747c);
    CHECK(m.step()==XTENSA_MEMORY_FAULT && m.diagnostic().find("PBUS register selector")!=std::string::npos);
    return true;
}

bool esp8266_rom_pbus_read()
{
    EspMachine m(esp::CHIP_ESP8266);u32 value=0;
    CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
    const unsigned offsets[]={0,2,4,5,7,9,11,12};
    for(unsigned block=0;block<8;++block) {
        CHECK(m.read(esp8266_rom_phy::PBUS_OFFSETS+block,1,value,false) && value==offsets[block]);
        for(unsigned reg=1;reg<=4;++reg) {
            const unsigned index=offsets[block]+(reg==4?2:reg-1);
            if(index>12)continue;
            const u32 data=0x143+block+reg;
            const u32 command=2|(block<<2)|(data<<5)|((reg==4?3:reg)<<14);
            CHECK(m.write(0x60000594,4,command));CHECK(m.write(0x60000594,4,command&~2u));
            m.cpu().set_reg(0,0x40100000);m.cpu().set_reg(2,block);m.cpu().set_reg(3,reg);
            m.cpu().set_pc(0x400074d8);
            CHECK(m.step()==XTENSA_OK && m.cpu().reg(2)==data && m.cpu().pc()==0x40100000);
        }
    }
    /* The ROM table is RAM, not a fixed host array. An SDK redirect and
     * eight-bit index wrap must select the same packed hardware bank. */
    CHECK(m.write(esp8266_rom_phy::PBUS_OFFSETS,1,255));
    CHECK(m.write(0x60000594,4,2|(0x159u<<5)|0x4000));
    CHECK(m.write(0x60000594,4,(0x159u<<5)|0x4000));
    m.cpu().set_reg(2,0);m.cpu().set_reg(3,2);m.cpu().set_pc(0x400074d8);
    CHECK(m.step()==XTENSA_OK && m.cpu().reg(2)==0x159);
    m.cpu().set_reg(2,0x20000000);m.cpu().set_reg(3,1);m.cpu().set_pc(0x400074d8);
    CHECK(m.step()==XTENSA_MEMORY_FAULT); // An unreadable table byte remains an error.
    return true;
}

bool esp8266_rom_masked_i2c()
{
    EspMachine m(esp::CHIP_ESP8266);u32 value=0;
    CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
    /* Exercise every valid field, including the full byte and both edge
     * bits, through the real analog device shared with direct MMIO. */
    for(unsigned low=0;low<8;++low)for(unsigned high=low;high<8;++high) {
        const u32 mask=(1u<<(high-low+1))-1;
        CHECK(m.write(0x60000d08,4,0x01a5086a));
        CHECK(call_esp8266_phy(m,0x4000729c,high,low));
        CHECK(m.cpu().reg(2)==((0xa5u>>low)&mask));
        CHECK(call_esp8266_phy(m,0x4000730c,high,low,0x13));
        CHECK(m.write(0x60000d08,4,0x0000086a));
        CHECK(m.read(0x60000d08,4,value,false));
        /* The silicon wrapper shifts the supplied byte without clamping it
         * to the field width; preserve that observable ABI behavior. */
        CHECK(((value>>16)&255)==(((0xa5u&~(mask<<low))|(0x13u<<low))&255));
    }
    /* Self-authored call0 callbacks save their arguments in RAM. The read
     * callback also redirects the PHY table: the subsequent write must use
     * the new table, not a cached host-side callback or the original slot. */
    const Bytes callbacks=H(
        "00 90 ff 3f 30 c7 ff 3f 00 82 ff 3f 81 fd ff 29 08 39 18 49 28 "
        "98 38 1b 99 99 38 81 fa ff 91 fa ff 99 08 22 a0 a5 0d f0 "
        "81 f6 ff 29 48 39 58 49 68 59 78 98 88 1b 99 99 88 5c 52 0d f0");
    for(unsigned i=0;i<callbacks.size();++i)CHECK(m.write(0x40100100+i,1,(u8)callbacks[i]));
    CHECK(m.write(0x3fffc730,4,0x3fff8000));
    CHECK(m.write(0x3fff8000+144,4,0x4010010c));
    CHECK(m.write(0x3fff8000+152,4,0)); // Calling the old write slot must fault.
    CHECK(m.write(0x3fff8200+152,4,0x40100128));
    CHECK(call_esp8266_phy(m,0x4000730c,5,2,3));
    CHECK(m.cpu().reg(2)==0x55);
    const u32 expected[]={0x6a,2,8,1,0x6a,2,8,0x8d,1};
    for(unsigned i=0;i<9;++i)CHECK(m.read(0x3fff9000+i*4,4,value,false) && value==expected[i]);
    CHECK(m.read(0x3fffc730,4,value,false) && value==0x3fff8200);

    /* A rejected ROM mapping is atomic: the no-ROM callback bridge remains
     * executable. Successful partial ROM loading removes the whole bridge,
     * and native masked functions remain native even in hybrid mode. */
    CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
    RomSegment rom;rom.address=rom.physical_address=0;rom.executable=true;
    rom.data=H("4c d2 0d f0"); // movi.n a2,77; ret.n
    std::vector<RomSegment> segments(1,rom);
    CHECK(!m.load_rom(segments));
    CHECK(m.write(0x60000d08,4,0x01a5086a));
    CHECK(call_esp8266_phy(m,0x4000729c,7,0) && m.cpu().reg(2)==0xa5);
    for(unsigned hybrid=0;hybrid<2;++hybrid) {
        CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
        segments[0].address=segments[0].physical_address=0x4000729c;
        CHECK(m.load_rom(segments));m.set_rom_hle(hybrid!=0);
        CHECK(call_esp8266_phy(m,0x4000729c,7,0) && m.cpu().reg(2)==77);
        CHECK(m.rom_calls()==0);
        CHECK(!m.read(esp8266_rom_phy::BRIDGE_BASE,4,value,true));
    }
    return true;
}

Bytes pbus_recording_callbacks()
{
    /* First callback records its arguments, then redirects the table;
     * later callbacks record the same tuple with a different identity. */
    return H("2e 01 10 40 00 90 ff 3f 30 c7 ff 3f 00 82 ff 3f 12 c1 f0 09 01 0c 15 "
        "01 fa ff c0 00 00 81 fa ff 91 fb ff 99 08 08 01 12 c1 10 0d f0 0c 25 "
        "81 f5 ff 98 08 c0 a9 11 aa a8 29 4a 39 5a 49 6a 59 7a 1b 99 99 08 5c 52 0d f0");
}

bool esp8266_rom_pbus_tx_off()
{
    EspMachine m(esp::CHIP_ESP8266);u32 value=0,before[3];
    CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
    const unsigned blocks[]={6,1,2},indices[]={11,2,4},data[]={0,12,0};
    for(unsigned i=0;i<3;++i) {
        CHECK(m.write(0x60000594,4,0x7fe2|(blocks[i]<<2)));
        CHECK(m.write(0x60000594,4,0x7fe0|(blocks[i]<<2)));
        CHECK(m.read(0x600005a4+(indices[i]/3)*4,4,before[i],false));
    }
    CHECK(call_esp8266_phy(m,0x400076fc,0,0));
    CHECK(m.rom_calls()==4 && m.cpu().reg(2)==0x60000200);
    for(unsigned i=0;i<3;++i) {
        const unsigned shift=18-9*(indices[i]%3);
        CHECK(m.read(0x600005a4+(indices[i]/3)*4,4,value,false));
        CHECK(value==((before[i]&~(0x1ffu<<shift))|(data[i]<<shift)));
    }
    /* The first guest callback redirects the table. The next two calls
     * must use the new callback, with the ROM's exact ordered arguments.
     * The fourth logged word identifies which callback handled the call. */
    CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
    const Bytes callbacks=pbus_recording_callbacks();
    for(unsigned i=0;i<callbacks.size();++i)CHECK(m.write(0x40100100+i,1,(u8)callbacks[i]));
    CHECK(m.write(0x3fffc730,4,0x3fff8000));
    CHECK(m.write(0x3fff8000+172,4,0x40100110));
    CHECK(m.write(0x3fff8200+172,4,0x4010012c));
    CHECK(call_esp8266_phy(m,0x400076fc,0,0) && m.cpu().reg(2)==85);
    CHECK(m.read(0x3fff9000,4,value,false) && value==3);
    const u32 expected[]={6,1,0,1, 1,1,12,2, 2,1,0,2};
    for(unsigned i=0;i<12;++i)CHECK(m.read(0x3fff9010+i*4,4,value,false) && value==expected[i]);
    CHECK(m.read(0x3fffc730,4,value,false) && value==0x3fff8200);

    /* A supplied ROM's wrapper remains native, including in hybrid mode. */
    RomSegment rom;rom.address=rom.physical_address=0x400076fc;rom.executable=true;
    rom.data=H("4c d2 0d f0"); // movi.n a2,77; ret.n
    const std::vector<RomSegment> segments(1,rom);
    for(unsigned hybrid=0;hybrid<2;++hybrid) {
        CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
        CHECK(m.load_rom(segments));m.set_rom_hle(hybrid!=0);
        CHECK(call_esp8266_phy(m,0x400076fc,0,0) && m.cpu().reg(2)==77);
        CHECK(m.rom_calls()==0 && !m.read(esp8266_rom_phy::PBUS_TX_OFF,4,value,true));
    }
    return true;
}

bool esp8266_rom_pbus_power()
{
    const u32 entries[]={0x40007688,0x400076cc,0x40007740,0x400077a0};
    const unsigned count[]={3,2,5,5};
    const u32 args[4][5][3]={
        {{2,1,0x131},{3,1,0},{3,2,0}},
        {{2,1,0x184},{3,2,6}},
        {{2,1,1},{7,1,95},{0,1,0x131},{1,1,127},{6,1,127}},
        {{2,1,1},{7,1,0},{0,1,0x131},{1,1,127},{6,1,127}}
    };
    const Bytes callbacks=pbus_recording_callbacks();
    for(unsigned n=0;n<4;++n) {
        EspMachine m(esp::CHIP_ESP8266);u32 value=0;
        CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
        CHECK(call_esp8266_phy(m,entries[n],0,0,0,0x131));
        CHECK(m.rom_calls()==1+count[n] && m.cpu().reg(2)==0x60000200);
        for(unsigned i=0;i<count[n];++i) {
            m.cpu().set_reg(2,args[n][i][0]);m.cpu().set_reg(3,args[n][i][1]);
            m.cpu().set_pc(0x400074d8);
            CHECK(m.step()==XTENSA_OK && m.cpu().reg(2)==args[n][i][2]);
        }
        CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
        for(unsigned i=0;i<callbacks.size();++i)CHECK(m.write(0x40100100+i,1,u8(callbacks[i])));
        CHECK(m.write(esp8266_rom_phy::POINTER,4,0x3fff8000));
        CHECK(m.write(0x3fff8000+172,4,0x40100110));
        CHECK(m.write(0x3fff8200+172,4,0x4010012c));
        CHECK(call_esp8266_phy(m,entries[n],0,0,0,0x131) && m.cpu().reg(2)==85);
        CHECK(m.read(0x3fff9000,4,value,false) && value==count[n]);
        for(unsigned i=0;i<count[n];++i) {
            for(unsigned a=0;a<3;++a)
                CHECK(m.read(0x3fff9010+i*16+a*4,4,value,false) && value==args[n][i][a]);
            CHECK(m.read(0x3fff901c+i*16,4,value,false) && value==(i?2u:1u));
        }
        RomSegment rom;rom.address=rom.physical_address=entries[n];rom.executable=true;
        rom.data=H("4c d2 0d f0");const std::vector<RomSegment> segments(1,rom);
        for(unsigned hybrid=0;hybrid<2;++hybrid) {
            CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
            CHECK(m.load_rom(segments));m.set_rom_hle(hybrid!=0);
            CHECK(call_esp8266_phy(m,entries[n],0,0) && m.cpu().reg(2)==77 && m.rom_calls()==0);
            CHECK(!m.read(esp8266_rom_phy::PBUS_RX_OFF,1,value,true));
        }
    }
    return true;
}

bool esp8266_rom_pbus_modes()
{
    EspMachine m(esp::CHIP_ESP8266);u32 value=0;
    CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
    CHECK(m.write(0x3ff20de0,4,0xa5a5a5a5));CHECK(m.write(0x3ff20c94,4,0x23457));
    CHECK(call_esp8266_phy(m,0x40006a98,0,0) && m.cpu().reg(2)==0x23456);
    CHECK(m.read(0x3ff20de0,4,value,false) && value==0x528000a7);
    CHECK(m.read(0x3ff20c94,4,value,false) && value==0x23456);
    CHECK(m.write(0x60009b08,4,0x1234));
    CHECK(call_esp8266_phy(m,0x40007410,0,0,0,16));
    CHECK(m.read(0x60009b08,4,value,false) && value==0x08001234);
    CHECK(m.read(0x60000594,4,value,false) && (value&1));
    m.cpu().set_reg(2,0);m.cpu().set_reg(3,1);m.cpu().set_pc(0x400074d8);
    CHECK(m.step()==XTENSA_OK && m.cpu().reg(2)==16);
    CHECK(call_esp8266_phy(m,0x40007448,0,0));
    CHECK(m.read(0x60009b08,4,value,false) && value==0x1234);
    CHECK(m.read(0x60000594,4,value,false) && !(value&1));
    CHECK(m.read(0x3ff20c94,4,value,false) && (value&1));

    /* A debug transition while RX is active must wait for actual PBUS
     * readiness. Advance the real device externally after proving the
     * guest has remained in its polling loop, then let it return. */
    CHECK(m.write(0x60000594,4,0));CHECK(m.write(0x3ff20c70,4,2));
    CHECK(call_esp8266_phy(m,0x40007688,0,0,0,0));
    m.cpu().set_reg(0,0x40100000);m.cpu().set_reg(1,0x3ffff000);m.cpu().set_pc(0x4000737c);
    for(unsigned i=0;i<160;++i)CHECK(m.step()==XTENSA_OK && m.cpu().pc()!=0x40100000);
    CHECK(m.read(0x60000594,4,value,false) && !(value&1));
    CHECK(m.read(0x60009b08,4,value,false) && !(value&0x08000000));
    CHECK(m.read(0x3ff20c94,4,value,false) && !(value&1));
    CHECK(m.write(0x60000594,4,2|(2u<<2)|(0x184u<<5)|0x4000));
    CHECK(m.write(0x60000594,4,0));
    CHECK(m.write(0x60000594,4,2|(3u<<2)|(6u<<5)|0x8000));
    CHECK(m.write(0x60000594,4,0));
    unsigned steps=0;
    while(m.cpu().pc()!=0x40100000 && steps++<160)CHECK(m.step()==XTENSA_OK);
    CHECK(m.cpu().pc()==0x40100000 && m.cpu().reg(1)==0x3ffff000);
    CHECK(m.read(0x60000594,4,value,false) && (value&1));
    CHECK(m.read(0x60009b08,4,value,false) && (value&0x08000000));

    /* Nested entry/exit resolve their own slots afresh, including a
     * callback that replaces the table before the next callback. */
    const Bytes callbacks=pbus_recording_callbacks();
    const u32 entries[]={0x40007410,0x40007448,0x4000737c};
    const unsigned slots[2][3]={{160,192,208},{200,196,188}};
    for(unsigned n=0;n<3;++n) {
        if(n<2) {
            CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
            for(unsigned i=0;i<callbacks.size();++i)CHECK(m.write(0x40100100+i,1,u8(callbacks[i])));
            CHECK(m.write(esp8266_rom_phy::POINTER,4,0x3fff8000));
            CHECK(m.write(0x3fff8000+slots[n][0],4,0x40100110));
            for(unsigned i=1;i<3;++i)CHECK(m.write(0x3fff8200+slots[n][i],4,0x4010012c));
            CHECK(call_esp8266_phy(m,entries[n],0,0,0,0x131) && m.cpu().reg(2)==85);
            CHECK(m.read(0x3fff9000,4,value,false) && value==3);
            const u32 first_args[]={0x131,n?85u:1u,n?85u:0x131u};
            for(unsigned i=0;i<3;++i) {
                CHECK(m.read(0x3fff9010+i*16,4,value,false) && value==first_args[i]);
                CHECK(m.read(0x3fff901c+i*16,4,value,false) && value==(i?2u:1u));
            }
        }
        RomSegment rom;rom.address=rom.physical_address=entries[n];rom.executable=true;
        rom.data=H("4c d2 0d f0");const std::vector<RomSegment> segments(1,rom);
        for(unsigned hybrid=0;hybrid<2;++hybrid) {
            CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
            CHECK(m.load_rom(segments));m.set_rom_hle(hybrid!=0);
            CHECK(call_esp8266_phy(m,entries[n],0,0) && m.cpu().reg(2)==77 && m.rom_calls()==0);
            CHECK(!m.read(esp8266_rom_phy::PBUS_DEBUG,1,value,true));
        }
    }
    return true;
}

bool esp8266_rom_pbus_workmode()
{
    EspMachine m(esp::CHIP_ESP8266);u32 value=0;
    CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
    const u32 timings[]={0u,~0u,0xa5a5a5a5u,0x12345678u};
    for(unsigned i=0;i<4;++i) {
        CHECK(m.write(0x3ff20de0,4,timings[i]));
        CHECK(m.write(0x3ff20c94,4,0x23456));
        m.cpu().set_reg(0,0x40100000);m.cpu().set_pc(0x40006ad4);
        CHECK(m.step()==XTENSA_OK && m.cpu().pc()==0x40100000 && m.cpu().reg(2)==0x23457);
        CHECK(m.read(0x3ff20de0,4,value,false) && value==((timings[i]&0xfcu)|((timings[i]>>1)&0x7f800000u)));
        CHECK(m.read(0x3ff20c94,4,value,false) && value==0x23457);
    }
    CHECK(m.write(0x60000594,4,0xa5a50001));
    CHECK(m.write(0x60009b08,4,0x18000011));
    CHECK(m.write(0x3ff20c94,4,0));
    CHECK(call_esp8266_phy(m,0x40007648,0,0));
    CHECK(m.read(0x60000594,4,value,false) && value==0xa5a50000);
    CHECK(m.read(0x60009b08,4,value,false) && value==0x10000011);
    CHECK(m.read(0x3ff20c94,4,value,false) && value==1);

    /* A patched no-argument callback stores the already-updated RF value
     * in RAM, proving that the guest's callback runs after both bus writes. */
    const Bytes callback=H("00 90 ff 3f 81 ff ff 29 08 4c d2 0d f0");
    // Callback body: l32r a8,3fff9000; s32i a2,a8,0; movi a2,77; ret.
    for(unsigned i=0;i<callback.size();++i)CHECK(m.write(0x40100200+i,1,(u8)callback[i]));
    CHECK(m.write(0x3fffc730,4,0x3fff8000));
    CHECK(m.write(0x3fff8000+120,4,0x40100204));
    CHECK(m.write(0x60000594,4,0x12340001));
    CHECK(m.write(0x60009b08,4,0x08001234));
    CHECK(m.write(0x3ff20c94,4,0));
    CHECK(call_esp8266_phy(m,0x40007648,0,0) && m.cpu().reg(2)==77);
    CHECK(m.read(0x3fff9000,4,value,false) && value==0x1234);
    CHECK(m.read(0x60000594,4,value,false) && value==0x12340000);
    CHECK(m.read(0x60009b08,4,value,false) && value==0x1234);
    CHECK(m.read(0x3ff20c94,4,value,false) && value==0);
    RomSegment rom;rom.address=rom.physical_address=0x40007648;rom.executable=true;
    rom.data=H("4c d2 0d f0");
    const std::vector<RomSegment> segments(1,rom);
    for(unsigned hybrid=0;hybrid<2;++hybrid) {
        CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
        CHECK(m.load_rom(segments));m.set_rom_hle(hybrid!=0);
        CHECK(call_esp8266_phy(m,0x40007648,0,0) && m.cpu().reg(2)==77);
        CHECK(m.rom_calls()==0 && !m.read(esp8266_rom_phy::PBUS_WORKMODE,4,value,true));
    }
    return true;
}

bool esp8266_rom_analog_sequences()
{
    const u32 entries[]={0x4000711c,0x4000718c,0x40007868,0x4000781c,0x400078dc};
    /* Native ROM RX/TX initialization, PLL reset/init/frequency setup.
     * Each tuple is block, host, register, data for patched table slot38. */
    const Bytes sequences[]={
        H("61 01 08 11 61 01 06 15 61 01 07 51 64 00 04 79 64 00 07 7b"),
        H("6b 02 01 68 6b 02 02 0f 6b 02 03 a8 6b 02 04 06 6b 02 05 08 "
          "6b 02 06 b8 6b 02 07 5b 6b 02 08 04 6b 02 09 00 6b 02 0a 74 6b 02 0b 07"),
        H("62 01 0a a6 62 01 0a a7 62 01 0a a5 63 00 01 f3 62 01 0b c0"),
        H("62 01 00 5f 62 01 00 7f 62 01 00 3f"),
        H("63 00 00 07 63 00 03 81 63 00 04 fe 63 00 05 33 63 00 00 17")
    };
    const Bytes callbacks=H(
        "3d 01 10 40 00 90 ff 3f 30 c7 ff 3f 00 82 ff 3f 12 c1 f0 02 61 00 "
        "01 fa ff c0 00 00 81 fa ff 98 18 1b 99 99 18 81 f8 ff 91 f9 ff 99 08 "
        "08 01 12 c1 10 0d f0 81 f4 ff 98 28 1b 99 99 28 81 f1 ff 98 08 c0 a9 11 "
        "aa a8 29 4a 39 5a 49 6a 59 7a 1b 99 99 08 5c 52 0d f0");
    for(unsigned n=0;n<sizeof(entries)/sizeof(entries[0]);++n) {
        EspMachine m(esp::CHIP_ESP8266);u32 value=0;
        const Bytes &sequence=sequences[n];const unsigned count=sequence.size()/4;
        const u32 argument=entries[n]==0x400078dc?0x3fffa000:0x6a;
        CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
        CHECK(m.write(0x3fffa000,4,0x0033fe81));
        CHECK(call_esp8266_phy(m,entries[n],0,0,0,argument));
        CHECK(m.rom_calls()==1+count);
        CHECK(m.cpu().reg(2)==0x60000a00u+u8(sequence[sequence.size()-3])*4u);
        for(unsigned i=0;i<count;++i) {
            bool replaced=false;
            for(unsigned j=i+1;j<count;++j)
                if(sequence.compare(i*4,3,sequence,j*4,3)==0)replaced=true;
            if(replaced)continue;
            const u32 port=0x60000d00+u8(sequence[i*4+1])*4;
            CHECK(m.write(port,4,u8(sequence[i*4])|(u32(u8(sequence[i*4+2]))<<8)));
            CHECK(m.read(port,4,value,false) && ((value>>16)&255)==u8(sequence[i*4+3]));
        }
        /* The first callback redirects the table. Later callbacks must
         * follow it, preserving every ordered argument and caller state. */
        CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
        for(unsigned i=0;i<callbacks.size();++i)CHECK(m.write(0x40100100+i,1,(u8)callbacks[i]));
        CHECK(m.write(0x3fffc730,4,0x3fff8000));
        CHECK(m.write(0x3fff8000+152,4,0x40100110));
        CHECK(m.write(0x3fff8200+152,4,0x40100134));
        CHECK(m.write(0x3fffa000,4,0x0033fe81));
        Bytes expected=sequence;
        if(entries[n]==0x400078dc) {
            /* Callback changes the second coefficient before that byte is
             * loaded. Snapshotting all three inputs at entry would be wrong. */
            const Bytes mutate=H("00 a0 ff 3f 10 01 10 40 81 fe ff 92 a0 99 92 48 01 81 fc ff a0 08 00");
            for(unsigned i=0;i<mutate.size();++i)CHECK(m.write(0x40100200+i,1,u8(mutate[i])));
            CHECK(m.write(0x3fff8000+152,4,0x40100208));
            expected[11]='\x99';
        }
        CHECK(call_esp8266_phy(m,entries[n],0,0,0,argument) && m.cpu().reg(2)==85);
        CHECK(m.read(0x3fff9000,4,value,false) && value==count);
        CHECK(m.read(0x3fff9004,4,value,false) && value==1);
        CHECK(m.read(0x3fff9008,4,value,false) && value==count-1);
        for(unsigned i=0;i<expected.size();++i)
            CHECK(m.read(0x3fff9010+i*4,4,value,false) && value==u8(expected[i]));
        RomSegment rom;rom.address=rom.physical_address=entries[n];rom.executable=true;
        rom.data=H("4c d2 0d f0");
        const std::vector<RomSegment> segments(1,rom);
        for(unsigned hybrid=0;hybrid<2;++hybrid) {
            CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
            CHECK(m.load_rom(segments));m.set_rom_hle(hybrid!=0);
            CHECK(call_esp8266_phy(m,entries[n],0,0,0,argument) && m.cpu().reg(2)==77);
            CHECK(m.rom_calls()==0 && !m.read(esp8266_rom_phy::RX_INIT,4,value,true));
        }
    }
    return true;
}

bool esp8266_rom_phy_registers()
{
    EspMachine m(esp::CHIP_ESP8266);u32 value=0;
    CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
    const u32 seeds[]={0,0xffffffffu,0xa55aa55au,0x12345678u};
    for(unsigned i=0;i<sizeof(seeds)/sizeof(seeds[0]);++i) {
        CHECK(m.write(0x60009b00,4,seeds[i]));
        CHECK(call_esp8266_phy(m,0x400060d0,0,0));
        CHECK(m.read(0x60009b00,4,value,false) && value==(seeds[i]|0x10000000u));
        CHECK(m.cpu().reg(2)==value);
        CHECK(call_esp8266_phy(m,0x400060ec,0,0));
        CHECK(m.read(0x60009b00,4,value,false) && value==(seeds[i]&0xefffffffu));
        CHECK(m.cpu().reg(2)==value);
        CHECK(m.write(0x60000710,4,seeds[i]));
        CHECK(call_esp8266_phy(m,0x40007804,0,0));
        CHECK(m.read(0x60000710,4,value,false) && value==(seeds[i]&0xc3ffffffu));
        CHECK(m.cpu().reg(2)==value);
    }
    const u32 gains[]={0,1,127,128,255,256,0xffffff80u,0xffffffffu,0x80000101u};
    const u32 threshold[]={0,0x400,0x1fc00,0x1fc00,0x1fc00,0x40000,0x1fc00,0x1fc00,0x40400};
    const u32 low_gain[]={0,2,254,254,254,512,254,254,514};
    for(unsigned i=0;i<sizeof(gains)/sizeof(gains[0]);++i) {
        CHECK(m.write(0x60009c28,4,0x55aa55aa));CHECK(m.write(0x60009d24,4,0xa55aa55a));
        CHECK(call_esp8266_phy(m,0x4000610c,0,0,0,gains[i]));
        CHECK(m.read(0x60009c28,4,value,false) && value==(0x55aa01aau|threshold[i]));
        CHECK(m.read(0x60009d24,4,value,false) && value==(0xa55aa500u|low_gain[i]));
        CHECK(m.cpu().reg(2)==gains[i]);
    }
    return true;
}

Bytes masked_i2c_recording_callbacks()
{
    return H(
        "2f 01 10 40 00 90 ff 3f 30 c7 ff 3f 00 82 ff 3f 10 07 00 60 12 c1 f0 02 61 00 "
        "01 f9 ff c0 00 00 81 fa ff 91 fa ff 99 08 08 01 12 c1 10 0d f0 81 f5 ff 98 08 "
        "b0 a9 11 aa a8 29 4a 39 5a 49 6a 59 7a 69 8a 79 9a b1 f2 ff b8 0b b9 aa 1b 99 "
        "99 08 5c 52 0d f0");
}

bool esp8266_rom_sar_init()
{
    EspMachine m(esp::CHIP_ESP8266);u32 value=0;
    CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
    CHECK(m.write(0x60000710,4,0xa000000f));
    CHECK(m.write(0x60000d08,4,0x01a5006c));CHECK(m.write(0x60000d08,4,0x01ad016c));
    CHECK(call_esp8266_phy(m,0x40006738,0,0));
    CHECK(m.rom_calls()==7 && m.cpu().reg(2)==0x60000a08);
    CHECK(m.read(0x60000710,4,value,false) && value==0xa200000f);
    CHECK(m.write(0x60000d08,4,0x006c));
    CHECK(m.read(0x60000d08,4,value,false) && ((value>>16)&255)==0xb5);
    CHECK(m.write(0x60000d08,4,0x016c));
    CHECK(m.read(0x60000d08,4,value,false) && ((value>>16)&255)==0xae);
    const Bytes callbacks=masked_i2c_recording_callbacks();
    CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
    for(unsigned i=0;i<callbacks.size();++i)CHECK(m.write(0x40100100+i,1,u8(callbacks[i])));
    CHECK(m.write(0x60000710,4,0xa000000f));
    CHECK(m.write(0x3fffc730,4,0x3fff8000));
    CHECK(m.write(0x3fff8000+156,4,0x40100114));CHECK(m.write(0x3fff8200+156,4,0x4010012f));
    CHECK(call_esp8266_phy(m,0x40006738,0,0) && m.cpu().reg(2)==85);
    CHECK(m.read(0x3fff9000,4,value,false) && value==2);
    const u32 args[2][7]={{0x6c,2,0,4,4,1,0xa200000f},{0x6c,2,1,1,0,2,0xa200000f}};
    for(unsigned call=0;call<2;++call)for(unsigned arg=0;arg<7;++arg)
        CHECK(m.read(0x3fff9010+call*32+arg*4,4,value,false) && value==args[call][arg]);
    RomSegment rom;rom.address=rom.physical_address=0x40006738;rom.executable=true;
    rom.data=H("4c d2 0d f0");const std::vector<RomSegment> segments(1,rom);
    for(unsigned hybrid=0;hybrid<2;++hybrid) {
        CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
        CHECK(m.load_rom(segments));m.set_rom_hle(hybrid!=0);
        CHECK(call_esp8266_phy(m,0x40006738,0,0) && m.cpu().reg(2)==77);
        CHECK(m.rom_calls()==0 && !m.read(esp8266_rom_phy::SAR_INIT,4,value,true));
    }
    return true;
}

bool call_esp8266_tone(EspMachine &m,const u32 *args)
{
    m.cpu().set_reg(0,0x40100000);m.cpu().set_reg(1,0x3ffff000);
    for(unsigned i=0;i<6;++i)m.cpu().set_reg(i+2,args[i]);
    for(unsigned i=6;i<9;++i)CHECK(m.write(0x3ffff000+(i-6)*4,4,args[i]));
    for(unsigned i=12;i<16;++i)m.cpu().set_reg(i,0x12345600+i);
    m.cpu().set_pc(0x400068b4);
    for(unsigned steps=0;m.cpu().pc()!=0x40100000 && steps<1024;++steps)
        CHECK(m.step()==XTENSA_OK);
    CHECK(m.cpu().pc()==0x40100000 && m.cpu().reg(1)==0x3ffff000);
    for(unsigned i=12;i<16;++i)CHECK(m.cpu().reg(i)==0x12345600+i);
    for(unsigned i=6;i<9;++i) {
        u32 value;CHECK(m.read(0x3ffff000+(i-6)*4,4,value,false) && value==args[i]);
    }
    return true;
}

bool esp8266_rom_tones()
{
    EspMachine m(esp::CHIP_ESP8266);u32 value=0;
    const u32 addresses[]={0x600005b8,0x600005bc,0x600005c4};
    const u32 initial[]={0x91234567,0xa1234567,0xe1234567};
    /* The clock callback records its argument, changes caller-saved
     * registers and returns 77. Tone setup must retain all nine arguments. */
    const Bytes callback=H("00 90 ff 3f 81 ff ff 29 08 7c f3 7c f4 7c f5 7c f6 7c f7 4c d2 0d f0");
    const u32 cases[][9]={
        {0,64,60,0,32,120,0,16,240},
        {1,64,60,1,32,120,1,16,240},
        {1,0x12345678,0xffffffffu,0,0,0,0,0,0},
        {0,0,0,3,0x400,257,0,0,0},
        {0,0,0,0,0,0,0x101,0x8000,0x1ff},
        {0xffffffffu,0x80000000u,256,2,0xff,0,0x102,0xffff,256}
    };
    for(unsigned n=0;n<sizeof(cases)/sizeof(cases[0]);++n) {
        CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
        for(unsigned i=0;i<callback.size();++i)CHECK(m.write(0x40100200+i,1,u8(callback[i])));
        CHECK(m.write(esp8266_rom_phy::TABLE+60,4,0x40100204));
        for(unsigned i=0;i<3;++i)CHECK(m.write(addresses[i],4,initial[i]));
        CHECK(call_esp8266_tone(m,cases[n]));
        CHECK(m.cpu().reg(2)==(cases[n][6]&255) && m.rom_calls()==1);
        CHECK(m.read(0x3fff9000,4,value,false) && value==1);
        for(unsigned i=0;i<3;++i) {
            const u32 enable=i==2?cases[n][6]&255:cases[n][3*i];
            const u32 amplitude=i==2?u32(s32(s16(cases[n][7]))):cases[n][3*i+1];
            const u32 phase=((256-cases[n][3*i+2])&255)<<10;
            const u32 expect=enable?(initial[i]&(i==2?0xe0000000u:0xf0000000u))|
                (enable<<18)|amplitude|phase|(i==2?enable<<28:0):initial[i];
            CHECK(m.read(addresses[i],4,value,false) && value==expect);
        }
    }
    const u32 selections[]={0,1,2,3,4,0xffffffffu};
    for(unsigned n=0;n<6;++n) {
        CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
        for(unsigned i=0;i<callback.size();++i)CHECK(m.write(0x40100200+i,1,u8(callback[i])));
        CHECK(m.write(esp8266_rom_phy::TABLE+60,4,0x40100204));
        for(unsigned i=0;i<3;++i)CHECK(m.write(addresses[i],4,0xffffffffu));
        CHECK(call_esp8266_phy(m,0x4000698c,0,0,0,selections[n]));
        CHECK(m.cpu().reg(2)==77 && m.rom_calls()==1);
        CHECK(m.read(0x3fff9000,4,value,false) && value==0);
        for(unsigned i=0;i<3;++i) {
            const bool selected=selections[n]<1 || selections[n]>3 || selections[n]==i+1;
            CHECK(m.read(addresses[i],4,value,false) && value==(selected?0xfffbffffu:0xffffffffu));
        }
    }
    /* Exercise actual analog I2C state through both clock wrappers. */
    for(unsigned rx=0;rx<2;++rx)for(unsigned enable=0;enable<2;++enable) {
        CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
        CHECK(m.write(0x60000d00,4,0x01a51c77));
        CHECK(m.write(0x60000d04,4,0x01aa157c));
        CHECK(call_esp8266_phy(m,rx?0x40006550:0x4000650c,0,0,0,enable));
        CHECK(m.rom_calls()==7 && m.cpu().reg(2)==0x60000a04);
        CHECK(m.write(0x60000d00,4,0x1c77));
        CHECK(m.read(0x60000d00,4,value,false) && ((value>>16)&255)==((0xa5u&~(1u<<(rx?5:6)))|(enable<<(rx?5:6))));
        CHECK(m.write(0x60000d04,4,0x157c));
        CHECK(m.read(0x60000d04,4,value,false) && ((value>>16)&255)==((0xaau&~(1u<<rx))|(enable<<rx)));
    }
    /* A masked-write callback can replace the entire PHY table between
     * clock writes. Both wrappers reload it and preserve the original input. */
    const Bytes callbacks=masked_i2c_recording_callbacks();
    for(unsigned rx=0;rx<2;++rx) {
        CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
        for(unsigned i=0;i<callbacks.size();++i)CHECK(m.write(0x40100100+i,1,u8(callbacks[i])));
        CHECK(m.write(esp8266_rom_phy::POINTER,4,0x3fff8000));
        CHECK(m.write(0x3fff8000+156,4,0x40100114));CHECK(m.write(0x3fff8200+156,4,0x4010012f));
        CHECK(call_esp8266_phy(m,rx?0x40006550:0x4000650c,0,0,0,5));
        CHECK(m.cpu().reg(2)==85 && m.rom_calls()==1);
        CHECK(m.read(0x3fff9000,4,value,false) && value==2);
        const u32 args[2][6]={{0x77,0,28,rx?5u:6u,rx?5u:6u,5},{0x7c,1,21,rx,rx,5}};
        for(unsigned call=0;call<2;++call)for(unsigned arg=0;arg<6;++arg)
            CHECK(m.read(0x3fff9010+call*32+arg*4,4,value,false) && value==args[call][arg]);
    }
    const u32 entries[]={0x400068b4,0x4000698c,0x4000650c,0x40006550};
    for(unsigned i=0;i<4;++i)for(unsigned hybrid=0;hybrid<2;++hybrid) {
        CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
        RomSegment rom;rom.address=rom.physical_address=entries[i];rom.executable=true;
        rom.data=H("4c d2 0d f0");CHECK(m.load_rom(std::vector<RomSegment>(1,rom)));m.set_rom_hle(hybrid!=0);
        CHECK(call_esp8266_phy(m,entries[i],0,0) && m.cpu().reg(2)==77 && !m.rom_calls());
        CHECK(!m.read(esp8266_rom_phy::START_TX_TONE,1,value,true));
    }
    return true;
}

class FmSarSamples : public EspMachine {
public:
    FmSarSamples():EspMachine(esp::CHIP_ESP8266),control(0x65),started(0),reads(0) {}
    u32 control;u64 started;unsigned reads;u32 samples[8];std::vector<u32> controls;
    virtual bool read(u32 address,unsigned size,u32 &value,bool instruction) {
        if(!instruction && size==4 && address==0x60000d50) {value=control;return true;}
        if(!instruction && size==4 && address>=0x60000d80 && address<=0x60000d9c && !(address&3)) {
            if(elapsed_us()<started+25 || address!=0x60000d80+reads*4)return false;
            value=samples[reads++];return true;
        }
        return EspMachine::read(address,size,value,instruction);
    }
    virtual bool write(u32 address,unsigned size,u32 value) {
        if(size==4 && address==0x60000d50) {
            controls.push_back(value);control=value;if(value&2)started=elapsed_us();return true;
        }
        return EspMachine::write(address,size,value);
    }
};

bool esp8266_rom_power_db()
{
    EspMachine m(esp::CHIP_ESP8266);u32 value=0;
    CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
    const u32 linear[][3]={
        {0,3,0},{1,3,4},{2,3,8},{4,3,16},{8,3,28},{15,3,46},{16,3,48},{31,3,94},
        {32,3,96},{64,3,144},{0x80000000u,3,1344},{0xffffffffu,3,1390},
        {1,2,8},{1,1,16},{1,0,28},{15,4,25},{16,35,48},{16,34,0},{0x80000000u,0xffffffffu,1390}
    };
    for(unsigned i=0;i<sizeof(linear)/sizeof(linear[0]);++i) {
        m.cpu().set_reg(0,0x40100000);m.cpu().set_reg(2,linear[i][0]);m.cpu().set_reg(3,linear[i][1]);
        m.cpu().set_pc(0x40006484);CHECK(m.step()==XTENSA_OK && m.cpu().reg(2)==linear[i][2]);
    }
    CHECK(m.write(esp8266_rom_phy::DB_TABLE,1,99));
    m.cpu().set_reg(2,16);m.cpu().set_reg(3,3);m.cpu().set_pc(0x40006484);
    CHECK(m.step()==XTENSA_OK && m.cpu().reg(2)==147);
    CHECK(m.write(esp8266_rom_phy::DB_TABLE+15,1,0));
    m.cpu().set_reg(2,31);m.cpu().set_pc(0x40006484);
    CHECK(m.step()==XTENSA_OK && m.cpu().reg(2)==48);
    /* Supply independent known SAR waveforms, while checking the ROM's
     * falling/rising START sequence, 25us delay, and ordered eight reads. */
    const int samples[][8]={{0,1,2,3,4,5,6,7},{0,-1,-2,-3,-4,-5,-6,-7},
        {0,2047,-2047,2047,-2047,-2047,2047,2047}};
    const int expected[][2]={{-27,-12},{27,12},{-8188,-24564}};
    for(unsigned n=0;n<3;++n) {
        FmSarSamples sar;CHECK(sar.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
        for(unsigned i=0;i<8;++i)sar.samples[i]=0xa0000000u|unsigned(2048-samples[n][i]);
        CHECK(sar.write(0x3fff9000,4,0xaabbccdd));CHECK(sar.write(0x3fff9004,4,0x11223344));
        CHECK(call_esp8266_phy(sar,0x400062dc,0,0,0,0x3fff9000,0x3fff9004));
        CHECK(sar.cpu().reg(2)==0x3fff9000 && sar.rom_calls()==2 && sar.reads==8);
        CHECK(sar.controls.size()==2 && sar.controls[0]==0x65 && sar.controls[1]==0x67);
        CHECK(sar.read(0x3fff9000,4,value,false) && value==(0xaabb0000u|u16(expected[n][0])));
        CHECK(sar.read(0x3fff9004,4,value,false) && value==(0x11220000u|u16(expected[n][1])));
    }
    /* Complete integration uses the modeled RF detector and real analog
     * controls, rather than the deterministic sample bus above. */
    CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
    CHECK(m.write(0x60000d08,4,0x0108016b));CHECK(m.write(0x60000d08,4,0x0148026b));
    CHECK(m.write(0x600005b8,4,0x40040));CHECK(m.write(0x60000d50,4,0x1c));
    CHECK(call_esp8266_phy(m,0x400063b0,0,0,0,312));
    CHECK(m.cpu().reg(2)>312 && m.cpu().reg(2)<1500 && m.elapsed_us()>=25 && m.rom_calls()==5);
    const Bytes callbacks=H(
        "30 c7 ff 3f 00 82 ff 3f 00 84 ff 3f 00 90 ff 3f 42 a0 78 42 52 00 7c d4 42 53 00 "
        "41 f9 ff 51 f9 ff 59 04 0d f0 41 f6 ff 51 f8 ff 59 04 72 a0 64 86 00 00 72 a0 c8 "
        "41 f5 ff 58 04 d0 65 11 4a 66 29 46 39 56 1b 55 59 04 7a 22 0d f0");
    const u32 offsets[]={0,32760,0xffffffffu};
    const u32 results[]={23,u32(-32753),22};
    for(unsigned n=0;n<3;++n) {
        CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
        for(unsigned i=0;i<callbacks.size();++i)CHECK(m.write(0x40100100+i,1,u8(callbacks[i])));
        CHECK(m.write(esp8266_rom_phy::POINTER,4,0x3fff8000));
        CHECK(m.write(0x3fff8000+36,4,0x40100110));CHECK(m.write(0x3fff8200+56,4,0x40100125));
        CHECK(m.write(0x3fff8400+56,4,0x40100133));
        CHECK(call_esp8266_phy(m,0x400063b0,0,0,0,offsets[n]));
        CHECK(m.cpu().reg(2)==results[n] && m.rom_calls()==1);
        CHECK(m.read(0x3fff9000,4,value,false) && value==2);
        CHECK(m.read(0x3fff9010,4,value,false) && value==120);
        CHECK(m.read(0x3fff9014,4,value,false) && value==3);
        CHECK(m.read(0x3fff9018,4,value,false) && value==u32(-3));
        CHECK(m.read(0x3fff901c,4,value,false) && value==3);
    }
    const u32 entries[]={0x400062dc,0x400063b0,0x40006484,0x40006a1c};
    for(unsigned i=0;i<4;++i)for(unsigned hybrid=0;hybrid<2;++hybrid) {
        CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
        RomSegment rom;rom.address=rom.physical_address=entries[i];rom.executable=true;
        rom.data=H("4c d2 0d f0");CHECK(m.load_rom(std::vector<RomSegment>(1,rom)));m.set_rom_hle(hybrid!=0);
        CHECK(call_esp8266_phy(m,entries[i],0,0) && m.cpu().reg(2)==77 && !m.rom_calls());
        CHECK(!m.read(esp8266_rom_phy::GET_POWER_DB,1,value,true));
    }
    return true;
}

bool esp8266_rom_iq_trim()
{
    EspMachine m(esp::CHIP_ESP8266);u32 value=0;
    /* Signed conversion precedes saturation in sign/magnitude mode. The
     * return sign tests (negative & mode), preserving even mode values. */
    const int cases[][6]={
        {0,0,-40,-31,33,0},{1,0,-20,-15,17,0},{0,1,-40,-31,31,1},
        {1,1,-20,-15,15,1},{1,2,-20,15,15,1},{0,1,40,31,31,0},
        {1,1,20,15,15,0},{1,1,-128,-128,0,1},{1,1,-129,127,1,1},
        {0,1,-129,127,1,1},{0,1,-256,0,0,1},
        {1,1,(-2147483647-1),0,0,1},{0,0,(-2147483647-1),-31,33,0},
        {0,1,2147483647,31,31,0},{7,1,-19,-15,15,1}
    };
    for(unsigned n=0;n<sizeof(cases)/sizeof(cases[0]);++n) {
        const int *args=cases[n];
        CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
        CHECK(m.write(0x60000d00,4,0x01aa0f77));
        CHECK(m.write(0x60000d00,4,0x01551077));
        CHECK(m.write(0x60000d00,4,0x01c31177));
        CHECK(call_esp8266_phy(m,0x40008a70,0,0,0,u32(args[2]),args[0],args[1]));
        CHECK(m.cpu().reg(2)==u32(args[3]) && m.rom_calls()==unsigned(args[1]?7:4));
        unsigned expected[3]={0xaa,0x55,0xc3};
        if(args[0]) {
            if(args[1])expected[1]=(expected[1]&~1u)|unsigned(args[5]);
            expected[1]=(expected[1]&7u)|(unsigned(args[4])<<3);
        } else {
            if(args[1])expected[0]=(expected[0]&~64u)|(unsigned(args[5])<<6);
            expected[2]=(expected[2]&0xc0u)|unsigned(args[4]);
        }
        for(unsigned reg=0;reg<3;++reg) {
            CHECK(m.write(0x60000d00,4,((15+reg)<<8)|0x77));
            CHECK(m.read(0x60000d00,4,value,false) && ((value>>16)&255)==expected[reg]);
        }
    }
    const Bytes callbacks=masked_i2c_recording_callbacks();
    for(unsigned mode=0;mode<2;++mode) {
        CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
        for(unsigned i=0;i<callbacks.size();++i)CHECK(m.write(0x40100100+i,1,u8(callbacks[i])));
        CHECK(m.write(0x3fffc730,4,0x3fff8000));
        CHECK(m.write(0x3fff8000+156,4,0x40100114));CHECK(m.write(0x3fff8200+156,4,0x4010012f));
        CHECK(m.write(0x60000d00,4,0x01551077));
        CHECK(call_esp8266_phy(m,0x40008a70,0,0,0,u32(-7),1,mode));
        CHECK(m.cpu().reg(2)==u32(-7) && m.rom_calls()==1);
        CHECK(m.read(0x3fff9000,4,value,false) && value==1+mode);
        const u32 args[3][6]={{0x77,0,16,7,3,25},{0x77,0,16,0,0,1},{0x77,0,16,7,3,7}};
        for(unsigned call=0;call<1+mode;++call)for(unsigned arg=0;arg<6;++arg)
            CHECK(m.read(0x3fff9010+call*32+arg*4,4,value,false) && value==args[mode?1+call:0][arg]);
        CHECK(m.write(0x60000d00,4,0x1077));
        CHECK(m.read(0x60000d00,4,value,false) && ((value>>16)&255)==0x55);
    }
    RomSegment rom;rom.address=rom.physical_address=0x40008a70;rom.executable=true;
    rom.data=H("4c d2 0d f0");const std::vector<RomSegment> segments(1,rom);
    for(unsigned hybrid=0;hybrid<2;++hybrid) {
        CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
        CHECK(m.load_rom(segments));m.set_rom_hle(hybrid!=0);
        CHECK(call_esp8266_phy(m,0x40008a70,0,0) && m.cpu().reg(2)==77 && !m.rom_calls());
        CHECK(!m.read(esp8266_rom_phy::RFCAL_TXIQ_SET_REG,4,value,true));
    }
    return true;
}

bool esp8266_rom_mhz2ieee()
{
    EspMachine m(esp::CHIP_ESP8266);u32 value=0;
    CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
    const int cases[][3]={{2407,0,0},{2412,0,1},{2412,128,1},{2472,128,13},
        {2483,0,15},{2484,0,14},{2484,128,14},{2485,0,-1},{2485,128,14},
        {2512,0,-1},{2512,128,15},{5170,128,-109},{5180,128,-108},
        {2402,0,-1},{2406,0,0},{0,0,31},{-1,0,-1},{-1,128,-110}};
    for(unsigned n=0;n<sizeof(cases)/sizeof(cases[0]);++n) {
        CHECK(call_esp8266_phy(m,0x400065a4,0,0,0,u32(cases[n][0]),cases[n][1]));
        CHECK(m.cpu().reg(2)==u32(cases[n][2]));
    }
    RomSegment rom;rom.address=rom.physical_address=0x400065a4;rom.executable=true;
    rom.data=H("4c d2 0d f0");
    for(unsigned hybrid=0;hybrid<2;++hybrid) {
        CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
        CHECK(m.load_rom(std::vector<RomSegment>(1,rom)));m.set_rom_hle(hybrid!=0);
        CHECK(call_esp8266_phy(m,0x400065a4,0,0) && m.cpu().reg(2)==77 && !m.rom_calls());
        CHECK(!m.read(esp8266_rom_phy::MHZ2IEEE,4,value,true));
    }
    return true;
}

bool esp8266_rom_rx_iq_trim()
{
    EspMachine m(esp::CHIP_ESP8266);u32 value=0;
    const int cases[][6]={
        {0,0,-40,-31,33,0},{1,0,-20,-15,17,0},{0,1,-40,-31,31,1},
        {1,1,-20,-15,15,1},{1,2,-20,15,15,1},{0,1,40,31,31,0},
        {1,1,-128,-128,0,1},{1,1,-129,127,1,1},{0,1,-129,127,1,1},
        {0,1,-256,0,0,1},{1,1,(-2147483647-1),0,0,1},
        {0,0,(-2147483647-1),-31,33,0},{0,1,2147483647,31,31,0},{7,1,-19,-15,15,1}
    };
    for(unsigned n=0;n<sizeof(cases)/sizeof(cases[0]);++n) {
        const int *args=cases[n];
        CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
        CHECK(m.write(0x60000d00,4,0x01a51877));CHECK(m.write(0x60000d00,4,0x01551977));
        CHECK(m.write(0x60000d00,4,0x01c31a77));CHECK(m.write(0x3fff9000,4,0xdeadbeef));
        CHECK(call_esp8266_phy(m,0x40008264,args[1],0,0,u32(args[2]),0x3fff9000,args[0]));
        CHECK(m.cpu().reg(2)==u32(args[3]));
        CHECK(m.read(0x3fff9000,4,value,false) && value==(args[1]?(0xdeadbe00u|unsigned(args[5])):0xdeadbeefu));
        unsigned expected[]={0xa5,0x55,0xc3};
        if(args[1]) {
            const unsigned bit=args[0]?5:3;
            expected[0]=(expected[0]&~(1u<<bit))|(unsigned(args[5])<<bit);
        }
        if(args[0])expected[1]=(expected[1]&0xe0)|unsigned(args[4]);
        else {
            expected[1]=(expected[1]&31)|((unsigned(args[4])>>3)<<5);
            expected[2]=(expected[2]&0xf8)|(unsigned(args[4])&7);
        }
        for(unsigned i=0;i<3;++i) {
            CHECK(m.write(0x60000d00,4,((24+i)<<8)|0x77));
            CHECK(m.read(0x60000d00,4,value,false) && ((value>>16)&255)==expected[i]);
        }
    }
    /* Mode0 does not dereference its sign pointer. Sign/magnitude mode
     * writes it before performing any analog callback. */
    CHECK(call_esp8266_phy(m,0x40008264,0,0,0,3,0x20000000,1));
    m.cpu().set_reg(0,0x40100000);m.cpu().set_reg(1,0x3ffff000);
    m.cpu().set_reg(2,3);m.cpu().set_reg(3,0x20000000);m.cpu().set_reg(4,1);m.cpu().set_reg(5,1);
    m.cpu().set_pc(0x40008264);XtensaResult result=XTENSA_OK;unsigned steps=0;
    while(result==XTENSA_OK && ++steps<1024)result=m.step();
    CHECK(result==XTENSA_MEMORY_FAULT);
    const Bytes callbacks=masked_i2c_recording_callbacks();
    CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
    for(unsigned i=0;i<callbacks.size();++i)CHECK(m.write(0x40100100+i,1,u8(callbacks[i])));
    CHECK(m.write(esp8266_rom_phy::POINTER,4,0x3fff8000));
    CHECK(m.write(0x3fff8000+156,4,0x40100114));CHECK(m.write(0x3fff8200+156,4,0x4010012f));
    CHECK(call_esp8266_phy(m,0x40008264,1,0,0,u32(-19),0x3fffa000,0));
    CHECK(m.cpu().reg(2)==u32(-19) && m.rom_calls()==1);
    CHECK(m.read(0x3fff9000,4,value,false) && value==3);
    CHECK(m.read(0x3fffa000,1,value,false) && value==1);
    const u32 args[][6]={{0x77,0,24,3,3,1},{0x77,0,25,7,5,2},{0x77,0,26,2,0,3}};
    for(unsigned call=0;call<3;++call)for(unsigned arg=0;arg<6;++arg)
        CHECK(m.read(0x3fff9010+call*32+arg*4,4,value,false) && value==args[call][arg]);
    RomSegment rom;rom.address=rom.physical_address=0x40008264;rom.executable=true;
    rom.data=H("4c d2 0d f0");
    for(unsigned hybrid=0;hybrid<2;++hybrid) {
        CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
        CHECK(m.load_rom(std::vector<RomSegment>(1,rom)));m.set_rom_hle(hybrid!=0);
        CHECK(call_esp8266_phy(m,0x40008264,0,0) && m.cpu().reg(2)==77 && !m.rom_calls());
        CHECK(!m.read(esp8266_rom_phy::RFCAL_RXIQ_SET_REG,4,value,true));
    }
    return true;
}

bool esp8266_rom_analog_tx_scale()
{
    EspMachine m(esp::CHIP_ESP8266);u32 value=0;
    const u32 cases[][3]={{0,0,0},{1,1,0},{63,63,0},{64,63,255},
        {127,63,192},{255,63,64},{256,63,63},{0x80000000,63,63},{0xffffffff,63,64}};
    for(unsigned n=0;n<sizeof(cases)/sizeof(cases[0]);++n) {
        CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
        CHECK(m.write(0x60000d00,4,0x01aa0977));
        CHECK(call_esp8266_phy(m,0x4000678c,0,0,0,cases[n][0]));
        CHECK(m.cpu().reg(2)==cases[n][1]);
        CHECK(m.write(0x60000d00,4,0x0977));
        CHECK(m.read(0x60000d00,4,value,false) && ((value>>16)&255)==cases[n][2]);
    }
    const Bytes callbacks=masked_i2c_recording_callbacks();
    CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
    for(unsigned i=0;i<callbacks.size();++i)CHECK(m.write(0x40100100+i,1,u8(callbacks[i])));
    CHECK(m.write(esp8266_rom_phy::POINTER,4,0x3fff8000));
    CHECK(m.write(0x3fff8000+156,4,0x40100114));
    CHECK(call_esp8266_phy(m,0x4000678c,0,0,0,64) && m.cpu().reg(2)==63 && m.rom_calls()==1);
    CHECK(m.read(0x3fff9000,4,value,false) && value==1);
    const u32 args[]={0x77,0,9,7,0,255};
    for(unsigned i=0;i<6;++i)CHECK(m.read(0x3fff9010+i*4,4,value,false) && value==args[i]);
    RomSegment rom;rom.address=rom.physical_address=0x4000678c;rom.executable=true;
    rom.data=H("4c d2 0d f0");
    for(unsigned hybrid=0;hybrid<2;++hybrid) {
        CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
        CHECK(m.load_rom(std::vector<RomSegment>(1,rom)));m.set_rom_hle(hybrid!=0);
        CHECK(call_esp8266_phy(m,0x4000678c,0,0) && m.cpu().reg(2)==77 && !m.rom_calls());
        CHECK(!m.read(esp8266_rom_phy::SET_ANA_INF_TX_SCALE,4,value,true));
    }
    return true;
}

bool esp8266_rom_loopback_gain()
{
    EspMachine m(esp::CHIP_ESP8266);u32 value=0;
    CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
    CHECK(call_esp8266_phy(m,0x400067c8,0x16,0,0,0x71,0x104,0x1c));
    CHECK(m.cpu().reg(2)==0x60000200 && m.rom_calls()==6);
    const u32 writes[][3]={{7,1,0x71},{2,1,0x104},{3,1,0x1c},{3,2,0x16}};
    for(unsigned i=0;i<4;++i) {
        CHECK(call_esp8266_phy(m,0x400074d8,0,0,0,writes[i][0],writes[i][1]));
        CHECK(m.cpu().reg(2)==writes[i][2]);
    }
    const Bytes callbacks=masked_i2c_recording_callbacks();
    CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
    for(unsigned i=0;i<callbacks.size();++i)CHECK(m.write(0x40100100+i,1,u8(callbacks[i])));
    CHECK(m.write(esp8266_rom_phy::POINTER,4,0x3fff8000));
    CHECK(m.write(0x3fff8000+172,4,0x40100114));CHECK(m.write(0x3fff8200+172,4,0x4010012f));
    CHECK(call_esp8266_phy(m,0x400067c8,0x12345678,0,0,0xffffffff,0x87654321,0x89abcdef));
    CHECK(m.cpu().reg(2)==85 && m.rom_calls()==1);
    CHECK(m.read(0x3fff9000,4,value,false) && value==5);
    const u32 args[][3]={{2,1,0x185},{7,1,0xffffffff},{2,1,0x87654321},{3,1,0x89abcdef},{3,2,0x12345678}};
    for(unsigned call=0;call<5;++call)for(unsigned arg=0;arg<3;++arg)
        CHECK(m.read(0x3fff9010+call*32+arg*4,4,value,false) && value==args[call][arg]);
    RomSegment rom;rom.address=rom.physical_address=0x400067c8;rom.executable=true;
    rom.data=H("4c d2 0d f0");
    for(unsigned hybrid=0;hybrid<2;++hybrid) {
        CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
        CHECK(m.load_rom(std::vector<RomSegment>(1,rom)));m.set_rom_hle(hybrid!=0);
        CHECK(call_esp8266_phy(m,0x400067c8,0,0) && m.cpu().reg(2)==77 && !m.rom_calls());
        CHECK(!m.read(esp8266_rom_phy::SET_LOOPBACK_GAIN,4,value,true));
    }
    return true;
}

class IqResultSamples : public EspMachine {
public:
    IqResultSamples():EspMachine(esp::CHIP_ESP8266) {}
    virtual bool read(u32 address,unsigned size,u32 &value,bool instruction) {
        if(!instruction && size==4 && address==0x600005dc) {value=16000;return true;}
        if(!instruction && size==4 && address==0x600005e0) {value=u32(-8000);return true;}
        return EspMachine::read(address,size,value,instruction);
    }
};

bool esp8266_rom_iq_measurement()
{
    EspMachine m(esp::CHIP_ESP8266);u32 value=0;
    CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
    CHECK(call_esp8266_phy(m,0x40006400,0,0) && m.cpu().reg(2)==0x1000);
    CHECK(m.read(0x6000057c,4,value,false) && value==0x1000);
    const unsigned trims[2][2]={{270,256},{250,256}};
    for(unsigned bank=0;bank<2;++bank)for(unsigned index=0;index<2;++index)
        CHECK(call_esp8266_phy(m,0x4000747c,0,0,0,4+bank,1+index,trims[bank][index]));
    const u64 before=m.elapsed_us();
    CHECK(call_esp8266_phy(m,0x40006430,0,0,0,1,19) && m.cpu().reg(2)==1);
    CHECK(m.elapsed_us()>before);
    CHECK(m.read(0x6000057c,4,value,false) && (value&0x80000003u)==0x80000003u);
    CHECK(m.read(0x600005dc,4,value,false) && value==10*20*64);
    CHECK(m.read(0x600005e0,4,value,false) && value==u32(-3*20*64));
    CHECK(call_esp8266_phy(m,0x40006400,0,0) && m.cpu().reg(2)==0x80001000u);
    CHECK(m.read(0x6000057c,4,value,false) && value==0x1000);
    CHECK(m.write(0x3fff9008,4,0xdeadbeef));
    CHECK(call_esp8266_phy(m,0x4000615c,0,0,0,1,19,0x3fff9000));
    CHECK(m.cpu().reg(2)==0x80001000u);
    CHECK(m.read(0x3fff9000,4,value,false) && value==10);
    CHECK(m.read(0x3fff9004,4,value,false) && value==u32(-3));
    CHECK(m.read(0x3fff9008,4,value,false) && value==0xdeadbeef);

    /* A replaced START callback redirects the table; STOP must reload it.
     * Non-divisible signed results also check arithmetic shift followed
     * by signed truncation, independent of the modeled analog inputs. */
    IqResultSamples samples;const Bytes callbacks=masked_i2c_recording_callbacks();
    CHECK(samples.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
    for(unsigned i=0;i<callbacks.size();++i)CHECK(samples.write(0x40100100+i,1,u8(callbacks[i])));
    CHECK(samples.write(esp8266_rom_phy::POINTER,4,0x3fff8000));
    CHECK(samples.write(0x3fff8000+52,4,0x40100114));
    CHECK(samples.write(0x3fff8200+48,4,0x4010012f));
    CHECK(call_esp8266_phy(samples,0x4000615c,0,0,0,7,19,0x3fffa000));
    CHECK(samples.cpu().reg(2)==85);
    CHECK(samples.read(0x3fff9000,4,value,false) && value==2);
    CHECK(samples.read(0x3fff9010,4,value,false) && value==7);
    CHECK(samples.read(0x3fff9014,4,value,false) && value==19);
    CHECK(samples.read(0x3fffa000,4,value,false) && value==12);
    CHECK(samples.read(0x3fffa004,4,value,false) && value==u32(-6));
    CHECK(samples.write(esp8266_rom_phy::POINTER,4,0x3fff8000));
    samples.cpu().set_reg(0,0x40100000);samples.cpu().set_reg(1,0x3ffff000);
    samples.cpu().set_reg(2,1);samples.cpu().set_reg(3,0xffffffffu);
    samples.cpu().set_reg(4,0x3fffa000);samples.cpu().set_pc(0x4000615c);
    XtensaResult result=XTENSA_OK;unsigned steps=0;
    while(result==XTENSA_OK && ++steps<1024)result=samples.step();
    CHECK(result==XTENSA_MEMORY_FAULT && samples.diagnostic().find("divide by zero")!=std::string::npos);

    const u32 entries[]={0x4000615c,0x40006400,0x40006430};
    for(unsigned i=0;i<3;++i)for(unsigned hybrid=0;hybrid<2;++hybrid) {
        CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
        RomSegment rom;rom.address=rom.physical_address=entries[i];rom.executable=true;
        rom.data=H("4c d2 0d f0");CHECK(m.load_rom(std::vector<RomSegment>(1,rom)));m.set_rom_hle(hybrid!=0);
        CHECK(call_esp8266_phy(m,entries[i],0,0) && m.cpu().reg(2)==77 && !m.rom_calls());
        CHECK(!m.read(esp8266_rom_phy::DC_IQ_EST,4,value,true));
    }
    return true;
}

bool esp8266_rom_dc_calibration()
{
    EspMachine m(esp::CHIP_ESP8266);u32 value=0;
    /* Self-authored call0 callbacks: PBUS reads DATA[b-1], writes log
     * (bank,index,value,callback-tag); measurement copies two signed words
     * and optionally replaces the PHY table for subsequent operations. */
    const Bytes callback=H(
        "28 90 ff 3f fc 8f ff 3f 41 fe ff c0 20 00 28 04 1b 22 c0 20 00 29 04 21 fb ff "
        "20 33 a0 c0 20 00 28 03 0d f0 20 90 ff 3f 40 90 ff 3f 61 fe ff 71 fe ff c0 20 "
        "00 58 06 c0 55 11 7a 55 c0 20 00 29 05 c0 20 00 39 15 22 a0 aa c0 20 00 49 25 "
        "22 d2 0a c0 20 00 29 35 c0 20 00 28 06 1b 22 c0 20 00 29 06 0d f0 61 f0 ff "
        "71 f0 ff c0 20 00 58 06 c0 55 11 7a 55 c0 20 00 29 05 c0 20 00 39 15 22 a0 bb "
        "c0 20 00 49 25 22 d2 0b c0 20 00 29 35 c0 20 00 28 06 1b 22 c0 20 00 29 06 "
        "0d f0 2c 90 ff 3f 30 90 ff 3f 24 90 ff 3f 08 90 ff 3f 0c 90 ff 3f 10 90 ff 3f "
        "30 c7 ff 3f 00 82 ff 3f 51 f8 ff c0 20 00 29 05 21 f7 ff c0 20 00 39 02 31 f6 "
        "ff c0 20 00 28 03 1b 22 c0 20 00 29 03 21 f3 ff c0 20 00 28 02 29 04 21 f1 ff "
        "c0 20 00 28 02 29 14 21 f0 ff c0 20 00 28 02 8c 92 21 ee ff 31 ef ff c0 20 00 "
        "39 02 0d f0 00 00");
    /* gain, fine, I, Q, patched LUT, measurements, final four DAC values.
     * The constant nonzero cases exercise the native twelve-try boundary;
     * outputs retain the DAC written before the final unsuccessful update. */
    const int cases[][10]={
        {0,0,0,0,0,2,256,256,256,256},
        {0,0,10,-10,0,24,168,350,119,394},
        {0,1,10,-10,0,24,185,333,119,394},
        {0,0,10,-10,64,24,201,311,119,394},
        {0,0,10000,-10000,0,24,0,512,0,512},
        {0,0,0,2,0,2,256,256,256,256},
        {0x1c,0,3,-3,0,13,256,256,251,267}
    };
    for(unsigned n=0;n<sizeof(cases)/sizeof(cases[0]);++n) {
        const int *args=cases[n];
        CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
        CHECK(m.read(esp8266_rom_phy::DCO_TABLE,1,value,false) && value==105);
        for(unsigned i=0;i<callback.size();++i)CHECK(m.write(0x40100100+i,1,u8(callback[i])));
        CHECK(m.write(esp8266_rom_phy::POINTER,4,0x3fff8000));
        for(unsigned table=0;table<2;++table) {
            const u32 base=0x3fff8000+table*0x200;
            CHECK(m.write(base,4,0x400060c0));
            CHECK(m.write(base+16,4,0x401001bc));
            CHECK(m.write(base+172,4,table?0x40100164:0x4010012c));
            CHECK(m.write(base+176,4,0x40100108));
        }
        CHECK(m.write(0x3fff9000,4,args[0]));CHECK(m.write(0x3fff9004,4,args[1]<<3));
        CHECK(m.write(0x3fff9008,4,args[2]));CHECK(m.write(0x3fff900c,4,args[3]));
        CHECK(m.write(0x3fff9010,4,1));
        CHECK(m.write(0x3fffa000,4,0xdeadbeef));CHECK(m.write(0x3fffa004,4,0xdeadbeef));
        CHECK(m.write(0x3fffa008,4,0xdeadbeef));
        if(args[4])CHECK(m.write(esp8266_rom_phy::DCO_TABLE,1,args[4]));
        m.cpu().set_reg(0,0x40100000);m.cpu().set_reg(1,0x3ffff000);
        m.cpu().set_reg(2,4000);m.cpu().set_reg(3,0x3fffa000);m.cpu().set_reg(4,10);
        m.cpu().set_reg(5,0);m.cpu().set_reg(6,0);
        for(unsigned i=12;i<16;++i)m.cpu().set_reg(i,0x12340000+i);
        m.cpu().set_pc(0x40007bf0);XtensaResult result=XTENSA_OK;unsigned steps=0;
        while(m.cpu().pc()!=0x40100000 && result==XTENSA_OK && ++steps<50000)result=m.step();
        if(result!=XTENSA_OK || m.cpu().pc()!=0x40100000 || m.cpu().reg(2)!=128)
            fprintf(stderr,"DCO case%u result%u PC=%08x a2=%08x steps=%u: %s\n",
                    n,unsigned(result),m.cpu().pc(),m.cpu().reg(2),steps,m.diagnostic().c_str());
        CHECK(result==XTENSA_OK && m.cpu().pc()==0x40100000 && m.cpu().reg(2)==128);
        CHECK(m.cpu().reg(1)==0x3ffff000 && m.cpu().reg(0)==0x40100000);
        for(unsigned i=12;i<16;++i)CHECK(m.cpu().reg(i)==0x12340000+i);
        CHECK(m.read(0x3fff9024,4,value,false) && value==unsigned(args[5]));
        const unsigned force_count=2+2*args[5];
        CHECK(m.read(0x3fff9020,4,value,false) && value==force_count);
        CHECK(m.read(0x3fff9028,4,value,false) && value==2);
        CHECK(m.read(0x3fff902c,4,value,false) && value==1);
        CHECK(m.read(0x3fff9030,4,value,false) && value==4000);
        CHECK(m.elapsed_us()>=unsigned(args[5])*10);
        for(unsigned i=0;i<4;++i)
            CHECK(m.read(0x3fffa000+i*2,2,value,false) && value==unsigned(args[6+i]));
        CHECK(m.read(0x3fffa008,4,value,false) && value==0xdeadbeef);
        for(unsigned i=0;i<force_count;++i) {
            CHECK(m.read(0x3fff9040+i*16,4,value,false) && value==4+i%2);
            CHECK(m.read(0x3fff904c+i*16,4,value,false) && value==(i<4?0xaaau:0xbbbu));
            if(i<2) {
                CHECK(m.read(0x3fff9044+i*16,4,value,false) && value==2);
                CHECK(m.read(0x3fff9048+i*16,4,value,false) && value==256);
            }
        }
        CHECK(m.uart().empty());
        if(n==0) {
            /* eprintf is the ROM's SDIO-host debug buffer, not UART printf.
             * Preserve that native call and the explicit unsupported stop;
             * enabling diagnostics must never silently redirect to UART. */
            m.cpu().set_reg(0,0x40100000);m.cpu().set_reg(1,0x3ffff000);
            m.cpu().set_reg(2,4000);m.cpu().set_reg(3,0x3fffa000);m.cpu().set_reg(4,10);
            m.cpu().set_reg(5,1);m.cpu().set_reg(6,1);m.cpu().set_pc(0x40007bf0);
            result=XTENSA_OK;steps=0;
            while(result==XTENSA_OK && ++steps<1000)result=m.step();
            CHECK(result==XTENSA_EXCEPTION && m.cpu().pc()==0x40001d14);
            CHECK(m.diagnostic().find("unsupported ESP8266 ROM service")!=std::string::npos);
            CHECK(m.cpu().reg(2)==0x3fffd920 && m.cpu().reg(3)==512 && m.cpu().reg(4)==512);
            CHECK(m.uart().empty());
        }
    }
    RomSegment rom;rom.address=rom.physical_address=0x40007bf0;rom.executable=true;
    rom.data=H("4c d2 0d f0");const std::vector<RomSegment> segments(1,rom);
    for(unsigned hybrid=0;hybrid<2;++hybrid) {
        CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
        CHECK(m.load_rom(segments));m.set_rom_hle(hybrid!=0);
        CHECK(call_esp8266_phy(m,0x40007bf0,0,0) && m.cpu().reg(2)==77 && !m.rom_calls());
        CHECK(!m.read(esp8266_rom_phy::PBUS_DCO_SA2,4,value,true));
    }
    return true;
}

bool esp8266_rom_linear_power()
{
    EspMachine m(esp::CHIP_ESP8266);u32 value=0;
    const Bytes callback=H(
        "00 90 ff 3f 30 c7 ff 3f 00 82 ff 3f 0c 08 46 00 00 0c 88 41 fb ff 4a 88 52 18 00 "
        "52 52 00 52 18 01 52 53 00 58 14 1b 55 59 14 41 f6 ff 51 f6 ff 59 04 0d f0");
    const int cases[][7]={
        {0,0,120,3,90,2,0},{1,0,120,3,90,2,40},{2,2,120,3,90,2,340},
        {2,0,-7,2,10,-3,-6},{2,1,7,0,9,0,32},{2,10,32767,1,32767,1,-2048},
        {2,32,100,2,60,3,70},{1,16,-32768,-1,0,0,0},{255,0,1,1,1,1,255}
    };
    for(unsigned n=0;n<sizeof(cases)/sizeof(cases[0])+1;++n) {
        const bool infinite=n==sizeof(cases)/sizeof(cases[0]);
        const int *args=cases[infinite?n-1:n];
        CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
        for(unsigned i=0;i<callback.size();++i)CHECK(m.write(0x40100100+i,1,u8(callback[i])));
        CHECK(m.write(esp8266_rom_phy::POINTER,4,0x3fff8000));
        CHECK(m.write(0x3fff8000+36,4,0x4010010c));CHECK(m.write(0x3fff8200+36,4,0x40100111));
        CHECK(m.write(0x3fff9000,4,u16(args[2])|(u32(u16(args[3]))<<16)));
        CHECK(m.write(0x3fff9008,4,u16(args[4])|(u32(u16(args[5]))<<16)));
        m.cpu().set_reg(0,0x40100000);m.cpu().set_reg(1,0x3ffff000);
        m.cpu().set_reg(2,infinite?256:u32(args[0]));m.cpu().set_reg(3,args[1]);
        for(unsigned i=12;i<16;++i)m.cpu().set_reg(i,0x12340000+i);
        m.cpu().set_pc(0x40006a1c);
        if(infinite) {
            /* Native counter is uint8 while its termination comparison
             * uses the full argument. Preserve that loop for invalid256. */
            CHECK(m.run(20000)==XTENSA_OK && m.cpu().pc()!=0x40100000);
            CHECK(m.read(0x3fff9004,4,value,false) && value>255);
            continue;
        }
        XtensaResult result=XTENSA_OK;unsigned steps=0;
        while(m.cpu().pc()!=0x40100000 && result==XTENSA_OK && ++steps<20000)result=m.step();
        CHECK(result==XTENSA_OK && m.cpu().pc()==0x40100000 && m.cpu().reg(2)==u32(args[6]));
        CHECK(m.cpu().reg(1)==0x3ffff000 && m.rom_calls()==1+unsigned(args[0]));
        for(unsigned i=12;i<16;++i)CHECK(m.cpu().reg(i)==0x12340000+i);
        CHECK(m.read(0x3fff9004,4,value,false) && value==unsigned(args[0]));
    }
    return true;
}

bool esp8266_rom_exception_handlers()
{
    EspMachine m(esp::CHIP_ESP8266);u32 value=0;
    CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
    for(unsigned cause=0;cause<64;++cause) {
        const u32 dispatch=cause==1?0x4000dbe4u:cause==4?0x4000048cu:
            cause==5?0x4000dbe0u:(cause>=12 && cause<=15)?0x40000590u:0x4000dc44u;
        CHECK(m.read(0x3fffc000+cause*4,4,value,false) && value==dispatch);
        CHECK(m.read(0x3fffc100+cause*4,4,value,false) && value==0x4000dbf8);
    }
    const u32 causes[]={0,4,9,63};
    const u32 handlers[]={0x40100100,0x40100200,0,0x4000dbf8,0x40100300};
    const u32 previous[]={0,0x40100100,0x40100200,0,0};
    for(unsigned c=0;c<4;++c)for(unsigned h=0;h<5;++h) {
        m.cpu().set_reg(0,0x40100000);m.cpu().set_reg(1,0x3ffff000);
        m.cpu().set_reg(2,causes[c]);m.cpu().set_reg(3,handlers[h]);m.cpu().set_pc(0x40000454);
        CHECK(m.step()==XTENSA_OK && m.cpu().pc()==0x40100000);
        CHECK(m.cpu().reg(2)==previous[h] && m.cpu().reg(1)==0x3ffff000);
        const bool custom=handlers[h] && handlers[h]!=0x4000dbf8;
        CHECK(m.read(0x3fffc000+causes[c]*4,4,value,false) && value==(custom?0x40000598u:0x4000dc44u));
        CHECK(m.read(0x3fffc100+causes[c]*4,4,value,false) && value==(handlers[h]?handlers[h]:0x4000dbf8u));
        CHECK(m.read(0x3fffc104,4,value,false) && value==0x4000dbf8);
    }
    const u32 invalid[]={64,0xffffffffu};
    CHECK(m.write(0x3fffc200,4,0x12345678));
    for(unsigned i=0;i<2;++i) {
        m.cpu().set_reg(2,invalid[i]);m.cpu().set_reg(3,0x40100300);m.cpu().set_pc(0x40000454);
        CHECK(m.step()==XTENSA_OK && m.cpu().reg(2)==0);
        CHECK(m.read(0x3fffc200,4,value,false) && value==0x12345678);
        CHECK(m.read(0x3fffc100,4,value,false) && value==0x40100300);
    }
    RomSegment rom;rom.address=rom.physical_address=0x40000454;rom.executable=true;
    rom.data=H("4c d2 0d f0");const std::vector<RomSegment> segments(1,rom);
    for(unsigned hybrid=0;hybrid<2;++hybrid) {
        CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
        CHECK(m.load_rom(segments));m.set_rom_hle(hybrid!=0);
        m.cpu().set_reg(0,0x40100000);m.cpu().set_reg(2,9);m.cpu().set_reg(3,0x40100300);
        m.cpu().set_pc(0x40000454);
        CHECK(m.step()==XTENSA_OK && m.step()==XTENSA_OK && m.cpu().reg(2)==77 && !m.rom_calls());
        CHECK(m.read(0x3fffc124,4,value,false) && value==0x4000dbf8);
    }
    return true;
}

bool esp8266_rom_power_detector()
{
    EspMachine m(esp::CHIP_ESP8266);u32 value=0;
    const u32 args[]={0,1,2,0xffffffffu};
    for(unsigned n=0;n<4;++n) {
        CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
        const u32 control=args[n]==1?0x40:0x41;
        CHECK(m.write(0x60000d50,4,control));
        CHECK(m.write(0x60000d5c,4,0xaaa55555));
        CHECK(call_esp8266_phy(m,0x400061b8,0,0,0,args[n]));
        CHECK(m.cpu().reg(2)==0x60000a00 && m.rom_calls()==8);
        CHECK(m.read(0x60000d5c,4,value,false) && value==(0xaaa55555u&~0x00a00000u));
        CHECK(m.read(0x60000d50,4,value,false) && value==(args[n]==0?0x40u:0x41u));
        CHECK(m.read(0x60000710,4,value,false) && (value&0x02000000));
    }
    /* Patched SAR initialization must run with the original argument,
     * without being silently replaced by a host-side fixed sequence. */
    CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
    const Bytes callback=H("00 90 ff 3f 81 ff ff 29 08 4c d2 0d f0");
    for(unsigned i=0;i<callback.size();++i)CHECK(m.write(0x40100200+i,1,u8(callback[i])));
    CHECK(m.write(esp8266_rom_phy::TABLE+76,4,0x40100204));
    CHECK(m.write(0x60000d5c,4,0x00a01234));
    CHECK(call_esp8266_phy(m,0x400061b8,0,0,0,1));
    CHECK(m.rom_calls()==1 && m.read(0x3fff9000,4,value,false) && value==1);
    CHECK(m.read(0x60000d5c,4,value,false) && value==0x1234);
    CHECK(m.read(0x60000710,4,value,false) && !(value&0x02000000));
    RomSegment rom;rom.address=rom.physical_address=0x400061b8;rom.executable=true;
    rom.data=H("4c d2 0d f0");const std::vector<RomSegment> segments(1,rom);
    for(unsigned hybrid=0;hybrid<2;++hybrid) {
        CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
        CHECK(m.load_rom(segments));m.set_rom_hle(hybrid!=0);
        CHECK(call_esp8266_phy(m,0x400061b8,0,0) && m.cpu().reg(2)==77 && m.rom_calls()==0);
        CHECK(!m.read(esp8266_rom_phy::EN_PWDET,1,value,true));
    }
    return true;
}

bool rom_memory_and_printf()
{
    const esp::Chip chips[]={esp::CHIP_ESP8266,esp::CHIP_ESP32};
    const u32 copies[]={0x400018b4u,0x4000c2c8u};
    const u32 prints[]={0x400024ccu,0x40007d54u};
    for(unsigned i=0;i<2;++i) {
        EspMachine m(chips[i]);CHECK(m.load(Bytes(0x100000,'\xff'),image_for(chips[i]),false));
        u32 pc=m.cpu().pc(),dst=0x3ffff000,src=0x3ffff100,value;
        CHECK(m.write(src,4,0x64636261));
        m.cpu().set_reg(0,pc);m.cpu().set_reg(2,dst);m.cpu().set_reg(3,src);m.cpu().set_reg(4,4);
        m.cpu().set_pc(copies[i]);
        CHECK(m.step()==XTENSA_OK && m.cpu().pc()==pc && m.cpu().reg(2)==dst);
        CHECK(m.instructions()==1 && m.rom_calls()==1);
        CHECK(m.read(dst,4,value,false) && value==0x64636261);
        const char format[]="test %08x %d %%\n";
        for(unsigned n=0;n<sizeof(format);++n) CHECK(m.write(src+n,1,(u8)format[n]));
        m.cpu().set_reg(0,pc);m.cpu().set_reg(2,src);m.cpu().set_reg(3,0x123a);m.cpu().set_reg(4,(u32)-7);
        m.cpu().set_pc(prints[i]);
        CHECK(m.step()==XTENSA_OK);
        CHECK(m.uart()=="test 0000123a -7 %\n");
        CHECK(m.cpu().reg(2)==m.uart().size());
    }
    return true;
}

bool call_esp8266_rom(EspMachine &m,u32 entry,u32 a=0,u32 b=0,u32 c=0)
{
    m.cpu().set_reg(0,0x40100000);m.cpu().set_reg(2,a);m.cpu().set_reg(3,b);m.cpu().set_reg(4,c);
    m.cpu().set_pc(entry);
    return m.step()==XTENSA_OK && m.cpu().pc()==0x40100000;
}

/* Small ROM services NONOS firmware calls as it starts. */
bool esp8266_rom_helpers()
{
    EspMachine m(esp::CHIP_ESP8266);CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
    /* roundup2(x, power of two), as Sonoff's NONOS 2.2 firmware calls it
     * while its Wi-Fi starts. */
    CHECK(call_esp8266_rom(m,0x400031b4,13,8) && m.cpu().reg(2)==16);
    CHECK(call_esp8266_rom(m,0x400031b4,16,8) && m.cpu().reg(2)==16);
    /* uart_buff_switch, which Arduino's core calls as Serial starts, and
     * ets_uart_putc1, which its crash report prints through: cooked, as
     * the ROM prints, returning the character. */
    CHECK(call_esp8266_rom(m,0x400038a4,0));
    const char text[]="ab\r\nc";
    for(unsigned i=0;text[i];++i)CHECK(call_esp8266_rom(m,0x40001dcc,(u8)text[i]) && m.cpu().reg(2)==(u8)text[i]);
    CHECK(m.uart()=="ab\r\nc");
    /* The digit tables the ROM fills at reset, which NONOS's vsnprintf reads. */
    u32 digit;
    CHECK(m.read(0x3fffd848+7,1,digit,false) && digit=='7');
    CHECK(m.read(0x3fffd848+15,1,digit,false) && digit=='f');
    CHECK(m.read(0x3fffd85c+10,1,digit,false) && digit=='A');
    return true;
}

bool flash_and_unknown_service()
{
    Bytes flash(0x100000,'\xff');flash.replace(0x1234,4,"test");
    EspMachine m(esp::CHIP_ESP8266);CHECK(m.load(flash,image_for(esp::CHIP_ESP8266),false));
    u32 value;CHECK(m.read(0x40201234,4,value,true) && value==0x74736574);
    CHECK(!m.write(0x40201234,4,0));
    m.cpu().set_reg(0,0x40100000);m.cpu().set_reg(2,0x1234);m.cpu().set_reg(3,0x3ffff000);m.cpu().set_reg(4,4);
    m.cpu().set_pc(0x40004b1c);CHECK(m.step()==XTENSA_OK);
    CHECK(m.read(0x3ffff000,4,value,false) && value==0x74736574);
    CHECK(m.write(0x3ffff104,4,0x100000));
    m.cpu().set_reg(0,0x40100000);m.cpu().set_reg(2,0x3ffff100);
    m.cpu().set_reg(3,0x1234);m.cpu().set_reg(4,0x3ffff010);m.cpu().set_reg(5,4);
    m.cpu().set_pc(0x400042ac);CHECK(m.step()==XTENSA_OK && m.cpu().reg(2)==0);
    CHECK(m.read(0x3ffff010,4,value,false) && value==0x74736574);
    CHECK(m.write(0x3ffff104,4,0x1237));
    m.cpu().set_reg(0,0x40100000);m.cpu().set_reg(2,0x3ffff100);
    m.cpu().set_reg(3,0x1234);m.cpu().set_reg(4,0x3ffff010);m.cpu().set_reg(5,4);
    m.cpu().set_pc(0x400042ac);CHECK(m.step()==XTENSA_OK && m.cpu().reg(2)==1);
    m.cpu().set_pc(0x40001234);CHECK(m.step()==XTENSA_EXCEPTION);
    CHECK(m.diagnostic().find("unsupported ESP8266 ROM service")!=std::string::npos);
    CHECK(m.step()==XTENSA_EXCEPTION);
    CHECK(m.uart().empty());
    return true;
}

bool mapped_image_and_rejection()
{
    EspMachine m(esp::CHIP_ESP32);esp::FlashImage layout=image_for(esp::CHIP_ESP32);
    esp::Segment s;s.address=0x3f400020;s.file_offset=0x20;s.data="hello";s.mapped=true;
    layout.images[0].segments.push_back(s);
    Bytes flash(0x100000,'\xff');flash.replace(s.file_offset,s.data.size(),s.data);
    CHECK(m.load(flash,layout,false));u32 value;
    CHECK(m.read(0x3f400020,4,value,false) && value==0x6c6c6568);
    CHECK(!m.read(0x3f400020,3,value,true));
    CHECK(!m.write(0x3f400020,1,0));
    s.address=0x12340000;s.mapped=false;
    layout.images[0].segments.push_back(s);std::string error;
    CHECK(!m.load(Bytes(),layout,false,&error) && !error.empty());
    CHECK(!m.load(Bytes(),image_for(esp::CHIP_ESP8266),false,&error));
    return true;
}

bool printf_callback_and_stack_arguments()
{
    /* The callback changes every character before writing UART. This proves
     * printf invokes guest code, instead of inferring output from a pointer. */
    const Bytes callback("\x22\xc2\x01\x22\x63\x00\x0d\xf0",8); // addi a2,1; s32i a2,a3,0; ret.n
    EspMachine m(esp::CHIP_ESP8266);
    CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266,callback),false));
    m.cpu().set_reg(0,0x40100020);m.cpu().set_reg(2,0x40100000);m.cpu().set_pc(0x4000242c);
    CHECK(m.step()==XTENSA_OK && m.cpu().pc()==0x40100020);
    CHECK(m.write(0x3ffff000,4,0x00434241));
    m.cpu().set_reg(0,0x40100020);m.cpu().set_reg(2,0x3ffff000);m.cpu().set_reg(3,0x60000000);
    m.cpu().set_pc(0x400024cc);
    CHECK(m.step()==XTENSA_OK && m.uart().empty());
    unsigned steps=0;
    while(m.cpu().pc()!=0x40100020 && steps++<32) CHECK(m.step()==XTENSA_OK);
    CHECK(steps<32 && m.cpu().reg(2)==3 && m.uart()=="BCD");
    CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
    const char format[]="%u %u %u %u %u %u %u";
    for(unsigned n=0;n<sizeof(format);++n) CHECK(m.write(0x3ffff000+n,1,format[n]));
    m.cpu().set_reg(0,0x40100000);m.cpu().set_reg(2,0x3ffff000);
    for(unsigned n=1;n<6;++n) m.cpu().set_reg(2+n,n);
    CHECK(m.write(m.cpu().reg(1),4,6));CHECK(m.write(m.cpu().reg(1)+4,4,7));
    m.cpu().set_pc(0x400024cc);CHECK(m.step()==XTENSA_OK);
    CHECK(m.uart()=="1 2 3 4 5 6 7");
    return true;
}

bool banked_flash_and_frequency()
{
    Bytes flash(0x200000,'\xff');flash[0]='A';flash[0x80000]='B';flash[0x100000]='C';
    EspMachine m(esp::CHIP_ESP8266);u32 value;
    CHECK(m.load(flash,image_for(esp::CHIP_ESP8266),false));
    CHECK(m.read(0x3fffc714,4,value,false) && value==0x3fffc718);
    CHECK(m.read(0x3fffc718,4,value,false) && value==0x1540ef);
    CHECK(m.read(0x40200000,1,value,false) && value=='A');
    m.cpu().set_reg(0,0x40100000);m.cpu().set_reg(2,1);m.cpu().set_reg(3,0);m.cpu().set_pc(0x40004678);
    CHECK(m.step()==XTENSA_OK);
    CHECK(m.read(0x40200000,1,value,false) && value=='B');
    m.cpu().set_reg(0,0x40100000);m.cpu().set_reg(2,0);m.cpu().set_reg(3,1);m.cpu().set_pc(0x40004678);
    CHECK(m.step()==XTENSA_OK);
    CHECK(m.read(0x40200000,1,value,false) && value=='C');
    m.cpu().set_reg(0,0x40100000);m.cpu().set_pc(0x400047f0);CHECK(m.step()==XTENSA_OK);
    CHECK(!m.read(0x40200000,1,value,false));
    /* ROM delay advances cycles, and a frequency change preserves elapsed
     * wall time rather than rescaling all previously executed instructions. */
    m.cpu().set_reg(0,0x40100000);m.cpu().set_reg(2,123);m.cpu().set_pc(0x40002ecc);
    CHECK(m.step()==XTENSA_OK && m.elapsed_us()==123);
    CHECK(m.write(0x3ff00014,4,1) && m.elapsed_us()==123);
    m.cpu().set_reg(0,0x40100000);m.cpu().set_reg(2,10);m.cpu().set_pc(0x40002ecc);
    CHECK(m.step()==XTENSA_OK && m.elapsed_us()==133);
    CHECK(m.cpu().special(234)==123*80+10*160);
    CHECK(m.write(0x3ff0000c,4,0x10001));
    CHECK(m.read(0x3ff0000c,4,value,false) && (value&0x303)==3);
    CHECK(!m.read(0x40200000,1,value,false));
    CHECK(m.write(0x3ff0000c,4,0x10100));
    CHECK(m.read(0x3ff0000c,4,value,false) && (value&0x303)==0x100);
    CHECK(m.read(0x40200000,1,value,false) && value=='C');
    CHECK(m.write(0x3ff0000c,4,0x2000100));
    CHECK(m.read(0x40200000,1,value,false) && value=='B');
    return true;
}

bool rtc_alarm_sequence()
{
    EspMachine m(esp::CHIP_ESP8266);u32 value;
    CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
    CHECK(m.write(0x60000704,4,150)); // 1ms in the deterministic RC clock model
    CHECK(m.write(0x60000708,4,1u<<20));
    CHECK(m.read(0x60000728,4,value,false) && value==0);
    m.cpu().set_reg(0,0x40100000);m.cpu().set_reg(2,999);m.cpu().set_pc(0x40002ecc);
    CHECK(m.step()==XTENSA_OK);
    CHECK(m.read(0x60000728,4,value,false) && value==0);
    m.cpu().set_reg(0,0x40100000);m.cpu().set_reg(2,1);m.cpu().set_pc(0x40002ecc);
    CHECK(m.step()==XTENSA_OK);
    CHECK(m.read(0x60000728,4,value,false) && value==1);
    CHECK(m.read(0x6000071c,4,value,false) && value==150);
    CHECK(m.read(0x60000708,4,value,false) && !(value&(1u<<20)));
    CHECK(m.write(0x60000724,4,1));
    CHECK(m.read(0x60000728,4,value,false) && value==0);
    CHECK(m.write(0x6000036c,4,150));
    CHECK(m.write(0x6000036c,4,0x80000096u));
    CHECK(m.read(0x60000370,4,value,false) && value==0);
    m.cpu().set_reg(0,0x40100000);m.cpu().set_reg(2,1000);m.cpu().set_pc(0x40002ecc);
    CHECK(m.step()==XTENSA_OK);
    CHECK(m.read(0x60000370,4,value,false) && value==0x80006590u);
    CHECK(m.xtal_frequency()==26 && !m.set_xtal_frequency(25));
    CHECK(m.set_xtal_frequency(40));
    CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
    CHECK(m.xtal_frequency()==40);
    CHECK(m.write(0x6000036c,4,0x80000096u));
    m.cpu().set_reg(0,0x40100000);m.cpu().set_reg(2,1000);m.cpu().set_pc(0x40002ecc);
    CHECK(m.step()==XTENSA_OK);
    CHECK(m.read(0x60000370,4,value,false) && value==0x80009c40u);
    CHECK(m.set_xtal_frequency(24));
    EspMachine n(esp::CHIP_ESP32);
    CHECK(n.xtal_frequency()==40 && n.set_xtal_frequency(26));
    CHECK(!n.set_xtal_frequency(24));
    return true;
}

bool gpio_registers()
{
    EspMachine m(esp::CHIP_ESP8266);u32 value;
    CHECK(m.set_gpio_input(3,1));
    CHECK(m.read(0x60000318,4,value,false) && value==8);
    CHECK(m.set_gpio_input(3,0));
    CHECK(m.read(0x60000318,4,value,false) && value==0);
    CHECK(m.set_gpio_input(16,1));
    CHECK(m.read(0x6000078c,4,value,false) && value==1);
    CHECK(m.set_gpio_input(16,-1));
    CHECK(m.read(0x6000078c,4,value,false) && value==0);
    CHECK(m.write(0x60000304,4,7));
    CHECK(m.write(0x60000308,4,2));
    CHECK(m.read(0x60000300,4,value,false) && value==5);
    CHECK(m.read(0x60000d48,4,value,false) && value==0);
    CHECK(m.write(0x60000d48,4,1));
    CHECK(m.read(0x60000d48,4,value,false) && value==1);
    CHECK(m.write(0x60000d48,4,0));
    CHECK(m.write(0x60000d48,4,2));
    CHECK(!m.write(0x60000d48,4,4));
    CHECK(!m.read(0x60000d44,4,value,false));
    CHECK(m.read(0x3ff00058,4,value,false) && (value&0x9000)==0x9000);
    CHECK(!m.write(0x3ff00058,4,0));
    CHECK(m.read(0x3ff00050,4,value,false) && value==0x01000000);
    CHECK(!m.read(0x60009d74,4,value,false));
    CHECK(m.write(0x60009d74,4,0xeab4d027));
    CHECK(m.read(0x60009d74,4,value,false) && value==0xeab4d027);
    CHECK(!m.write(0x60009d78,4,0));
    CHECK(m.read(0x60009800,4,value,false) && value==0);
    CHECK(!m.write(0x60009800,4,0xffffffff));
    CHECK(m.write(0x60000800,4,0x100));
    CHECK(m.read(0x60000800,4,value,false) && value==0x100);
    CHECK(m.write(0x60000834,4,0x80));
    CHECK(m.read(0x60000834,4,value,false) && value==0x80);
    CHECK(!m.read(0x60000844,4,value,false));
    CHECK(m.write(0x60000224,4,0x700000ff));
    CHECK(!m.write(0x60000200,4,1u<<18));
    CHECK(m.diagnostic().find("SPI")!=std::string::npos && m.diagnostic().find("0x60000200")!=std::string::npos);
    CHECK(m.diagnostic().find("write=0x00040000")!=std::string::npos);
    CHECK(m.write(0x60000d08,4,0x015a086a));
    CHECK(m.read(0x60000d08,4,value,false) && value==0x015a086a);
    CHECK(m.write(0x60000d08,4,0x0000086a));
    CHECK(m.read(0x60000d08,4,value,false) && value==0x005a086a);
    CHECK(!m.write(0x60000d08,4,0x0000096a));
    CHECK(m.diagnostic().find("block 0x6a register 0x09")!=std::string::npos);
    CHECK(m.write(0x60000d10,4,0x01880167));
    CHECK(m.write(0x60000d10,4,0x00000167));
    CHECK(m.read(0x60000d10,4,value,false) && value==0x00880167);
    CHECK(!m.write(0x60000d00,4,0x00000167));
    CHECK(!m.write(0x60000d20,4,0));
    CHECK(m.write(0x60000d10,4,0x00000467));
    CHECK(m.read(0x60000d10,4,value,false) && value==0x00000467);
    CHECK(m.write(0x60000d10,4,0x01930467)); // PLL divider plus I2S gate
    CHECK(m.write(0x60000d10,4,0x00000467));
    CHECK(m.read(0x60000d10,4,value,false) && value==0x00930467);
    CHECK(m.write(0x60000d00,4,0x00000f77));
    CHECK(m.read(0x60000d00,4,value,false) && value==0x00000f77);
    CHECK(!m.write(0x60000d00,4,0x00007f77));
    CHECK(m.write(0x60000d00,4,0x00001077));
    CHECK(m.read(0x60000d00,4,value,false) && value==0x00001077);
    CHECK(m.write(0x60000d08,4,0x0000046a));
    CHECK(m.read(0x60000d08,4,value,false) && value==0x0000046a);
    CHECK(m.write(0x60000d0c,4,0x00000168));
    CHECK(m.read(0x60000d0c,4,value,false) && value==0x00000168);
    CHECK(m.write(0x60000d04,4,0x00000261));
    CHECK(m.read(0x60000d04,4,value,false) && value==0x00000261);
    CHECK(m.write(0x60000d0c,4,0x00000166));
    CHECK(m.read(0x60000d0c,4,value,false) && value==0x00000166);
    CHECK(m.read(0x60009b00,4,value,false) && value==0);
    CHECK(m.write(0x60009b00,4,0x800000));
    CHECK(m.read(0x60009b00,4,value,false) && value==0x800000);
    CHECK(m.write(0x60009d60,4,0x01010101));
    CHECK(m.read(0x60009d60,4,value,false) && value==0x01010101);
    CHECK(!m.read(0x60009b04,4,value,false));
    CHECK(m.write(0x600005e8,4,0x800000));
    CHECK(m.read(0x600005e8,4,value,false) && value==0x800000);
    CHECK(!m.read(0x600005ec,4,value,false));
    CHECK(m.write(0x60000594,4,1));
    CHECK(m.write(0x60000594,4,1|2|(2<<2)|(0x181<<5)|(1<<14)));
    CHECK(m.read(0x600005a8,4,value,false) && ((value>>9)&0x1ff)==0x181);
    CHECK(m.read(0x600005a0,4,value,false) && !(value&0x80000000u));
    CHECK(m.write(0x60000594,4,1));
    CHECK(m.write(0x60000594,4,1|2|(3<<2)|(6<<5)|(2<<14)));
    CHECK(m.read(0x600005ac,4,value,false) && ((value>>18)&0x1ff)==6);
    CHECK(m.write(0x60000594,4,1));
    CHECK(!m.write(0x60000594,4,1|2));
    CHECK(!m.write(0x600005a8,4,0)); // readback bank cannot be overwritten directly
    CHECK(m.write(0x60000d04,4,0x00000062));
    CHECK(m.read(0x60000d04,4,value,false) && value==0x00000062);
    CHECK(m.write(0x60000d08,4,0x0000006c));
    CHECK(m.read(0x60000d08,4,value,false) && value==0x0000006c);
    CHECK(m.write(0x60000d08,4,0x0000016c));
    CHECK(m.read(0x60000d08,4,value,false) && value==0x0000016c);
    CHECK(m.write(0x60000d00,4,0x00001a77));
    CHECK(m.read(0x60000d00,4,value,false) && value==0x00001a77);
    CHECK(m.write(0x60000d00,4,0x00000464));
    CHECK(m.read(0x60000d00,4,value,false) && value==0x00000464);
    CHECK(m.write(0x60000d04,4,0x00000561));
    CHECK(m.read(0x60000d04,4,value,false) && value==0x00000561);
    CHECK(!m.write(0x60000d04,4,0x00000464));
    CHECK(m.write(0x60009a2c,4,1u<<19));
    CHECK(m.read(0x60009a2c,4,value,false) && value==(1u<<19));
    bool input,output,enabled;
    CHECK(m.gpio_state(0,input,output,enabled) && input && output && !enabled);
    CHECK(m.set_gpio_input(0,0));
    CHECK(m.gpio_state(0,input,output,enabled) && !input);
    CHECK(m.set_gpio_input(0,-1));
    CHECK(m.gpio_state(0,input,output,enabled) && input);
    CHECK(m.write(0x6000030c,4,1));CHECK(m.write(0x60000300,4,0));
    CHECK(m.gpio_state(0,input,output,enabled) && !input && !output && enabled);
    CHECK(m.write(0x60000724,4,0xffffffff));
    CHECK(m.read(0x60000720,4,value,false) && value==0);
    CHECK(m.read(0x60000724,4,value,false) && value==0);
    EspMachine n(esp::CHIP_ESP32);
    CHECK(n.set_gpio_input(39,1));
    CHECK(n.read(0x3ff44040,4,value,false) && value==128);
    CHECK(!n.set_gpio_input(40,1));
    CHECK(n.write(0x3ff44008,4,15));
    CHECK(n.write(0x3ff4400c,4,3));
    CHECK(n.read(0x3ff44004,4,value,false) && value==12);
    CHECK(n.read(0x3ff44038,4,value,false) && value==0x13);
    CHECK(n.set_gpio_input(39,-1));
    CHECK(n.read(0x3ff44040,4,value,false) && value==0);
    CHECK(n.write(0x3ff49044,4,0x100));
    CHECK(n.gpio_state(0,input,output,enabled) && input && !enabled);
    CHECK(n.set_gpio_input(0,0));
    CHECK(n.gpio_state(0,input,output,enabled) && !input);
    CHECK(n.set_gpio_input(0,-1));
    CHECK(n.gpio_state(0,input,output,enabled) && input);
    CHECK(!n.set_gpio_input(28,1));
    return true;
}

bool rom_uart_handoff()
{
    EspMachine m(esp::CHIP_ESP8266);u32 value;
    CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
    RomSegment rom;rom.address=rom.physical_address=0x40000000;
    rom.executable=true;rom.data=Bytes(0x10000,'\0');
    rom.data.replace(0x242c,7,H("31 21 fe 29 33 0d f0"));
    rom.data.replace(0x2438,3,H("21 ff ff"));
    wr32le(&rom.data[0x1cb0],0x3fffdd3c);
    wr32le(&rom.data[0x2434],0x40001dcc);
    std::vector<RomSegment> segments(1,rom);
    CHECK(m.load_rom(segments));
    CHECK(m.read(0x3fffdd48,4,value,false) && value==0x40001dcc);
    CHECK(m.cpu().pc()==0x40100000 && m.instructions()==0 && m.uart().empty());
    CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
    segments[0].data[0x242c]=0; // Unknown ROM revision cannot inherit guessed globals.
    CHECK(m.load_rom(segments));
    CHECK(m.read(0x3fffdd48,4,value,false) && value==0);
    return true;
}

bool rfpll_calibration()
{
    EspMachine m(esp::CHIP_ESP8266);u32 value;
    CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
    CHECK(m.write(0x60000d04,4,0x00000762));
    CHECK(m.read(0x60000d04,4,value,false) && value==0x00000762);
    // Releasing reset without the start edge cannot complete calibration.
    CHECK(m.write(0x60000d04,4,0x01480062));
    CHECK(m.write(0x60000d04,4,0x01080062));
    m.cpu().set_reg(0,0x40100000);m.cpu().set_reg(2,100);m.cpu().set_pc(0x40002ecc);
    CHECK(m.step()==XTENSA_OK);
    CHECK(m.write(0x60000d04,4,0x00000762));
    CHECK(m.read(0x60000d04,4,value,false) && value==0x00000762);
    // SDK restart sequence, then observations on each side of the deadline.
    CHECK(m.write(0x60000d00,4,0x015b0363)); // channel1, 26MHz XTAL
    CHECK(m.write(0x60000d00,4,0x01b10463));
    CHECK(m.write(0x60000d00,4,0x013b0563));
    CHECK(m.write(0x60000d04,4,0x01480062));
    CHECK(m.write(0x60000d04,4,0x01680062));
    CHECK(m.write(0x60000d04,4,0x01280062));
    m.cpu().set_reg(0,0x40100000);m.cpu().set_reg(2,19);m.cpu().set_pc(0x40002ecc);
    CHECK(m.step()==XTENSA_OK);
    CHECK(m.write(0x60000d04,4,0x00000762));
    CHECK(m.read(0x60000d04,4,value,false) && value==0x00000762);
    m.cpu().set_reg(0,0x40100000);m.cpu().set_reg(2,1);m.cpu().set_pc(0x40002ecc);
    CHECK(m.step()==XTENSA_OK);
    CHECK(m.write(0x60000d04,4,0x00000762));
    CHECK(m.read(0x60000d04,4,value,false) && value==0x00800762);
    CHECK(m.write(0x60000d04,4,0x00000562));
    CHECK(m.read(0x60000d04,4,value,false) && ((value>>16)&255)==134);
    CHECK(!m.write(0x60000d04,4,0x01000562));
    CHECK(!m.write(0x60000d04,4,0x01800762));
    CHECK(!m.write(0x60000d00,4,0x00000762)); // Different I2C host is independent.
    CHECK(m.write(0x60000d04,4,0x01680062)); // Reset clears the completion latch.
    CHECK(m.write(0x60000d04,4,0x00000762));
    CHECK(m.read(0x60000d04,4,value,false) && value==0x00000762);
    CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
    CHECK(m.write(0x60000d04,4,0x00000762));
    CHECK(m.read(0x60000d04,4,value,false) && value==0x00000762);
    return true;
}

bool rf_channel_and_noise()
{
    EspMachine a(esp::CHIP_ESP8266),b(esp::CHIP_ESP8266);u32 x,y,first=0;
    CHECK(a.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
    CHECK(b.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
    CHECK(a.write(0x60009b14,4,0xa9d26000)); // channel-dependent divider/control
    CHECK(a.read(0x60009b14,4,x,false) && x==0xa9d26000);
    CHECK(a.write(0x600098a0,4,0x12345678)); // programmable spur coefficients
    CHECK(a.write(0x600098d4,4,0x400));
    CHECK(a.read(0x600098a0,4,x,false) && x==0x12345678);
    CHECK(a.read(0x600098d4,4,x,false) && x==0x400);
    CHECK(a.write(0x60009b60,4,1));
    CHECK(a.read(0x60009b60,4,x,false) && x==1);
    CHECK(a.write(0x60009b60,4,0));
    CHECK(a.read(0x60009b60,4,x,false) && x==0);
    CHECK(a.write(0x60000d60,4,0x101));
    CHECK(a.read(0x60000d60,4,x,false) && x==0x101);
    CHECK(!a.read(0x60000d64,4,x,false));
    CHECK(a.write(0x6000059c,4,0x01800000));
    CHECK(a.read(0x6000059c,4,x,false) && x==0x01800000);
    CHECK(a.write(0x60000504,4,0x000bf007));
    CHECK(a.write(0x60000560,4,0x0008f013));
    CHECK(a.read(0x60000504,4,x,false) && x==0x000bf007);
    CHECK(a.read(0x60000560,4,x,false) && x==0x0008f013);
    CHECK(a.write(0x60000430,4,0x01234567));
    CHECK(a.read(0x60000430,4,x,false) && x==0x01234567);
    CHECK(a.write(0x600005b8,4,0x71040));
    CHECK(a.write(0x600005bc,4,0x60080));
    CHECK(a.write(0x600005c4,4,0x10040040));
    CHECK(a.read(0x600005b8,4,x,false) && x==0x71040);
    CHECK(a.read(0x600005bc,4,x,false) && x==0x60080);
    CHECK(a.read(0x600005c4,4,x,false) && x==0x10040040);
    CHECK(a.write(0x600005fc,4,0x01020304));
    CHECK(a.read(0x600005fc,4,x,false) && x==0x01020304);
    CHECK(a.write(0x60009860,4,0x010e0000));
    CHECK(a.write(0x6000983c,4,2));
    CHECK(a.read(0x60009860,4,x,false) && x==0x010e0000);
    CHECK(a.read(0x6000983c,4,x,false) && x==2);
    CHECK(a.write(0x60009b68,4,0x5ac64198)); // RX gain/timing configuration
    CHECK(a.write(0x60009b6c,4,0x0914bc81));
    CHECK(a.read(0x60009b68,4,x,false) && x==0x5ac64198);
    CHECK(a.read(0x60009b6c,4,x,false) && x==0x0914bc81);
    CHECK(a.write(0x600005c0,4,1));
    CHECK(a.read(0x600005c0,4,x,false) && x==1);
    CHECK(!a.read(0x600005cc,4,x,false) && !a.read(0x60009b70,4,x,false));
    CHECK(!a.read(0x60000564,4,x,false) && !a.write(0x60000434,4,0));
    CHECK(!a.read(0x600098a4,4,x,false));
    CHECK(!a.write(0x60009830,4,0)); // receiver samples are read-only
    bool changed=false;
    for(unsigned i=0;i<32;++i) {
        CHECK(a.read(0x60009830,4,x,false));
        CHECK(b.read(0x60009830,4,y,false) && x==y);
        CHECK(!(x&0xfff00000u)); // two packed ten-bit samples
        int inphase=int(x&1023),quadrature=int((x>>10)&1023);
        if(inphase&512)inphase-=1024;
        if(quadrature&512)quadrature-=1024;
        CHECK(inphase>=-3 && inphase<=3 && quadrature>=-3 && quadrature<=3);
        if(i==0)first=x;else if(x!=first)changed=true;
    }
    CHECK(changed);
    CHECK(a.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
    CHECK(a.read(0x60009830,4,x,false) && x==first);
    CHECK(a.read(0x60009b14,4,x,false) && x==0);
    return true;
}

bool rfpll_tuning()
{
    // Two divider/XTAL pairs for channel1, plus channel14 and an invalid VCO target.
    const unsigned xtals[]={26,40,26,26};
    const u32 dividers[]={0x5bb13b,0x306666,0x5f6276,0};
    const u32 expected_codes[]={134,134,116,0};
    for(unsigned i=0;i<4;++i) {
        EspMachine m(esp::CHIP_ESP8266);u32 value;
        CHECK(m.set_xtal_frequency(xtals[i]));
        CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
        CHECK(m.write(0x60000d00,4,0x01000363|((dividers[i]>>16)<<16)));
        CHECK(m.write(0x60000d00,4,0x01000463|(((dividers[i]>>8)&255)<<16)));
        CHECK(m.write(0x60000d00,4,0x01000563|((dividers[i]&255)<<16)));
        CHECK(m.write(0x60000d04,4,0x015f0062)); // genuine ROM restart sequence
        CHECK(m.write(0x60000d04,4,0x017f0062));
        CHECK(m.write(0x60000d04,4,0x013f0062));
        m.cpu().set_reg(0,0x40100000);m.cpu().set_reg(2,20);m.cpu().set_pc(0x40002ecc);
        CHECK(m.step()==XTENSA_OK);
        CHECK(m.write(0x60000d04,4,0x00000762));
        CHECK(m.read(0x60000d04,4,value,false) && ((value>>16)&255)==(i==3?0:128));
        CHECK(m.write(0x60000d04,4,0x00000562));
        CHECK(m.read(0x60000d04,4,value,false) && ((value>>16)&255)==expected_codes[i]);
    }
    return true;
}

bool receive_11b_configuration()
{
    EspMachine m(esp::CHIP_ESP8266);u32 value;
    CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
    CHECK(m.read(0x60009820,4,value,false) && value==0);
    // Official libphy phy_set_rx11b_reg uses this exact read/modify/write
    // sequence. Preserve the other receiver fields when toggling 11b mode.
    const u32 original=0xa5a55affu;
    CHECK(m.write(0x60009820,4,original));
    CHECK(m.read(0x60009820,4,value,false) && value==original);
    CHECK(m.write(0x60009820,4,(value&0xfffff030u)|0x48au));
    CHECK(m.read(0x60009820,4,value,false) && value==0xa5a554bau);
    CHECK(m.write(0x60009820,4,value&0xffffff3fu));
    CHECK(m.read(0x60009820,4,value,false) && value==0xa5a5543au);
    CHECK(!m.read(0x6000981c,4,value,false));
    CHECK(!m.write(0x60009828,4,1));
    CHECK(!m.write(0x60009824,4,1)); // receiver power result remains read-only
    CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
    CHECK(m.read(0x60009820,4,value,false) && value==0);
    return true;
}

bool rc_filter_calibration()
{
    EspMachine m(esp::CHIP_ESP8266);u32 value;
    CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
    CHECK(m.write(0x60000d08,4,0x0108066a)); // reference8
    CHECK(m.write(0x60000d08,4,0x0119046a)); // no power or enable, so no measurement
    m.cpu().set_reg(0,0x40100000);m.cpu().set_reg(2,100);m.cpu().set_pc(0x40002ecc);
    CHECK(m.step()==XTENSA_OK);
    CHECK(m.write(0x60000d08,4,0x0000056a));
    CHECK(m.read(0x60000d08,4,value,false) && value==0x0000056a);
    CHECK(m.write(0x60000d0c,4,0x01010168));
    CHECK(m.write(0x60000d08,4,0x0140036a));
    CHECK(m.write(0x60000d08,4,0x0111046a));
    CHECK(m.write(0x60000d08,4,0x0119046a));
    m.cpu().set_reg(0,0x40100000);m.cpu().set_reg(2,99);m.cpu().set_pc(0x40002ecc);
    CHECK(m.step()==XTENSA_OK);
    CHECK(m.write(0x60000d08,4,0x0000056a));
    CHECK(m.read(0x60000d08,4,value,false) && value==0x0000056a);
    m.cpu().set_reg(0,0x40100000);m.cpu().set_reg(2,1);m.cpu().set_pc(0x40002ecc);
    CHECK(m.step()==XTENSA_OK);
    CHECK(m.write(0x60000d08,4,0x0000056a));
    CHECK(m.read(0x60000d08,4,value,false) && value==0x0020056a);
    CHECK(!m.write(0x60000d08,4,0x013f056a));
    CHECK(m.write(0x60000d08,4,0x0104066a)); // changing the programmed reference changes the result
    CHECK(m.write(0x60000d08,4,0x0111046a));
    CHECK(m.write(0x60000d08,4,0x0119046a));
    m.cpu().set_reg(0,0x40100000);m.cpu().set_reg(2,100);m.cpu().set_pc(0x40002ecc);
    CHECK(m.step()==XTENSA_OK);
    CHECK(m.write(0x60000d08,4,0x0000056a));
    CHECK(m.read(0x60000d08,4,value,false) && value==0x0010056a);
    CHECK(m.write(0x60000d0c,4,0x01000168));
    CHECK(m.write(0x60000d08,4,0x0000056a));
    CHECK(m.read(0x60000d08,4,value,false) && value==0x0000056a);
    return true;
}

bool dc_comparator_calibration()
{
    EspMachine m(esp::CHIP_ESP8266);u32 value;
    CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
    // PBUS0 register2=64, PBUS1 register2=64. The two virtual offsets differ.
    CHECK(m.write(0x60000594,4,1));
    CHECK(m.write(0x60000594,4,1|2|(64<<5)|(2<<14)));
    CHECK(m.write(0x60000594,4,1));
    CHECK(m.write(0x60000594,4,1|2|(1<<2)|(64<<5)|(2<<14)));
    CHECK(m.write(0x60000d4c,4,0xc1113cf1)); // status bits cannot be set by software
    CHECK(m.read(0x60000d4c,4,value,false) && !(value&0xc1000000u));
    CHECK(m.write(0x60000d4c,4,0x01113cf3));
    m.cpu().set_reg(0,0x40100000);m.cpu().set_reg(2,1);m.cpu().set_pc(0x40002ecc);
    CHECK(m.step()==XTENSA_OK);
    CHECK(m.read(0x60000d4c,4,value,false) && !(value&0xc1000000u));
    m.cpu().set_reg(0,0x40100000);m.cpu().set_reg(2,1);m.cpu().set_pc(0x40002ecc);
    CHECK(m.step()==XTENSA_OK);
    CHECK(m.read(0x60000d4c,4,value,false) && (value&0xc1000000u)==0x41000000u);
    CHECK(m.write(0x60000594,4,1));
    CHECK(m.write(0x60000594,4,1|2|(70<<5)|(2<<14)));
    CHECK(m.write(0x60000594,4,1));
    CHECK(m.write(0x60000594,4,1|2|(1<<2)|(50<<5)|(2<<14)));
    CHECK(m.read(0x60000d4c,4,value,false) && (value&0xc1000000u)==0x41000000u);
    CHECK(m.write(0x60000d4c,4,0x01113cf1));
    CHECK(m.write(0x60000d4c,4,0x01113cf3));
    m.cpu().set_reg(0,0x40100000);m.cpu().set_reg(2,2);m.cpu().set_pc(0x40002ecc);
    CHECK(m.step()==XTENSA_OK);
    CHECK(m.read(0x60000d4c,4,value,false) && (value&0xc1000000u)==0x81000000u);
    CHECK(m.write(0x60000d4c,4,0x01113cf0));
    CHECK(m.read(0x60000d4c,4,value,false) && !(value&0xc1000000u));
    CHECK(!m.write(0x60000d4c,4,0x12345678));
    return true;
}

bool sar_supply_conversion()
{
    EspMachine m(esp::CHIP_ESP8266);u32 value;
    CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
    CHECK(m.read(0x60000d50,4,value,false) && value==0x1c); // default eight-sample batch
    CHECK(m.write(0x60000d54,4,0x112233));
    CHECK(m.write(0x60000d58,4,0x445566));
    CHECK(m.read(0x60000d54,4,value,false) && value==0x112233);
    CHECK(m.read(0x60000d58,4,value,false) && value==0x445566);
    CHECK(!m.write(0x60000d80,4,0) && !m.read(0x60000da0,4,value,false));
    CHECK(!m.write(0x60000d50,4,0x1e)); // unpowered ADC is not a successful sample
    CHECK(m.write(0x60000d08,4,0x0120006c)); // SAR power override
    CHECK(m.write(0x60000d08,4,0x0180096b)); // connect supply divider
    CHECK(m.write(0x60000d5c,4,0x800000));
    CHECK(m.write(0x60000d50,4,0x0700001e)); // software cannot supply BUSY/status
    CHECK(m.read(0x60000d50,4,value,false) && (value&0x07000000u)==0x01000000u);
    CHECK(m.read(0x60000d80,4,value,false) && value==0xffffffffu); // old result during conversion
    m.cpu().set_reg(0,0x40100000);m.cpu().set_reg(2,23);m.cpu().set_pc(0x40002ecc);
    CHECK(m.step()==XTENSA_OK);
    CHECK(m.read(0x60000d50,4,value,false) && (value&0x07000000u));
    m.cpu().set_reg(0,0x40100000);m.cpu().set_reg(2,1);m.cpu().set_pc(0x40002ecc);
    CHECK(m.step()==XTENSA_OK);
    CHECK(m.read(0x60000d50,4,value,false) && !(value&0x07000000u));
    unsigned sum=0;
    for(unsigned i=0;i<8;++i) {
        CHECK(m.read(0x60000d80+4*i,4,value,false));
        unsigned raw=(~value)&2047,low=raw&255;
        unsigned calibrated=(raw&0x700)+((low>21?(low-21)*279:0)>>8);
        sum+=calibrated;
    }
    CHECK((sum+2)/4>=3378 && (sum+2)/4<=3380); // approximately3.3V in SDK units
    // Changing the input does not alter the held batch; a new single-sample
    // conversion updates only its first slot, preserving the other seven.
    CHECK(m.write(0x60000d08,4,0x0100096b));
    CHECK(m.write(0x60000d5c,4,0x200000)); // external TOUT, grounded by default
    CHECK(m.read(0x60000d80,4,value,false) && ((~value)&2047)>1600);
    CHECK(m.write(0x60000d50,4,0x200)); // divide-by2, one sample
    CHECK(m.write(0x60000d50,4,0x202));
    m.cpu().set_reg(0,0x40100000);m.cpu().set_reg(2,1);m.cpu().set_pc(0x40002ecc);
    CHECK(m.step()==XTENSA_OK);
    CHECK(m.read(0x60000d80,4,value,false) && value==0xffffffffu);
    CHECK(m.read(0x60000d84,4,value,false) && ((~value)&2047)>1600);
    CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
    CHECK(m.read(0x60000d84,4,value,false) && value==0xffffffffu);
    CHECK(m.write(0x60000d04,4,0x0000157c)); // independently retained power gates
    CHECK(m.read(0x60000d04,4,value,false) && value==0x0000157c);
    CHECK(m.write(0x60000d04,4,0x0103157c));
    CHECK(m.write(0x60000d04,4,0x0000157c));
    CHECK(m.read(0x60000d04,4,value,false) && value==0x0003157c);
    CHECK(m.write(0x60000d00,4,0x00000977));
    CHECK(m.read(0x60000d00,4,value,false) && value==0x00000977);
    CHECK(m.write(0x60000d00,4,0x01240977));
    CHECK(m.write(0x60000d00,4,0x00000977));
    CHECK(m.read(0x60000d00,4,value,false) && value==0x00240977);
    CHECK(m.write(0x60000d00,4,0x00001177)); // signed calibration trim magnitude
    CHECK(m.read(0x60000d00,4,value,false) && value==0x00001177);
    CHECK(m.write(0x60000d00,4,0x01151177));
    CHECK(m.write(0x60000d00,4,0x00001177));
    CHECK(m.read(0x60000d00,4,value,false) && value==0x00151177);
    CHECK(m.write(0x60000d00,4,0x00001277)); // receiver calibration override
    CHECK(m.read(0x60000d00,4,value,false) && value==0x00001277);
    CHECK(m.write(0x60000d00,4,0x01a51277));
    CHECK(m.write(0x60000d00,4,0x00001277));
    CHECK(m.read(0x60000d00,4,value,false) && value==0x00a51277);
    CHECK(m.write(0x60000d00,4,0x00001977)); // RX IQ magnitude/phase trim
    CHECK(m.read(0x60000d00,4,value,false) && value==0x00001977);
    CHECK(m.write(0x60000d00,4,0x013b1977));
    CHECK(m.write(0x60000d00,4,0x00001977));
    CHECK(m.read(0x60000d00,4,value,false) && value==0x003b1977);
    return true;
}

bool sar_rf_detector()
{
    EspMachine m(esp::CHIP_ESP8266);u32 value;unsigned samples[3];
    CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
    CHECK(m.write(0x60000d08,4,0x0108016b)); // nominal first capacitor trim
    CHECK(m.write(0x60000d08,4,0x0148026b)); // nominal second/third trims
    for(unsigned n=0;n<3;++n) {
        CHECK(m.write(0x600005b8,4,0x40000|(n?32:64)));
        if(n==2)CHECK(m.write(0x60000d08,4,0x0100016b)); // detune the filter
        CHECK(m.write(0x60000d50,4,0x1c));
        CHECK(m.write(0x60000d50,4,0x1e)); // internal detector: no external power override
        m.cpu().set_reg(0,0x40100000);m.cpu().set_reg(2,24);m.cpu().set_pc(0x40002ecc);
        CHECK(m.step()==XTENSA_OK);
        CHECK(m.read(0x60000d84,4,value,false));
        unsigned raw=(~value)&2047,low=raw&255;
        samples[n]=(raw&0x700)+((low>21?(low-21)*279:0)>>8);
        CHECK(m.read(0x60000d98,4,value,false));
        raw=(~value)&2047;low=raw&255;
        unsigned baseline=(raw&0x700)+((low>21?(low-21)*279:0)>>8);
        CHECK(samples[n]>baseline);
        samples[n]-=baseline;
    }
    CHECK(samples[0]>=4*samples[1]-2 && samples[0]<=4*samples[1]+2);
    CHECK(samples[2]<samples[1]);
    CHECK(m.write(0x600005b8,4,0));
    CHECK(m.write(0x60000d50,4,0x1c));
    CHECK(!m.write(0x60000d50,4,0x1e)); // no powered source is not a successful measurement
    return true;
}

bool receive_gain_table()
{
    EspMachine m(esp::CHIP_ESP8266);u32 value;
    CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
    CHECK(m.write(0x60009a68,4,0x1e));
    CHECK(m.write(0x60009e00,4,0x11223344));
    CHECK(m.write(0x60009f64,4,0x55667788));
    CHECK(m.write(0x60009a68,4,0x1e0));
    CHECK(m.read(0x60009e00,4,value,false) && value==0);
    CHECK(m.write(0x60009e00,4,0xaabbccdd));
    CHECK(m.read(0x60009e00,4,value,false) && value==0xaabbccdd);
    CHECK(m.write(0x60009a68,4,0x1e));
    CHECK(m.read(0x60009e00,4,value,false) && value==0x11223344);
    CHECK(m.read(0x60009f64,4,value,false) && value==0x55667788);
    CHECK(m.write(0x60009a68,4,2)); // only the low byte write gate
    CHECK(m.write(0x60009e00,4,0xdeadbeef));
    CHECK(m.read(0x60009e00,4,value,false) && value==0x112233ef);
    CHECK(m.write(0x60009a68,4,0));
    CHECK(m.write(0x60009e00,4,0));
    CHECK(m.read(0x60009e00,4,value,false) && value==0x112233ef);
    CHECK(!m.write(0x60009a68,4,0x200));
    CHECK(!m.write(0x60009f68,4,0));
    CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
    CHECK(m.read(0x60009e00,4,value,false) && value==0);
    return true;
}

bool iq_dc_estimator()
{
    EspMachine m(esp::CHIP_ESP8266);u32 value;
    CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
    CHECK(m.read(0x6000057c,4,value,false) && value==0);
    for(unsigned block=4;block<=5;++block)for(unsigned reg=1;reg<=2;++reg) {
        CHECK(m.write(0x60000594,4,1));
        CHECK(m.write(0x60000594,4,3|(block<<2)|(256<<5)|(reg<<14)));
    }
    CHECK(m.write(0x6000057c,4,0x80000001u)); // DONE cannot be asserted by software
    CHECK(m.read(0x6000057c,4,value,false) && value==1);
    CHECK(m.write(0x6000057c,4,0x40003u|(79<<2))); // eighty baseband samples
    CHECK(m.read(0x6000057c,4,value,false) && !(value&0x80000000u));
    CHECK(m.write(0x60000594,4,1));
    CHECK(m.write(0x60000594,4,3|(4<<2)|(270<<5)|(1<<14)));
    m.cpu().set_reg(0,0x40100000);m.cpu().set_reg(2,3);m.cpu().set_pc(0x40002ecc);
    CHECK(m.step()==XTENSA_OK);
    CHECK(m.read(0x6000057c,4,value,false) && !(value&0x80000000u));
    m.cpu().set_reg(0,0x40100000);m.cpu().set_reg(2,1);m.cpu().set_pc(0x40002ecc);
    CHECK(m.step()==XTENSA_OK);
    CHECK(m.read(0x6000057c,4,value,false) && (value&0x80000000u));
    CHECK(m.read(0x600005dc,4,value,false) && value==u32(-4*80*64));
    CHECK(m.read(0x600005e0,4,value,false) && value==3*80*64);
    CHECK(m.read(0x600005e4,4,value,false) && value==(4*4+3*3+8)*80);
    CHECK(!m.write(0x600005e4,4,0));
    CHECK(!m.write(0x600005dc,4,0));
    CHECK(m.write(0x6000057c,4,1));
    CHECK(m.write(0x6000057c,4,0x40003u|(19<<2))); // new batch samples the changed trim
    m.cpu().set_reg(0,0x40100000);m.cpu().set_reg(2,1);m.cpu().set_pc(0x40002ecc);
    CHECK(m.step()==XTENSA_OK);
    CHECK(m.read(0x600005dc,4,value,false) && value==10*20*64);
    CHECK(m.write(0x6000057c,4,0));
    CHECK(m.read(0x6000057c,4,value,false) && value==0);
    CHECK(m.write(0x6000057c,4,0x40002)); // disabled power cannot complete a batch
    m.cpu().set_reg(0,0x40100000);m.cpu().set_reg(2,10);m.cpu().set_pc(0x40002ecc);
    CHECK(m.step()==XTENSA_OK);
    CHECK(m.read(0x6000057c,4,value,false) && !(value&0x80000000u));
    return true;
}

bool iq_correlation()
{
    EspMachine m(esp::CHIP_ESP8266);u32 ii,iq,qi,qq;
    CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
    CHECK(m.write(0x600005b8,4,0x40008));
    for(unsigned pass=0;pass<3;++pass) {
        if(pass==1) {
            CHECK(m.write(0x60000d00,4,0x01e21977)); // gain+2, phase-3
            CHECK(m.write(0x60000d00,4,0x01051a77));
        }
        if(pass==2)CHECK(m.write(0x600005b8,4,0));
        CHECK(m.write(0x6000057c,4,1));
        CHECK(m.write(0x6000057c,4,0x40003u|(79<<2)));
        m.cpu().set_reg(0,0x40100000);m.cpu().set_reg(2,4);m.cpu().set_pc(0x40002ecc);
        CHECK(m.step()==XTENSA_OK);
        CHECK(m.read(0x60000580,4,ii,false));
        CHECK(m.read(0x60000584,4,iq,false));
        CHECK(m.read(0x60000588,4,qi,false));
        CHECK(m.read(0x6000058c,4,qq,false));
        if(pass==0)CHECK(ii>qq && iq==qi && iq>0);
        if(pass==1)CHECK(ii==qq && ii>0 && iq==0 && qi==0);
        if(pass==2)CHECK(ii==0 && qq==0 && iq==0 && qi==0);
    }
    CHECK(!m.write(0x60000580,4,123));
    CHECK(!m.read(0x60000578,4,ii,false));
    return true;
}

bool mac_nmi_routing()
{
    // RTOS Wi-Fi startup selects DPORT0=1 and masks normal WDEV IRQ0.
    // Its real NMI vector calls wDev_ProcessFiq and rearms DPORT0 before RFI3.
    Bytes code(0x100,'\0');code.replace(0,3,"\x00\x70\x00",3); // WAITI 0
    code.replace(0x20,2,"\x0c\x72",2); // MOVI.N a2,7
    code.replace(0x22,3,"\x10\x33\x00",3); // RFI 3
    EspMachine m(esp::CHIP_ESP8266);u32 value;
    CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266,code),false));
    m.cpu().set_special(XT_SR_VECBASE,0x40100000);
    m.cpu().set_special(XT_SR_INTENABLE,0);
    CHECK(m.write(0x3ff00000,4,1));
    CHECK(m.write(0x3ff21058,4,0x80000000));
    CHECK(m.write(0x3ff210cc,4,5) && m.write(0x3ff210d0,4,0));
    CHECK(m.write(0x3ff210c8,4,0x80000000));
    CHECK(m.write(0x3ff20c18,4,1u<<26));
    CHECK(m.step()==XTENSA_OK && m.cpu().pc()==0x40100020);
    CHECK(m.elapsed_us()==5 && m.cpu().special(XT_SR_EPC1+2)==0x40100003);
    CHECK(m.cpu().special(XT_SR_INTENABLE)==0); // NMI ignores INTENABLE
    CHECK(m.step()==XTENSA_OK && m.cpu().reg(2)==7);
    CHECK(m.write(0x3ff20c18,4,0)); // no stale NMI after peripheral masking
    CHECK(!(m.cpu().special(XT_SR_INTERRUPT)&(1u<<14)));
    CHECK(m.read(0x3ff20c1c,4,value,false) && value==(1u<<26));
    CHECK(m.write(0x3ff00000,4,0));
    CHECK(m.write(0x3ff20c18,4,1u<<26));
    CHECK(!(m.cpu().special(XT_SR_INTERRUPT)&(1u<<14)));
    CHECK(m.cpu().special(XT_SR_INTERRUPT)&1); // native MAC level stays observable
    CHECK(m.step()==XTENSA_OK && m.cpu().pc()==0x40100003);
    CHECK(m.write(0x3ff00000,4,1)); // rearming a still-pending source delivers it
    CHECK(m.step()==XTENSA_OK && m.cpu().reg(2)==7 && m.cpu().pc()==0x40100022);
    CHECK(m.write(0x3ff20c24,4,1u<<26));
    CHECK(!(m.cpu().special(XT_SR_INTERRUPT)&((1u<<14)|1)));
    CHECK(m.step()==XTENSA_OK && m.cpu().pc()==0x40100003);
    CHECK(m.write(0x3ff00000,4,0x100)); // unrelated DPORT bits do not enable NMI
    CHECK(m.read(0x3ff00000,4,value,false) && value==0x100);
    return true;
}

bool receiver_noise_measurement()
{
    EspMachine m(esp::CHIP_ESP8266);u32 value,quiet;
    CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
    CHECK(m.write(0x60009b64,4,0xfff001a0));
    CHECK(m.read(0x60009b64,4,value,false) && value==0x1a0); // measurement is read-only
    CHECK(m.write(0x60009b60,4,0x28002));
    CHECK(m.read(0x60009b60,4,value,false) && (value&2));
    m.cpu().set_reg(0,0x40100000);m.cpu().set_reg(2,6);m.cpu().set_pc(0x40002ecc);
    CHECK(m.step()==XTENSA_OK);
    CHECK(m.read(0x60009b60,4,value,false) && (value&2));
    m.cpu().set_reg(0,0x40100000);m.cpu().set_reg(2,1);m.cpu().set_pc(0x40002ecc);
    CHECK(m.step()==XTENSA_OK);
    CHECK(m.read(0x60009b60,4,value,false) && !(value&2));
    CHECK(m.read(0x60009b64,4,value,false) && (value&0xfffff)==0x1a0);
    quiet=value>>20;
    CHECK(quiet>3312 && quiet<3344); // virtual idle receiver around-96dBm
    CHECK(m.read(0x60009824,4,value,false) && value==quiet);
    CHECK(!m.write(0x60009824,4,0));
    CHECK(m.write(0x600005b8,4,0x40040)); // an enabled tone raises measured noise power
    CHECK(m.write(0x60009b60,4,0x28002));
    CHECK(m.write(0x600005b8,4,0)); // capture is already in progress
    m.cpu().set_reg(0,0x40100000);m.cpu().set_reg(2,7);m.cpu().set_pc(0x40002ecc);
    CHECK(m.step()==XTENSA_OK);
    CHECK(m.read(0x60009824,4,value,false) && value>quiet+100);
    CHECK(m.write(0x60009b60,4,0x28002));
    CHECK(m.write(0x60009b60,4,0)); // cancellation retains the preceding result
    m.cpu().set_reg(0,0x40100000);m.cpu().set_reg(2,20);m.cpu().set_pc(0x40002ecc);
    CHECK(m.step()==XTENSA_OK);
    CHECK(m.read(0x60009824,4,value,false) && value>quiet+100);
    return true;
}

bool flash_load_is_byte_exact()
{
    Bytes flash(0x200000,'\0');
    // A valid NVS partition entry and an old OBK config used to trigger an
    // implicit CFG-to-NVS migration during load, changing the tested dump.
    flash[0x8000]=(char)0xaa;flash[0x8001]=0x50;
    flash[0x8002]=1;flash[0x8003]=2;
    wr32le((u8 *)&flash[0x8004],0x9000);
    wr32le((u8 *)&flash[0x8008],0x6000);
    EspMachine m(esp::CHIP_ESP32);
    CHECK(m.load(flash,image_for(esp::CHIP_ESP32),false));
    CHECK(m.flash()==flash);
    flash.replace(0x1e1000,3,"CFG");
    wr32le((u8 *)&flash[0x1e1004],5);
    CHECK(m.load(flash,image_for(esp::CHIP_ESP32),false));
    CHECK(m.flash()==flash);
    return true;
}

bool instruction_fetch_boundaries()
{
    EspMachine m(esp::CHIP_ESP8266);
    CHECK(m.write(0x4010fffe,2,0xf03d)); // NOP.N needs only two bytes.
    m.cpu().set_pc(0x4010fffe);
    CHECK(m.cpu().step()==XTENSA_OK && m.cpu().pc()==0x40110000);
    CHECK(m.write(0x4010fffe,2,0x20f0)); // Three-byte NOP crosses the IRAM end.
    m.cpu().set_pc(0x4010fffe);
    CHECK(m.cpu().step()==XTENSA_MEMORY_FAULT);
    CHECK(m.cpu().fault_address()==0x40110000 && m.cpu().last_instruction()==0x20f0);
    CHECK(m.write(0x40100000,3,0x0020f0)==false); // Only real store widths.
    CHECK(m.write(0x40100000,4,0x0020f0));
    m.cpu().set_pc(0x40100000);
    CHECK(m.cpu().step()==XTENSA_OK && m.cpu().pc()==0x40100003);
    CHECK(m.write(0x40100000,2,0xf03d)); // No stale decoded instruction.
    m.cpu().set_pc(0x40100000);
    CHECK(m.cpu().step()==XTENSA_OK && m.cpu().pc()==0x40100002);
    EspMachine s(esp::CHIP_ESP32);u32 opcode,fault=0;unsigned length;
    CHECK(s.write(0x400b0000,4,0x0020f0));
    CHECK(s.write(0x3ff00000,4,1));
    CHECK(s.fetch_instruction(0x40000000,opcode,length,fault) && opcode==0x0020f0 && length==3);
    CHECK(!s.fetch_instruction(0x400b0000,opcode,length,fault) && fault==0x400b0000);
    Bytes flash(0x20000,'\0');
    flash[0x20]=0x3d;flash[0x21]=char(0xf0);
    flash[0x10020]=char(0xf0);flash[0x10021]=0x20;
    flash[0xfffe]=char(0xf0);flash[0xffff]=0x20;
    flash[0x1fffe]=0x3d;flash[0x1ffff]=char(0xf0);
    CHECK(s.load(flash,image_for(esp::CHIP_ESP32),false));
    CHECK(s.write(0x3ff10134,4,0) && s.write(0x3ff10138,4,0x100));
    CHECK(s.fetch_instruction(0x400d0020,opcode,length,fault) && opcode==0xf03d && length==2);
    // The same virtual address must immediately observe an MMU page rewrite.
    CHECK(s.write(0x3ff10134,4,1));
    CHECK(s.fetch_instruction(0x400d0020,opcode,length,fault) && opcode==0x0020f0 && length==3);
    CHECK(s.fetch_instruction(0x400dfffe,opcode,length,fault) && opcode==0xf03d && length==2);
    CHECK(s.write(0x3ff10134,4,0));
    CHECK(!s.fetch_instruction(0x400dfffe,opcode,length,fault) && fault==0x400e0000 && opcode==0x20f0);
    CHECK(s.write(0x3ff00040,4,0));
    CHECK(!s.fetch_instruction(0x400d0020,opcode,length,fault) && fault==0x400d0020);
    return true;
}

bool unsigned_64_bit_rom_conversion()
{
    EspMachine m(esp::CHIP_ESP32);
    const u64 input[]={0,1,0xffffffffull,0x100000000ull,0x8000000000000000ull,~u64(0)};
    const u64 expected[]={0,0x3ff0000000000000ull,0x41efffffffe00000ull,
        0x41f0000000000000ull,0x43e0000000000000ull,0x43f0000000000000ull};
    for(unsigned i=0;i<sizeof(input)/sizeof(input[0]);++i) {
        m.cpu().set_pc(0x4000c978);m.cpu().set_reg(0,0x40080000);
        m.cpu().set_reg(2,u32(input[i]));m.cpu().set_reg(3,u32(input[i]>>32));
        CHECK(m.step()==XTENSA_OK);
        CHECK((u64(m.cpu().reg(2))|(u64(m.cpu().reg(3))<<32))==expected[i]);
    }
    return true;
}

bool rom_arithmetic_boundaries()
{
    EspMachine abs_machine(esp::CHIP_ESP8266);
    const u32 absolute_inputs[]={0,1,0xffffffffu,0x7fffffffu,0x80000000u,0x80000001u,0xffffff88u};
    const u32 absolute_results[]={0,1,1,0x7fffffffu,0x80000000u,0x7fffffffu,120};
    for(unsigned i=0;i<sizeof(absolute_inputs)/sizeof(absolute_inputs[0]);++i) {
        abs_machine.cpu().set_pc(0x400060c0);abs_machine.cpu().set_reg(0,0x40100000);
        abs_machine.cpu().set_reg(2,absolute_inputs[i]);
        CHECK(abs_machine.step()==XTENSA_OK);
        CHECK(abs_machine.cpu().pc()==0x40100000 && abs_machine.cpu().reg(2)==absolute_results[i]);
    }
    const esp::Chip chips[]={esp::CHIP_ESP8266,esp::CHIP_ESP32};
    const u32 multiply[]={0x40000650,0x4000c9fc};
    const u32 divide[]={0x4000ce60,0x4000ca84};
    const u32 double_divide[]={0x4000cb94,0x40002954};
    const u64 minimum=u64(1)<<63,negative_one=~u64(0);
    // Expected results are ABI bit patterns, independent of host signed math.
    const u64 lhs[]={minimum,negative_one,0x7fffffffffffffffull,minimum};
    const u64 rhs[]={negative_one,negative_one,2,2};
    const u64 products[]={minimum,1,0xfffffffffffffffeull,0};
    const u64 quotients[]={minimum,1,0x3fffffffffffffffull,0xc000000000000000ull};
    const u64 fp_lhs[]={0x3ff0000000000000ull,0xbff0000000000000ull,0x3ff0000000000000ull,
        0x3ff0000000000000ull,0};
    const u64 fp_rhs[]={0,0,minimum,0x4000000000000000ull,0};
    const u64 fp_result[]={0x7ff0000000000000ull,0xfff0000000000000ull,
        0xfff0000000000000ull,0x3fe0000000000000ull,0};
    for(unsigned chip=0;chip<2;++chip) {
        EspMachine m(chips[chip]);
        for(unsigned operation=0;operation<2;++operation)for(unsigned i=0;i<4;++i) {
            m.cpu().set_pc(operation?divide[chip]:multiply[chip]);m.cpu().set_reg(0,0x40080000);
            m.cpu().set_reg(2,u32(lhs[i]));m.cpu().set_reg(3,u32(lhs[i]>>32));
            m.cpu().set_reg(4,u32(rhs[i]));m.cpu().set_reg(5,u32(rhs[i]>>32));
            CHECK(m.step()==XTENSA_OK);
            CHECK((u64(m.cpu().reg(2))|(u64(m.cpu().reg(3))<<32))==(operation?quotients[i]:products[i]));
        }
        for(unsigned i=0;i<5;++i) {
            m.cpu().set_pc(double_divide[chip]);m.cpu().set_reg(0,0x40080000);
            m.cpu().set_reg(2,u32(fp_lhs[i]));m.cpu().set_reg(3,u32(fp_lhs[i]>>32));
            m.cpu().set_reg(4,u32(fp_rhs[i]));m.cpu().set_reg(5,u32(fp_rhs[i]>>32));
            CHECK(m.step()==XTENSA_OK);
            const u64 result=u64(m.cpu().reg(2))|(u64(m.cpu().reg(3))<<32);
            if(i<4)CHECK(result==fp_result[i]);
            else CHECK((result&0x7ff0000000000000ull)==0x7ff0000000000000ull &&
                       (result&0x000fffffffffffffull));
        }
    }
    EspMachine m(esp::CHIP_ESP32);
    m.cpu().set_pc(0x4000cd4c);m.cpu().set_reg(0,0x40080000);
    m.cpu().set_reg(2,0);m.cpu().set_reg(3,0x80000000);
    m.cpu().set_reg(4,0xffffffff);m.cpu().set_reg(5,0xffffffff);
    CHECK(m.step()==XTENSA_OK);
    CHECK(!m.cpu().reg(2) && !m.cpu().reg(3));
    return true;
}

bool receiver_frequency_acknowledgement()
{
    EspMachine m(esp::CHIP_ESP8266);u32 value;
    CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
    // libphy phy_get_bb_freqoffset consumes9800 only when bit0 is valid,
    // then always performs read/OR15/write at98dc, even for unavailable data.
    CHECK(m.read(0x60009800,4,value,false) && !(value&1));
    CHECK(m.read(0x600098dc,4,value,false) && value==0);
    CHECK(m.write(0x600098dc,4,value|15));
    CHECK(m.read(0x60009800,4,value,false) && value==0);
    CHECK(m.read(0x600098dc,4,value,false) && !(value&~15u));
    CHECK(m.write(0x600098dc,4,value|15)); // repeated unavailable sample
    CHECK(m.write(0x600098dc,4,0));
    CHECK(m.read(0x60009800,4,value,false) && value==0);
    CHECK(!m.write(0x600098dc,4,1)); // individual clear-bit meanings are unknown
    CHECK(!m.write(0x600098dc,4,0x10)); // no inferred adjacent control fields
    CHECK(!m.write(0x600098dc,4,0xffffffff));
    CHECK(!m.write(0x60009800,4,1)); // guest cannot manufacture a valid sample
    CHECK(!m.read(0x600098d8,4,value,false));
    CHECK(!m.read(0x600098e0,4,value,false));
    CHECK(!m.write(0x600098d8,4,15));
    CHECK(!m.write(0x600098e0,4,15));
    return true;
}

bool radio_snapshot()
{
    EspMachine m(esp::CHIP_ESP8266);EspMachine::WifiRadioState state;u32 value;
    CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
    CHECK(m.wifi_radio_state(state) && !state.channel && !state.tx_ready());
    CHECK(m.write(0x60000d00,4,0x01070063));
    CHECK(m.write(0x60000d00,4,0x015b0363));
    CHECK(m.write(0x60000d00,4,0x01b10463));
    CHECK(m.write(0x60000d00,4,0x013b0563));
    CHECK(m.write(0x60000d00,4,0x01170063));
    CHECK(m.wifi_radio_state(state) && state.channel==1 && state.tx_ready());
    CHECK(m.write(0x60009a2c,4,1u<<19));
    CHECK(m.write(0x3ff20004,4,1u<<31));
    CHECK(m.wifi_radio_state(state) && state.rx_ready());
    const u64 generation=state.generation;
    CHECK(m.write(0x60009b08,4,1u<<27));
    CHECK(m.write(0x60009b08,4,0));
    CHECK(m.wifi_radio_state(state) && state.rx_ready() && state.generation>generation);
    CHECK(m.write(0x60000d04,4,0x01480062));
    CHECK(m.write(0x60000d04,4,0x01680062));
    CHECK(m.write(0x60000d04,4,0x01280062));
    CHECK(m.wifi_radio_state(state) && state.calibration_pending && !state.rx_ready());
    m.cpu().set_reg(0,0x40100000);m.cpu().set_reg(2,20);m.cpu().set_pc(0x40002ecc);
    CHECK(m.step()==XTENSA_OK);
    // No guest LOCK/result read is needed for the adapter to see completion.
    CHECK(m.wifi_radio_state(state) && !state.calibration_pending && state.rx_ready());
    CHECK(m.write(0x60000d04,4,0x00000762));
    CHECK(m.read(0x60000d04,4,value,false) && ((value>>16)&255)==128);
    CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
    CHECK(m.wifi_radio_state(state) && !state.generation && !state.channel && !state.rx_ready());
    EspMachine esp32(esp::CHIP_ESP32);
    CHECK(!esp32.wifi_radio_state(state) && !state.channel && !state.rx_ready());
    return true;
}
}

int run_esp_machine_tests()
{
    checks=0;
    if(!memory_maps() || !uart_mmio() || !flash_load_is_byte_exact() || !instruction_fetch_boundaries() || !unsigned_64_bit_rom_conversion() || !rom_arithmetic_boundaries() || !esp8266_phy_rom_table() || !esp8266_rom_analog_i2c() || !esp8266_rom_masked_i2c() || !esp8266_rom_pbus() || !esp8266_rom_pbus_read() || !esp8266_rom_pbus_power() || !esp8266_rom_pbus_modes() || !esp8266_rom_pbus_tx_off() || !esp8266_rom_pbus_workmode() || !esp8266_rom_analog_sequences() || !esp8266_rom_phy_registers() || !esp8266_rom_sar_init() || !esp8266_rom_power_detector() || !esp8266_rom_exception_handlers() || !esp8266_rom_tones() || !esp8266_rom_power_db() || !esp8266_rom_linear_power() || !esp8266_rom_iq_trim() || !esp8266_rom_dc_calibration() || !esp8266_rom_iq_measurement() || !esp8266_rom_loopback_gain() || !esp8266_rom_analog_tx_scale() || !esp8266_rom_rx_iq_trim() || !esp8266_rom_mhz2ieee() || !rom_memory_and_printf() || !esp8266_rom_helpers() ||
       !flash_and_unknown_service() || !mapped_image_and_rejection() || !gpio_registers() ||
       !printf_callback_and_stack_arguments() || !banked_flash_and_frequency() || !rtc_alarm_sequence() ||
       !rom_uart_handoff() || !rfpll_calibration() || !rf_channel_and_noise() || !rfpll_tuning() ||
       !rc_filter_calibration() || !dc_comparator_calibration() || !sar_supply_conversion() ||
       !sar_rf_detector() || !receive_gain_table() || !iq_dc_estimator() || !iq_correlation() ||
       !receiver_noise_measurement() || !receiver_frequency_acknowledgement() ||
       !receive_11b_configuration() || !mac_nmi_routing() || !radio_snapshot()) return -1;
    return checks;
}
