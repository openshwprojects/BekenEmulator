#include "esp/esp_adc.h"
#include "esp/esp_machine.h"
#include "esp/esp_test_images.h"
#include "emulator_backend.h"
#include <stdio.h>

namespace {
int checks;
#define CHECK(x) do { ++checks; if(!(x)) { printf("[FAIL] ESP ADC %s:%d: %s\n",__FILE__,__LINE__,#x);return false; } } while(0)
const u32 CTRL=0x3ff48800,WAIT2=0x3ff4880c,FORMAT=0x3ff4882c;
const u32 ATTEN=0x3ff48834,STATUS=0x3ff4883c,MEASURE=0x3ff48854;
const u32 START=1u<<17,DONE=1u<<16,INV=1u<<28;
u32 select(unsigned channel) {return 0x80040000u|(1u<<(19+channel));}

bool parse_inputs()
{
    std::map<int,int> raw,mv;StrList args;std::string error;
    const int pins[]={36,37,38,39,32,33,34,35};
    for(unsigned ch=0;ch<8;++ch)args.push_back(strf("GPIO%d:%u",pins[ch],ch*500));
    CHECK(esp::parse_adc_inputs(args,esp::CHIP_ESP32,raw,mv,&error));
    CHECK(raw.size()==8 && mv.empty());
    for(unsigned ch=0;ch<8;++ch)CHECK(esp::adc1_pin(ch)==pins[ch] && raw[ch]==(int)ch*500);
    CHECK(esp::adc1_pin(8)==-1);
    args.clear();args.push_back(" CH0 = 0xabc ");args.push_back("adc0:550mV");
    args.push_back("P32:3.3V");args.push_back("7:4095");
    CHECK(esp::parse_adc_inputs(args,esp::CHIP_ESP32,raw,mv,&error));
    CHECK(raw.size()==1 && raw[7]==4095 && mv.size()==2 && mv[0]==550 && mv[4]==3300);
    args.push_back("0:123");
    CHECK(esp::parse_adc_inputs(args,esp::CHIP_ESP32,raw,mv,&error) && raw[0]==123 && mv.count(0)==0);
    const char *bad32[]={"8:1","GPIO31:1","GPIO1:1","P40:1","-1:1","0:-1","0:4096",
        "0:3.301V","0:nanV","0:infV","0:1e100V","0:0.5VV","0:","0","A0:1","0:10x"};
    for(unsigned i=0;i<sizeof(bad32)/sizeof(*bad32);++i) {
        args.assign(1,bad32[i]);error.clear();
        CHECK(!esp::parse_adc_inputs(args,esp::CHIP_ESP32,raw,mv,&error) && !error.empty());
    }
    args.assign(1,"TOUT:1000mV");
    CHECK(esp::parse_adc_inputs(args,esp::CHIP_ESP8266,raw,mv,&error) && mv[0]==1000 && raw.empty());
    args.assign(1,"A0:1023");
    CHECK(esp::parse_adc_inputs(args,esp::CHIP_ESP8266,raw,mv,&error) && raw[0]==1023 && mv.empty());
    const char *bad8266[]={"1:1","GPIO0:1","P0:1","0:1024","0:1.001V","TOUT:-0.01V"};
    for(unsigned i=0;i<sizeof(bad8266)/sizeof(*bad8266);++i) {
        args.assign(1,bad8266[i]);CHECK(!esp::parse_adc_inputs(args,esp::CHIP_ESP8266,raw,mv,&error));
    }
    return true;
}

bool conversion_model()
{
    EspAdc adc;std::map<u32,u32> regs;std::string error;u32 value;
    regs[CTRL]=0x10070902;
    CHECK(adc.set_input(esp::CHIP_ESP32,0,3000,false));
    CHECK(adc.write(regs,MEASURE,10,10000,select(0)|START,error));
    CHECK(adc.read(regs,MEASURE,10,value) && !(value&DONE));
    CHECK(adc.read(regs,STATUS,17,value) && (value>>22)==1);
    // Sampling captures the input at START; host changes affect the next sample.
    CHECK(adc.set_input(esp::CHIP_ESP32,0,1234,false));
    for(unsigned i=0;i<50;++i)CHECK(adc.read(regs,MEASURE,17,value) && !(value&DONE));
    CHECK(adc.read(regs,MEASURE,18,value) && (value&0x1ffff)==(DONE|3000));
    CHECK(adc.read(regs,STATUS,18,value) && !(value>>22));
    CHECK(adc.write(regs,MEASURE,18,10000,select(0)|START|0xffff,error));
    CHECK(adc.read(regs,MEASURE,30,value) && (value&0x1ffff)==(DONE|3000));
    CHECK(adc.write(regs,MEASURE,30,10000,select(0),error));
    CHECK(adc.write(regs,MEASURE,30,10000,select(0)|START,error));
    CHECK(adc.read(regs,MEASURE,38,value) && (value&0x1ffff)==(DONE|1234));
    CHECK(adc.write(regs,STATUS,38,10000,~0u,error));
    CHECK(adc.read(regs,STATUS,38,value) && value==0x3fffff);
    CHECK(!adc.write(regs,0x3ff48804,38,10000,~0u,error));
    CHECK(adc.read(regs,0x3ff48804,38,value) && value==0);

    for(unsigned ch=0;ch<8;++ch)for(unsigned format=0;format<4;++format) {
        const unsigned sample=ch*500+format;
        CHECK(adc.set_input(esp::CHIP_ESP32,ch,sample,false));
        regs[CTRL]=INV|0x40902|(format<<16);regs[FORMAT]=format;
        CHECK(adc.write(regs,MEASURE,100,10000,select(ch),error));
        CHECK(adc.write(regs,MEASURE,100,10000,select(ch)|START,error));
        CHECK(adc.read(regs,MEASURE,110,value) && (value&0x1ffff)==(DONE|(sample>>(3-format))));
        regs[CTRL]&=~INV;
        CHECK(adc.write(regs,MEASURE,110,10000,select(ch),error));
        CHECK(adc.write(regs,MEASURE,110,10000,select(ch)|START,error));
        const unsigned mask=(1u<<(9+format))-1;
        CHECK(adc.read(regs,MEASURE,120,value) && (value&0x1ffff)==(DONE|((sample>>(3-format))^mask)));
    }
    // Each channel has its own attenuation; unchanged voltages produce an
    // ideal nominal transfer, including clipping at low attenuation.
    const unsigned scales[]={1100,1500,2200,3900};
    for(unsigned atten=0;atten<4;++atten)for(unsigned format=0;format<4;++format) {
        regs[CTRL]=INV|0x40902|(format<<16);regs[FORMAT]=format;regs[ATTEN]=atten<<10;
        CHECK(adc.set_input(esp::CHIP_ESP32,5,550,true));
        CHECK(adc.write(regs,MEASURE,200,10000,select(5),error));
        CHECK(adc.write(regs,MEASURE,200,10000,select(5)|START,error));
        const unsigned expected=(550*((1u<<(9+format))-1)+scales[atten]/2)/scales[atten];
        CHECK(adc.read(regs,MEASURE,210,value) && (value&0x1ffff)==(DONE|expected));
    }
    CHECK(adc.set_input(esp::CHIP_ESP32,5,3300,true));
    regs[ATTEN]=0;regs[FORMAT]=3;regs[CTRL]=0x10070902;
    CHECK(adc.write(regs,MEASURE,210,10000,select(5),error));
    CHECK(adc.write(regs,MEASURE,210,10000,select(5)|START,error));
    CHECK(adc.read(regs,MEASURE,220,value) && (value&65535)==4095);
    // Stopping/powering down a pending conversion does not manufacture DONE.
    CHECK(adc.write(regs,MEASURE,220,10000,select(5),error));
    CHECK(adc.write(regs,MEASURE,220,10000,select(5)|START,error));
    regs[FORMAT]|=1u<<23;
    CHECK(adc.read(regs,MEASURE,221,value) && !(value&DONE));
    regs[FORMAT]=3;
    CHECK(adc.read(regs,MEASURE,300,value) && !(value&DONE));
    CHECK(adc.read(regs,STATUS,300,value) && !(value>>22));
    CHECK(adc.write(regs,MEASURE,300,10000,select(5),error));
    CHECK(adc.write(regs,MEASURE,300,10000,select(5)|START,error));
    regs[WAIT2]=0x80000;
    CHECK(adc.read(regs,MEASURE,301,value) && !(value&DONE));
    return true;
}

bool invalid_configuration()
{
    for(unsigned invalid=0;invalid<11;++invalid) {
        EspAdc adc;std::map<u32,u32> regs;std::string error;u32 value;
        regs[CTRL]=0x10070902;u32 command=select(0)|START;unsigned khz=10000;
        if(invalid!=0)CHECK(adc.set_input(esp::CHIP_ESP32,0,1000,false));
        if(invalid==1)command&=~(1u<<31);
        if(invalid==2)command|=1u<<20;
        if(invalid==3)command=select(8)|START;
        if(invalid==4)regs[CTRL]|=1u<<27;
        if(invalid==5)regs[WAIT2]=0x80000;
        if(invalid==6)regs[FORMAT]=3|(1u<<23);
        if(invalid==7)regs[CTRL]&=~(1u<<18);
        if(invalid==8)regs[CTRL]&=~255u;
        if(invalid==9)khz=0;
        if(invalid==10)regs[CTRL]|=1u<<19;
        CHECK(!adc.write(regs,MEASURE,0,khz,command,error) && !error.empty());
        CHECK(adc.read(regs,MEASURE,100,value) && value==0);
        CHECK(adc.read(regs,STATUS,100,value) && value==0);
    }
    EspAdc adc;std::map<u32,u32> regs;std::string error;u32 value;
    CHECK(!adc.set_input(esp::CHIP_ESP32,8,1,false));
    CHECK(!adc.set_input(esp::CHIP_ESP32,-1,1,false));
    CHECK(!adc.set_input(esp::CHIP_ESP32,0,-1,false));
    CHECK(!adc.set_input(esp::CHIP_ESP32,0,4096,false));
    CHECK(!adc.set_input(esp::CHIP_ESP32,0,3301,true));
    CHECK(adc.set_input(esp::CHIP_ESP32,0,321,false));
    regs[CTRL]=0x10070902;regs[FORMAT]=0;
    CHECK(!adc.write(regs,MEASURE,0,10000,select(0)|START,error));
    regs[FORMAT]=3;
    CHECK(adc.write(regs,MEASURE,0,10000,select(0)|START,error));
    adc.reset();regs.clear();regs[CTRL]=0x10070902;
    CHECK(adc.read(regs,MEASURE,100,value) && value==0);
    CHECK(adc.write(regs,MEASURE,100,10000,select(0)|START,error));
    CHECK(adc.read(regs,MEASURE,110,value) && (value&65535)==321);
    adc.reset(true);regs.clear();regs[CTRL]=0x10070902;
    CHECK(!adc.write(regs,MEASURE,120,10000,select(0)|START,error));
    CHECK(!adc.set_input(esp::CHIP_ESP8266,1,1,false));
    CHECK(!adc.set_input(esp::CHIP_ESP8266,0,1024,false));
    CHECK(!adc.set_input(esp::CHIP_ESP8266,0,1001,true));
    return true;
}

esp::FlashImage image_for(esp::Chip chip)
{
    esp::FlashImage layout;layout.chip=chip;layout.boot_index=layout.app_index=0;
    esp::Image image;image.chip=chip;image.checksum_valid=true;
    image.entry_point=chip==esp::CHIP_ESP8266?0x40100000:0x40080000;
    esp::Segment segment;segment.address=image.entry_point;segment.data=H("f0 20 00");
    image.segments.push_back(segment);layout.images.push_back(image);return layout;
}
bool delay(EspMachine &m,unsigned us,bool esp32)
{
    m.cpu().set_reg(0,esp32?0x40080000:0x40100000);m.cpu().set_reg(2,us);
    m.cpu().set_pc(esp32?0x40008534:0x40002ecc);return m.step()==XTENSA_OK;
}
unsigned corrected_tout(u32 value)
{
    unsigned raw=(~value)&2047,low=raw&255;
    return (raw&0x700)+((low>21?(low-21)*279:0)>>8);
}

bool machine_inputs()
{
    EspMachine m(esp::CHIP_ESP32);u32 value;
    CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP32),false));
    CHECK(m.set_adc_input(6,2468));
    CHECK(m.write(0x60008800,4,0x10070902));
    CHECK(m.write(0x60008854,4,select(6)|START));
    CHECK(m.read(MEASURE,4,value,false) && !(value&DONE));
    CHECK(delay(m,7,true));
    CHECK(m.read(MEASURE,4,value,false) && !(value&DONE));
    CHECK(delay(m,1,true));
    CHECK(m.read(0x60008854,4,value,false) && (value&0x1ffff)==(DONE|2468));
    CHECK(m.set_adc_voltage(6,550));
    CHECK(m.write(ATTEN,4,0));
    CHECK(m.write(MEASURE,4,select(6)));
    CHECK(m.write(MEASURE,4,select(6)|START));
    CHECK(delay(m,8,true));
    CHECK(m.read(MEASURE,4,value,false) && (value&0x1ffff)==(DONE|2048));
    CHECK(m.write(MEASURE,4,select(6)));
    CHECK(m.write(MEASURE,4,select(6)|START));
    CHECK(m.write(FORMAT,4,15|(1u<<23)));
    CHECK(m.write(FORMAT,4,15)); // STOP pulse cancels even without a poll
    CHECK(delay(m,10,true));
    CHECK(m.read(MEASURE,4,value,false) && !(value&DONE));
    CHECK(m.write(MEASURE,4,select(6)));
    CHECK(m.write(MEASURE,4,select(6)|START));
    CHECK(m.write(CTRL,4,0x18070902));
    CHECK(m.write(CTRL,4,0x10070902)); // DIG takeover cancels before the next poll
    CHECK(delay(m,10,true));
    CHECK(m.read(MEASURE,4,value,false) && !(value&DONE));
    CHECK(m.read(STATUS,4,value,false) && !(value>>22));
    CHECK(m.write(MEASURE,4,select(6)));
    CHECK(m.write(MEASURE,4,select(6)|START));
    CHECK(delay(m,10,true));
    CHECK(m.read(MEASURE,4,value,false) && (value&0x1ffff)==(DONE|2048));
    CHECK(m.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP32),false));
    CHECK(m.write(CTRL,4,0x10070902));
    CHECK(!m.write(MEASURE,4,select(6)|START)); // load clears stale board inputs

    EspMachine n(esp::CHIP_ESP8266);
    CHECK(n.load(Bytes(0x100000,'\xff'),image_for(esp::CHIP_ESP8266),false));
    CHECK(n.write(0x60000d08,4,0x0120006c)); // explicit external SAR power
    CHECK(n.write(0x60000d08,4,0x0100096b));
    CHECK(n.write(0x60000d5c,4,0x200000)); // external TOUT multiplexer
    const unsigned inputs[]={0,1,127,128,255,512,777,1023};
    for(unsigned index=0;index<sizeof(inputs)/sizeof(*inputs);++index) {
        CHECK(n.set_adc_input(0,inputs[index]));
        CHECK(n.write(0x60000d50,4,0x1c));
        CHECK(n.write(0x60000d50,4,0x1e));
        CHECK(n.set_adc_input(0,0)); // eight samples share the captured input
        CHECK(delay(n,23,false));
        CHECK(n.read(0x60000d50,4,value,false) && (value&0x07000000));
        CHECK(delay(n,1,false));
        CHECK(n.read(0x60000d50,4,value,false) && !(value&0x07000000));
        unsigned sum=0;
        for(unsigned sample=0;sample<8;++sample) {
            CHECK(n.read(0x60000d80+4*sample,4,value,false));sum+=corrected_tout(value);
        }
        CHECK((sum+8)/16==inputs[index]);
    }
    CHECK(n.set_adc_voltage(0,500));
    CHECK(n.write(0x60000d50,4,0x200));
    CHECK(n.write(0x60000d50,4,0x202));
    CHECK(delay(n,1,false));
    CHECK(n.read(0x60000d80,4,value,false) && (corrected_tout(value)+1)/2==512);
    // ADC input does not change the supply divider or RF detector sources.
    CHECK(n.write(0x60000d08,4,0x0180096b));
    CHECK(n.write(0x60000d5c,4,0x800000));
    CHECK(n.write(0x60000d50,4,0x200));
    CHECK(n.write(0x60000d50,4,0x202));
    CHECK(delay(n,1,false));
    CHECK(n.read(0x60000d80,4,value,false) && corrected_tout(value)>=1689 && corrected_tout(value)<=1690);
    return true;
}

