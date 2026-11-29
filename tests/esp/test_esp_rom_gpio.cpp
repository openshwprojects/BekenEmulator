#include "esp/esp_machine.h"
#include "esp/esp_test_images.h"
#include <stdio.h>

namespace {
int checks;
#define CHECK(x) do { ++checks; if (!(x)) { printf("[FAIL] ROM GPIO line %d: %s\n",__LINE__,#x);return false; } } while (0)

bool call(EspMachine &m,u32 function,u32 a=0,u32 b=0,u32 c=0,u32 d=0)
{
    XtensaCpu &cpu=m.cpu();
    cpu.set_pc(function);cpu.set_reg(0,m.chip()==esp::CHIP_ESP32?0x40080000:0x40100000);
    cpu.set_reg(2,a);cpu.set_reg(3,b);cpu.set_reg(4,c);cpu.set_reg(5,d);
    return m.step()==XTENSA_OK;
}

bool output_and_input()
{
    const esp::Chip chips[]={esp::CHIP_ESP8266,esp::CHIP_ESP32};
    for(unsigned n=0;n<2;++n) {
        EspMachine m(chips[n]);
        const u32 output=n?0x40009b24u:0x40004cd0u,input=n?0x40009b88u:0x40004cf0u;
        bool in=false,out=false,enabled=false;
        CHECK(call(m,output,1u<<5,0,1u<<5));
        CHECK(m.gpio_state(5,in,out,enabled) && in && out && enabled);
        CHECK(call(m,input) && (m.cpu().reg(2)&(1u<<5)));
        CHECK(call(m,output,0,1u<<5));
        CHECK(m.gpio_state(5,in,out,enabled) && !in && !out && enabled);
        CHECK(call(m,output,1u<<5,0,0,1u<<5));
        CHECK(m.gpio_state(5,in,out,enabled) && out && !enabled);
        CHECK(m.set_gpio_input(5,1));
        CHECK(call(m,input) && (m.cpu().reg(2)&(1u<<5)));
    }
    EspMachine m(esp::CHIP_ESP32);bool in,out,enabled;
    CHECK(call(m,0x40009b5c,5,0,5));
    CHECK(m.gpio_state(32,in,out,enabled) && in && out && enabled);
    CHECK(m.gpio_state(34,in,out,enabled) && !enabled);
    CHECK(m.set_gpio_input(39,1));
    CHECK(call(m,0x40009b9c) && (m.cpu().reg(2)&0x81)==0x81);
    return true;
}

bool registers_and_edges()
{
    for(unsigned n=0;n<2;++n) {
        EspMachine m(n?esp::CHIP_ESP32:esp::CHIP_ESP8266);u32 value;
        const u32 set=n?0x40009bbcu:0x40004d04u,get=n?0x40009cbcu:0x40004d5cu;
        const u32 intr=n?0x40009d04u:0x40004d90u;
        const u32 status=n?0x3ff44044u:0x6000031cu;
        CHECK(m.set_gpio_input(5,0));
        CHECK(call(m,set,5,4));
        CHECK(call(m,get,5) && m.cpu().reg(2)==4);
        CHECK(call(m,intr,5,1));
        CHECK(m.read(n?0x3ff4409cu:0x6000033cu,4,value,false) && value==0x84);
        CHECK(call(m,get,5) && m.cpu().reg(2)==4u);
        CHECK(m.set_gpio_input(5,1));
        CHECK(m.read(status,4,value,false) && (value&(1u<<5)));
        const u32 saved=n?0x3ffe0015u:0x3fffdfe5u,pending=n?0x3ffe0038u:0x3fffdfd0u;
        CHECK(call(m,set,5,0x104));
        CHECK(m.read(saved,1,value,false) && value==2);
        CHECK(call(m,intr,5,0)); // ISR masks only hardware; getter preserves requested type.
        CHECK(call(m,get,5) && m.cpu().reg(2)==0x104);
        CHECK(m.write(pending,4,0x60));
        CHECK(call(m,set,5,4));
        CHECK(m.read(pending,4,value,false) && value==0x40);
        CHECK(call(m,set,0x40000005u,0x184)); // wrapped bus address, no metadata index
        CHECK(m.read(saved,1,value,false) && value==0);
        CHECK(call(m,get,0x40000005u) && m.cpu().reg(2)==0x184);
        CHECK(call(m,get,5) && m.cpu().reg(2)==4);
    }
    return true;
}

bool matrix_and_mux()
{
    EspMachine m(esp::CHIP_ESP32);u32 value;
    CHECK(call(m,0x40009edc,0x38,14,1));
    CHECK(m.read(0x3ff44168,4,value,false) && value==0xf8);
    CHECK(call(m,0x40009edc,0x34,14));
    CHECK(m.read(0x3ff44168,4,value,false) && value==0x34);
    CHECK(call(m,0x40009f0c,5,71,1,1));
    CHECK(m.read(0x3ff44544,4,value,false) && value==0xa47);
    CHECK(m.read(0x3ff44020,4,value,false) && (value&(1u<<5)));
    CHECK(call(m,0x40009f0c,28,71,0x100,0x100));
    CHECK(m.read(0x3ff445a0,4,value,false) && value==71);
    CHECK(m.read(0x3ff44020,4,value,false) && !(value&(1u<<28)));
    CHECK(call(m,0x40009f0c,40,71)); // ROM deliberately ignores out-of-range slots.
    CHECK(m.write(0x3ff4906c,4,0x780));
    CHECK(call(m,0x40009fdc,5));
    CHECK(m.read(0x3ff4906c,4,value,false) && value==0x2780);
    // ROM uses 32-bit address arithmetic; low-level bus decoding enforces
    // the resulting destination. Upper bytes of the bool argument are ignored.
    CHECK(call(m,0x40009edc,5,0x40000000u,0x100));
    CHECK(m.read(0x3ff44130,4,value,false) && value==0x85);
    return true;
}
}

int esp_rom_gpio_tests()
{
    checks=0;
    return output_and_input() && registers_and_edges() && matrix_and_mux()?checks:-1;
}
