#include "esp/esp_adc.h"
#include "esp/esp_machine.h"
#include <stdio.h>

namespace {
int checks;
#define CHECK(x) do {++checks;if(!(x)){printf("[FAIL] ESP32 ADC2 %s:%d: %s\n",__FILE__,__LINE__,#x);return false;}}while(0)
const u32 CTRL1=0x3ff48800,CTRL2=0x3ff48890,FORMAT=0x3ff4882c;
const u32 START1=0x3ff48854,START2=0x3ff48894,STATUS1=0x3ff4883c;
const u32 START=1u<<17,DONE=1u<<16;
u32 select(unsigned ch) {return 0x80040000u|(1u<<(19+ch));}

bool channels_and_resolution()
{
    EspAdc adc;std::map<u32,u32> regs;std::string error;u32 value;
    const int pins[]={4,0,2,15,13,12,14,27,25,26};
    for(unsigned ch=0;ch<10;++ch) {
        CHECK(esp::adc_input_key(2,ch)==(int)ch+16 && esp::adc_pin(2,ch)==pins[ch]);
        CHECK(adc.set_input(esp::CHIP_ESP32,16+ch,1300+ch*123,false));
        for(unsigned width=0;width<4;++width) {
            regs[CTRL2]=0x20040902|(width<<16);regs[FORMAT]=3|(width<<2);
            CHECK(adc.write(regs,START2,0,10000,select(ch),error));
            CHECK(adc.write(regs,START2,0,10000,select(ch)|START,error));
            CHECK(adc.read(regs,START2,100,value) && (value&0x1ffff)==(DONE|((1300+ch*123)>>(3-width))));
            regs[CTRL2]&=~(1u<<29);
            CHECK(adc.write(regs,START2,100,10000,select(ch),error));
            CHECK(adc.write(regs,START2,100,10000,select(ch)|START,error));
            CHECK(adc.read(regs,START2,200,value) && (value&0x1ffff)==(DONE|(((1300+ch*123)>>(3-width))^((1u<<(9+width))-1))));
        }
    }
    CHECK(esp::adc_input_key(0,0)==-1 && esp::adc_input_key(3,0)==-1);
    CHECK(esp::adc_input_key(1,8)==-1 && esp::adc_input_key(2,10)==-1);
    CHECK(!adc.set_input(esp::CHIP_ESP32,15,1,false) && !adc.set_input(esp::CHIP_ESP32,26,1,false));
    CHECK(!adc.set_input(esp::CHIP_ESP8266,16,1,false));
    CHECK(adc.set_input(esp::CHIP_ESP32,25,550,true));
    regs[CTRL2]=0x20070902;regs[FORMAT]=15;
    const unsigned expected[]={2048,1502,1024,578};
    for(unsigned atten=0;atten<4;++atten) {
        regs[0x3ff48838]=atten<<18;
        CHECK(adc.write(regs,START2,200,10000,select(9),error));
        CHECK(adc.write(regs,START2,200,10000,select(9)|START,error));
        CHECK(adc.read(regs,START2,210,value) && (value&0x1ffff)==(DONE|expected[atten]));
    }
    return true;
}

bool independent_units_and_ownership()
{
    EspAdc adc;std::map<u32,u32> regs;std::string error;u32 value;
    CHECK(adc.set_input(esp::CHIP_ESP32,0,1230,false));
    CHECK(adc.set_input(esp::CHIP_ESP32,16,3012,false));
    regs[CTRL1]=0x10070902;regs[CTRL2]=0x20070902;
    CHECK(adc.write(regs,START1,0,10000,select(0)|START,error));
    CHECK(adc.write(regs,START2,1,10000,select(0)|START,error));
    CHECK(adc.read(regs,STATUS1,7,value) && value==(1u<<22));
    CHECK(adc.read(regs,START1,8,value) && (value&0x1ffff)==(DONE|1230));
    CHECK(adc.read(regs,START2,8,value) && !(value&DONE));
    CHECK(adc.read(regs,START2,9,value) && (value&0x1ffff)==(DONE|3012));
    CHECK(adc.read(regs,STATUS1,9,value) && value==0);
    CHECK(adc.read(regs,0x3ff48814,9,value) && value==0);
    CHECK(!adc.write(regs,0x3ff48814,9,10000,~0u,error));

    // Classic ESP32 has no ADC2 hardware arbiter: actual owner selectors
    // decide whether RTC conversions can run; the SDK Wi-Fi lock stays guest code.
    CHECK(adc.write(regs,START2,10,10000,select(0),error));
    regs[CTRL2]|=1u<<27;
    CHECK(!adc.write(regs,START2,10,10000,select(0)|START,error) && contains(error,"power detector"));
    regs[CTRL2]=0x30070902;regs[0x3ff66010]=0;
    CHECK(!adc.write(regs,START2,10,10000,select(0)|START,error) && contains(error,"power detector"));
    regs[0x3ff66010]=4;
    CHECK(!adc.write(regs,START2,10,10000,select(0)|START,error) && contains(error,"digital"));
    regs[CTRL2]=0x20070902;regs[FORMAT]=31;
    CHECK(!adc.write(regs,START2,10,10000,select(0)|START,error) && contains(error,"test source"));
    regs[FORMAT]=15;regs[0x3ff66010]=0; // DIG mux is irrelevant while RTC owns ADC2
    CHECK(adc.write(regs,START2,10,10000,select(0)|START,error));
    CHECK(adc.write(regs,START1,10,10000,select(0),error));
    CHECK(adc.write(regs,START1,10,10000,select(0)|START,error));
    regs[CTRL2]|=1u<<27;adc.synchronize(regs,11);regs[CTRL2]&=~(1u<<27);
    CHECK(adc.read(regs,START2,30,value) && !(value&DONE));
    CHECK(adc.read(regs,START1,30,value) && (value&0x1ffff)==(DONE|1230));
    CHECK(adc.write(regs,START2,30,10000,select(0),error));
    CHECK(adc.write(regs,START2,30,10000,select(0)|START,error));
    regs[FORMAT]|=1u<<22;adc.synchronize(regs,31);regs[FORMAT]=15;
    CHECK(adc.read(regs,START2,50,value) && !(value&DONE));
    return true;
}

bool parser_and_api()
{
    std::map<int,int> raw,mv;StrList args;std::string error;
    args.push_back("ADC1_CH0:1234");args.push_back("ADC2_CH0:550mV");
    args.push_back("GPIO26:2048");args.push_back("4:321");args.push_back("GPIO4:600mV");
    CHECK(esp::parse_adc_inputs(args,esp::CHIP_ESP32,raw,mv,&error));
    CHECK(raw.size()==3 && raw[0]==1234 && raw[4]==321 && raw[25]==2048 && mv.size()==1 && mv[16]==600);
    const char *bad[]={"ADC2_CH10:1","ADC1_CH8:1","ADC3_CH0:1","16:1","GPIO1:1","ADC2_CH0:3.301V"};
    for(unsigned i=0;i<sizeof(bad)/sizeof(*bad);++i) {
        args.assign(1,bad[i]);CHECK(!esp::parse_adc_inputs(args,esp::CHIP_ESP32,raw,mv,&error));
    }
    args.assign(1,"ADC2_CH0:1");CHECK(!esp::parse_adc_inputs(args,esp::CHIP_ESP8266,raw,mv,&error));
    EspMachine machine(esp::CHIP_ESP32);u32 value;
    CHECK(!machine.set_adc_input(16,1)); // two-argument API remains ADC1
    CHECK(machine.set_adc_input(2,9,2048));
    CHECK(machine.set_adc_voltage(2,0,550));
    CHECK(!machine.set_adc_input(2,10,1) && !machine.set_adc_input(0,0,1));
    CHECK(machine.write(0x60008890,4,0x20070902));
    CHECK(machine.write(0x60008894,4,select(9)|START));
    // A PWDET ownership pulse cancels pending ADC2 conversion even if
    // software restores RTC ownership before its next status poll.
    CHECK(machine.write(CTRL2,4,0x28070902));
    CHECK(machine.write(CTRL2,4,0x20070902));
    machine.cpu().set_pc(0x40008534);machine.cpu().set_reg(0,0x40080000);machine.cpu().set_reg(2,50);
    CHECK(machine.step()==XTENSA_OK);
    CHECK(machine.read(START2,4,value,false) && !(value&DONE));
    CHECK(machine.write(START2,4,select(9)));
    CHECK(machine.write(START2,4,select(9)|START));
    machine.cpu().set_pc(0x40008534);machine.cpu().set_reg(0,0x40080000);machine.cpu().set_reg(2,50);
    CHECK(machine.step()==XTENSA_OK);
    CHECK(machine.read(0x60008894,4,value,false) && (value&0x1ffff)==(DONE|2048));
    return true;
}
}

int esp32_adc2_tests()
{
    checks=0;return channels_and_resolution() && independent_units_and_ownership() && parser_and_api()?checks:-1;
}