bool backend_inputs()
{
    for(unsigned chip=0;chip<2;++chip) {
        const std::string path=make_temp_file("adc_backend_",".bin");
        CHECK(write_file(path,esp_test::uart_image(chip==1)));
        BuildOptions options;options.chip=chip?"ESP32":"ESP8266";options.only_uart=true;
        options.adc_inputs[0]=chip?4095:1023;
        std::string error;EmulatorBackend *backend=build_backend(path,options,0,&error);
        CHECK(backend!=0);delete backend;
        options.adc_inputs[0]++;
        backend=build_backend(path,options,0,&error);
        CHECK(!backend && contains(error,"ADC"));
        options.adc_inputs.clear();options.adc_voltage_inputs[0]=chip?3300:1000;
        backend=build_backend(path,options,0,&error);
        CHECK(backend!=0);delete backend;
        if(chip) {
            options.adc_inputs[16]=4095;options.adc_voltage_inputs[25]=550;
            backend=build_backend(path,options,0,&error);
            CHECK(backend!=0);delete backend;
        }
        options.adc_voltage_inputs[chip?8:1]=1;
        backend=build_backend(path,options,0,&error);
        remove_file(path);
        CHECK(!backend && contains(error,"ADC"));
    }
    return true;
}
}

int esp_adc_tests()
{
    checks=0;
    return parse_inputs() && conversion_model() && invalid_configuration() && machine_inputs() && backend_inputs()?checks:-1;
}
