#include "esp/esp_machine.h"
#include "../esp/esp_ble_scan_acceptance.h"
#include <cstdio>

namespace {
class AirLog:public esp32_ble_radio::Air {
public:
    unsigned resets;
    std::vector<esp32_ble_radio::Frame> frames,received_frames;
    AirLog():resets(0){}
    void transmit(const esp32_ble_radio::Frame &frame){frames.push_back(frame);}
    void received(const esp32_ble_radio::Frame &frame,int){received_frames.push_back(frame);}
    void controller_reset(){++resets;}
};
bool prepare(EspMachine &machine,AirLog &air,bool enabled,bool irq) {
    esp::FlashImage layout;layout.chip=esp::CHIP_ESP32;layout.app_index=layout.boot_index=0;
    esp::Image image;image.chip=layout.chip;image.entry_point=0x40080000;
    esp::Segment code;code.address=image.entry_point;code.data.assign(0x400,0);
    code.data.replace(0,6,"\x22\x63\x00\x00\x70\x00",6); // S32I a2,a3,0; WAITI0
    code.data.replace(0x300,3,"\x22\xa0\x17",3); // interrupt handler: MOVI a2,23
    image.segments.push_back(code);layout.images.push_back(image);
    if(!machine.load(Bytes(0x100000,char(0xff)),layout,false) || !machine.set_ble_air(&air))return false;
    machine.cpu().set_special(XT_SR_VECBASE,image.entry_point);
    machine.cpu().set_special(XT_SR_PS,0x40000);
    machine.cpu().set_special(XT_SR_INTENABLE,1u<<0);
    machine.cpu().set_reg(2,0x03e00002);machine.cpu().set_reg(3,0x3ffb0014);
    // Native SDK advertising control/TX descriptors, published by the guest store above.
    const u32 pairs[][2]={{0x3e0,0xf604},{0x3e6,0xbed6},{0x3e8,0x8e89},
        {0x3ea,0x5555},{0x3ec,0x55},{0x3f2,7},{0x3f6,0x620},
        {0x620,0x620},{0x622,0x1202},{0x624,0xb70}};
    for(unsigned i=0;i<sizeof pairs/sizeof pairs[0];++i)
        if(!machine.write(0x3ffb0000+pairs[i][0],2,pairs[i][1]))return false;
    const u8 payload[]={2,1,6,8,9,'C','o','d','e','x','B','T'};
    for(unsigned i=0;i<sizeof payload;++i)if(!machine.write(0x3ffb0b70+i,1,payload[i]))return false;
    return machine.write(0x3ff71224,4,0x34) && machine.write(0x3ff71228,4,0x200) &&
        machine.write(0x3ff00120,4,0) && machine.write(0x3ff7120c,4,irq?8:0) &&
        machine.write(0x3ff71200,4,enabled?0x100:0);
}
bool prepare_scan(EspMachine &machine,AirLog &air) {
    if(!prepare(machine,air,false,false))return false;
    machine.cpu().set_reg(2,0x043a0002);
    const u32 pairs[][2]={{0x43a,0xf608},{0x43e,0x100a},{0x440,0xbed6},
        {0x442,0x8e89},{0x444,0x5555},{0x446,0x55},{0x44a,0x8027},
        {0x44e,0x80a0},{0x454,160}};
    for(unsigned i=0;i<sizeof pairs/sizeof pairs[0];++i)
        if(!machine.write(0x3ffb0000+pairs[i][0],2,pairs[i][1]))return false;
    for(unsigned i=0;i<8;++i)
        if(!machine.write(0x3ffb0948+i*12,2,0x948+((i+1)&7)*12) ||
           !machine.write(0x3ffb0950+i*12,2,0x15be +i*0x104))return false;
    return machine.write(0x3ff7122c,4,0x948) && machine.write(0x3ff7120c,4,2) &&
        machine.write(0x3ff71200,4,0x100);
}
class ScanInjector:public EspMachine::ClockedDevice {
    EspMachine &machine_;
    u64 deadline_;
public:
    esp32_ble_radio::Result result;
    Bytes packet;
    std::string error;
    explicit ScanInjector(EspMachine &machine):machine_(machine),deadline_(3500),result(esp32_ble_radio::EMPTY) {
        const u8 pdu[]={2,6,0x66,0x55,0x44,0x33,0x22,2};
        esp32_ble_radio::Advertising adv;adv.channel_map=7;adv.access_address=0x8e89bed6;adv.crc_init=0x555555;
        adv.pdu.assign(reinterpret_cast<const char *>(pdu),sizeof pdu);
        esp32_ble_radio::encode(adv,37,packet,error);
    }
    void reset(u64){deadline_=3500;}
    bool next_event_us(u64 &at)const{at=deadline_;return at!=~u64(0);}
    void advance(u64){deadline_=~u64(0);result=machine_.receive_ble(37,packet,-40,&error);}
};
}
int esp32_ble_machine_tests() {
    int checks=0;u32 value=0;
#define CHECK(x) do{++checks;if(!(x)){std::printf("ESP32 BLE machine failure line%d: %s\n",__LINE__,#x);return -1;}}while(0)
    // An actual CPU store publishes the descriptor. WAITI skips to each packet
    // completion; masked IRQs still latch status and transmit all three frames.
    for(unsigned masked=0;masked<2;++masked) {
        EspMachine machine(esp::CHIP_ESP32);AirLog air;
        CHECK(prepare(machine,air,true,!masked));
        CHECK(machine.step()==XTENSA_OK && air.frames.empty());
        CHECK(machine.step()==(masked?XTENSA_WAIT:XTENSA_OK));
        CHECK(air.frames.size()==3 && machine.ble_transmissions()==3 && machine.ble_events()==1);
        CHECK(machine.elapsed_us()==4097 && machine.instructions()==2);
        CHECK(air.frames[0].channel==37 && air.frames[1].channel==38 && air.frames[2].channel==39);
        CHECK(machine.read(0x3ff71210,4,value,false) && value==8);
        if(masked)CHECK(machine.write(0x3ff7120c,4,8));
        CHECK(machine.step()==XTENSA_OK && machine.cpu().reg(2)==23);
        CHECK(machine.write(0x3ff71218,4,8));
        CHECK(machine.read(0x3ff71210,4,value,false) && value==0);
        CHECK((machine.cpu().special(XT_SR_INTERRUPT)&(1u<<0))==0);
        CHECK(machine.set_ble_air(0));
    }
    // Unrelated SRAM traffic while RWBLE is disabled must remain ordinary RAM.
    // Enabling does not retrospectively publish an old entry.
    {
        EspMachine machine(esp::CHIP_ESP32);AirLog air;
        CHECK(prepare(machine,air,false,false));
        CHECK(machine.step()==XTENSA_OK);
        CHECK(machine.write(0x3ff71200,4,0x100));
        CHECK(machine.step()==XTENSA_WAIT && air.frames.empty() && machine.elapsed_us()==0);
        CHECK(machine.set_ble_air(0));
    }
    // Disable, TG reset, DPORT reset and full image reload cancel queued work.
    // The observer is caller-owned and remains attached across reset.
    for(unsigned reset=0;reset<4;++reset) {
        EspMachine machine(esp::CHIP_ESP32);AirLog air;
        CHECK(prepare(machine,air,true,false));CHECK(machine.step()==XTENSA_OK);
        if(reset==0)CHECK(machine.write(0x3ff71200,4,0));
        else if(reset==1)CHECK(machine.write(0x3ff71200,4,0x40000100));
        else if(reset==2)CHECK(machine.write(0x3ff000d0,4,512));
        else {CHECK(prepare(machine,air,false,false));CHECK(machine.step()==XTENSA_OK);}
        CHECK(machine.step()==XTENSA_WAIT && air.frames.empty());
        CHECK(reset==0?air.resets==0:air.resets>=1);
        CHECK(machine.set_ble_air(0));
    }
    // Unsupported descriptor formats fail through the machine API instead of
    // falsely completing the SDK event or continuing after an asynchronous fault.
    {
        EspMachine machine(esp::CHIP_ESP32);AirLog air;
        CHECK(prepare(machine,air,true,true));
        CHECK(machine.write(0x3ffb0622,2,0x1200));
        CHECK(machine.step()==XTENSA_OK);
        CHECK(machine.step()==XTENSA_MEMORY_FAULT && !machine.diagnostic().empty());
        CHECK(air.frames.empty() && machine.ble_events()==0);
        CHECK(machine.step()==XTENSA_MEMORY_FAULT);
        CHECK(machine.set_ble_air(0));
    }
    EspMachine esp8266(esp::CHIP_ESP8266);AirLog air;
    CHECK(!esp8266.set_ble_air(&air));
    CHECK(esp8266.receive_ble(37,Bytes(),-40)==esp32_ble_radio::ERROR);
    // A clocked external packet wakes WAITI only after DMA completes and RX
    // source7 reaches the guest's external interrupt. No HCI data is injected.
    {
        EspMachine machine(esp::CHIP_ESP32);AirLog log;
        CHECK(prepare_scan(machine,log));ScanInjector injector(machine);
        CHECK(injector.error.empty() && machine.attach_clocked_device(&injector));
        CHECK(machine.step()==XTENSA_OK);
        CHECK(machine.step()==XTENSA_OK);
        CHECK(injector.result==esp32_ble_radio::READY && injector.error.empty());
        CHECK(machine.elapsed_us()==3628 && machine.ble_receptions()==1);
        CHECK(machine.ble_scanning() && machine.ble_receive_channel()==37 && machine.ble_scan_events()==0);
        CHECK(log.received_frames.size()==1 && log.frames.empty());
        CHECK(machine.read(0x3ffb0948,2,value,false) && value==0x8954);
        CHECK(machine.read(0x3ffb094c,2,value,false) && value==0x0602);
        CHECK(machine.read(0x3ffb094e,2,value,false) && value==0x25d8);
        CHECK(machine.read(0x3ff7122c,4,value,false) && value==0x954);
        CHECK(machine.read(0x3ff71210,4,value,false) && value==2);
        CHECK(machine.step()==XTENSA_OK && machine.cpu().reg(2)==23);
        CHECK(machine.write(0x3ff71218,4,2));
        CHECK(machine.read(0x3ff71210,4,value,false) && value==0);
        CHECK(machine.receive_ble(38,injector.packet,-40)==esp32_ble_radio::EMPTY);
        CHECK(machine.receive_ble(37,injector.packet,-40)==esp32_ble_radio::READY);
        CHECK(machine.write(0x3ff71200,4,0));
        CHECK(!machine.ble_scanning() && machine.ble_receive_channel()==0 && machine.ble_receptions()==1);
        CHECK(machine.receive_ble(37,injector.packet,-40)==esp32_ble_radio::EMPTY);
        CHECK(machine.write(0x3ff71200,4,0x40000100));
        CHECK(machine.ble_receptions()==0 && machine.ble_scan_events()==0);
        CHECK(machine.detach_clocked_device(&injector) && machine.set_ble_air(0));
    }
    // The runner's external advertiser remains idle until the actual SDK
    // command marker. A report marker by itself cannot satisfy acceptance.
    {
        EspMachine machine(esp::CHIP_ESP32);AirLog log;
        CHECK(prepare_scan(machine,log));EspBleScanAcceptance scan(machine);u64 at=0;
        CHECK(!scan.failed() && !scan.passed() && !scan.next_event_us(at));
        scan.observe("BT_SCAN_REPORT_OK",0);
        CHECK(scan.reported() && !scan.passed() && !scan.next_event_us(at));
        scan.observe("BT_SCAN_COMMAND_ACCEPTED",10);
        CHECK(scan.next_event_us(at) && at==10010);
        scan.advance(10009);CHECK(scan.attempts()==0);
        scan.advance(10010);CHECK(scan.attempts()==1 && scan.queued()==0 && scan.received()==0);
        scan.observe("BT_SMOKE_FAIL scan reports",10011);
        CHECK(scan.failed() && !scan.next_event_us(at) && !scan.passed());
    }
    // Active scan exchanges traverse the machine's WAITI deadlines in both
    // directions. The peer answers only the actual on-air SCAN_REQ.
    {
        EspMachine machine(esp::CHIP_ESP32);AirLog log;
        CHECK(prepare_scan(machine,log));
        CHECK(machine.write(0x3ffb043a,2,0xf609));
        CHECK(machine.write(0x3ffb0450,2,0x610));
        CHECK(machine.write(0x3ffb0610,2,0x610) && machine.write(0x3ffb0612,2,0x0c03));
        EspBleScanAcceptance scan(machine,true);
        CHECK(!scan.failed());scan.observe("BT_SCAN_COMMAND_ACCEPTED",0);
        CHECK(machine.step()==XTENSA_OK && machine.step()==XTENSA_OK);
        CHECK(machine.elapsed_us()==10224 && machine.ble_receptions()==1 && scan.requests()==0);
        CHECK(machine.write(0x3ff71218,4,2));
        machine.cpu().set_special(XT_SR_PS,0x40000);machine.cpu().set_pc(0x40080003);
        CHECK(machine.step()==XTENSA_OK);
        CHECK(machine.elapsed_us()==10900 && machine.ble_receptions()==2 && machine.ble_transmissions()==1);
        CHECK(scan.requests()==1 && scan.responses()==1 && !scan.failed() && !scan.passed());
        CHECK(machine.read(0x3ffb0958,2,value,false) && value==0x0f04);
    }
#undef CHECK
    return checks;
}
