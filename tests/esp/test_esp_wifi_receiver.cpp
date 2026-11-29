#include "esp/esp_wifi_receiver.h"
#include <stdio.h>

namespace {
struct Receiver:EspWifiRxQueue::Target {
    bool enabled;unsigned channel,attempts;
    EspWifiRxQueue::Result result;
    std::vector<Bytes> received;
    EspMachine *machine;
    Receiver():enabled(true),channel(1),attempts(0),result(Esp8266WifiDma::RX_ACCEPTED),machine(0) {}
    EspWifiRxQueue::Result filter(const EspWifiRxQueue::Info &info) {
        return !enabled?Esp8266WifiDma::RX_DISABLED:info.channel!=channel?
            Esp8266WifiDma::RX_FILTERED:Esp8266WifiDma::RX_ACCEPTED;
    }
    EspWifiRxQueue::Result receive(const Bytes &bytes,const EspWifiRxQueue::Info &,std::string *error) {
        ++attempts;
        if(result==Esp8266WifiDma::RX_ACCEPTED) {
            received.push_back(bytes);if(machine)machine->cpu().set_irq(6);
        }
        if(result==Esp8266WifiDma::RX_INVALID && error)*error="invalid descriptor";
        if(result==Esp8266WifiDma::RX_FILTERED && error)*error="key is not installed";
        return result;
    }
};
Bytes packet(unsigned marker=0,bool group=true) {
    Bytes frame(24,'\0');frame[0]=0x40;frame[4]=group?char(0xff):2;frame[23]=char(marker);return frame;
}
esp::FlashImage layout_for(esp::Chip chip) {
    esp::FlashImage layout;layout.chip=chip;layout.app_index=layout.boot_index=0;
    esp::Image image;image.chip=chip;image.entry_point=chip==esp::CHIP_ESP32?0x40080000:0x40100000;
    esp::Segment code;code.address=image.entry_point;code.data.assign(0x400,'\0');
    code.data.replace(0,3,"\x00\x70\x00",3); // WAITI 0
    code.data.replace(chip==esp::CHIP_ESP32?0x300:0x30,3,"\x22\xa0\x17",3);
    image.segments.push_back(code);layout.images.push_back(image);return layout;
}
}
int esp_wifi_receiver_tests()
{
    int checks=0;
#define CHECK(x) do {++checks;if(!(x)){printf("[FAIL] ESP Wi-Fi receiver line %d: %s\n",__LINE__,#x);return -1;}}while(0)
    Receiver receiver;EspWifiRxQueue queue(receiver);EspWifiRxQueue::Info info;info.rate=11;
    std::string error;u64 deadline=0;
    CHECK(!queue.next_event_us(deadline));
    for(unsigned n=0;n<3;++n)CHECK(queue.enqueue(packet(n),info,0)==Esp8266WifiDma::RX_ACCEPTED);
    CHECK(queue.pending()==3 && queue.pending_bytes()==72 && receiver.attempts==0);
    CHECK(queue.next_event_us(deadline) && deadline==28);
    queue.advance(27);CHECK(receiver.attempts==0);
    queue.advance(28);CHECK(receiver.received.size()==1 && receiver.received[0]==packet(0));
    // 24 MAC bytes at6Mbps take70us including PHY/FCS, followed by28us DIFS.
    CHECK(queue.next_event_us(deadline) && deadline==126);
    queue.advance(125);CHECK(receiver.attempts==1);
    queue.advance(126);CHECK(receiver.received.size()==2 && receiver.received[1]==packet(1));
    queue.advance(224);CHECK(receiver.received.size()==3 && receiver.received[2]==packet(2));
    CHECK(!queue.pending() && !queue.pending_bytes() && !queue.next_event_us(deadline));

    queue.reset(0);receiver.received.clear();receiver.result=Esp8266WifiDma::RX_BUSY;
    CHECK(queue.enqueue(packet(7),info,0)==Esp8266WifiDma::RX_ACCEPTED);
    queue.advance(28);CHECK(queue.pending()==1 && queue.received()==0 && receiver.received.empty());
    CHECK(queue.next_event_us(deadline) && deadline==44);
    receiver.result=Esp8266WifiDma::RX_ACCEPTED;queue.advance(43);
    CHECK(receiver.received.empty());queue.advance(44);
    CHECK(queue.received()==1 && receiver.received.size()==1 && receiver.received[0]==packet(7));

    queue.reset(0);receiver.received.clear();
    CHECK(queue.enqueue(packet(1,false),info,0)==Esp8266WifiDma::RX_ACCEPTED);
    CHECK(queue.enqueue(packet(2),info,0)==Esp8266WifiDma::RX_ACCEPTED);
    queue.advance(28);
    // Unicast adds10us SIFS and a50us ACK at6Mbps before the next DIFS.
    CHECK(queue.next_event_us(deadline) && deadline==186);
    queue.advance(186);CHECK(receiver.received.size()==2);
    queue.reset(0);info.rate=0;
    CHECK(queue.enqueue(packet(),info,0)==Esp8266WifiDma::RX_ACCEPTED);
    CHECK(queue.enqueue(packet(),info,0)==Esp8266WifiDma::RX_ACCEPTED);
    CHECK(queue.next_event_us(deadline) && deadline==50);
    queue.advance(50);CHECK(queue.next_event_us(deadline) && deadline==516);
    info.rate=11;queue.reset(0);
    CHECK(queue.enqueue(packet(),info,0)==Esp8266WifiDma::RX_ACCEPTED);
    queue.hold_until(600);CHECK(queue.next_event_us(deadline) && deadline==600);
    queue.hold_until(400);CHECK(queue.next_event_us(deadline) && deadline==600);
    receiver.received.clear();queue.advance(599);CHECK(receiver.received.empty());
    queue.advance(600);CHECK(receiver.received.size()==1);

    queue.reset(0);receiver.enabled=false;
    CHECK(queue.enqueue(packet(),info,0)==Esp8266WifiDma::RX_DISABLED && queue.pending()==0);
    receiver.enabled=true;receiver.channel=2;
    CHECK(queue.enqueue(packet(),info,0)==Esp8266WifiDma::RX_FILTERED && queue.pending()==0);
    receiver.channel=1;CHECK(queue.enqueue(packet(),info,0)==Esp8266WifiDma::RX_ACCEPTED);
    receiver.enabled=false;const unsigned before_disabled=receiver.attempts;queue.advance(28);
    CHECK(queue.pending()==0 && receiver.attempts==before_disabled && queue.dropped()==3);
    receiver.enabled=true;CHECK(queue.enqueue(packet(),info,30)==Esp8266WifiDma::RX_ACCEPTED);
    receiver.channel=2;queue.advance(58);CHECK(queue.pending()==0 && queue.dropped()==4);
    receiver.channel=1;

    queue.reset(0);receiver.result=Esp8266WifiDma::RX_NO_BUFFER;
    CHECK(queue.enqueue(packet(),info,0)==Esp8266WifiDma::RX_ACCEPTED);
    queue.advance(28);CHECK(!queue.pending() && queue.dropped()==1 && queue.error().empty());
    queue.reset(0);receiver.result=Esp8266WifiDma::RX_FILTERED;receiver.received.clear();
    CHECK(queue.enqueue(packet(1),info,0)==Esp8266WifiDma::RX_ACCEPTED);
    CHECK(queue.enqueue(packet(2),info,0)==Esp8266WifiDma::RX_ACCEPTED);
    queue.advance(28);
    CHECK(queue.pending()==1 && queue.dropped()==1 && queue.error().empty());
    CHECK(queue.next_event_us(deadline) && deadline==126);
    receiver.result=Esp8266WifiDma::RX_ACCEPTED;queue.advance(125);
    CHECK(receiver.received.empty());queue.advance(126);
    CHECK(queue.received()==1 && receiver.received[0]==packet(2) && queue.error().empty());
    queue.reset(0);receiver.result=Esp8266WifiDma::RX_BUSY;
    CHECK(queue.enqueue(packet(),info,0)==Esp8266WifiDma::RX_ACCEPTED);
    queue.advance(28);queue.advance(EspWifiRxQueue::MAX_WAIT_US);
    CHECK(!queue.pending() && queue.dropped()==1 && !queue.next_event_us(deadline));
    queue.reset(0);receiver.result=Esp8266WifiDma::RX_ACCEPTED;
    CHECK(queue.enqueue(packet(),info,0)==Esp8266WifiDma::RX_ACCEPTED);
    queue.hold_until(200000);CHECK(queue.next_event_us(deadline) && deadline==100000);
    queue.advance(deadline);CHECK(!queue.pending() && queue.received()==0 && queue.dropped()==1);

    queue.reset(0);
    for(unsigned n=0;n<EspWifiRxQueue::MAX_FRAMES;++n)
        CHECK(queue.enqueue(packet(n),info,0)==Esp8266WifiDma::RX_ACCEPTED);
    CHECK(queue.enqueue(packet(),info,0)==Esp8266WifiDma::RX_NO_BUFFER && queue.pending()==64);
    queue.reset(0);Bytes large(4091,'\0');large[4]=char(0xff);
    for(unsigned n=0;n<16;++n)CHECK(queue.enqueue(large,info,0)==Esp8266WifiDma::RX_ACCEPTED);
    CHECK(queue.enqueue(large,info,0)==Esp8266WifiDma::RX_NO_BUFFER && queue.pending_bytes()==65456);
    queue.reset(0);CHECK(queue.pending_bytes()==0 && queue.dropped()==0 && queue.error().empty());
    info.rate=4;CHECK(queue.enqueue(packet(),info,0,&error)==Esp8266WifiDma::RX_INVALID && !error.empty());
    queue.reset(0);info.rate=11;
    CHECK(queue.enqueue(Bytes(9,'\0'),info,0)==Esp8266WifiDma::RX_INVALID);
    queue.reset(0);CHECK(queue.enqueue(packet(),info,~u64(0)-10)==Esp8266WifiDma::RX_INVALID);
    queue.reset(0);receiver.result=Esp8266WifiDma::RX_INVALID;
    CHECK(queue.enqueue(packet(),info,0)==Esp8266WifiDma::RX_ACCEPTED);
    queue.advance(28);CHECK(queue.error()=="invalid descriptor" && !queue.pending());
    receiver.result=Esp8266WifiDma::RX_ACCEPTED;

    for(unsigned chip=0;chip<2;++chip) {
        const esp::Chip kind=chip?esp::CHIP_ESP32:esp::CHIP_ESP8266;
        const esp::FlashImage layout=layout_for(kind);EspMachine machine(kind);
        Receiver target;target.machine=&machine;EspWifiRxQueue timed(target);
        CHECK(machine.attach_clocked_device(&timed));
        CHECK(machine.load(Bytes(0x100000,char(0xff)),layout,false));
        machine.cpu().set_special(XT_SR_VECBASE,layout.images[0].entry_point);
        machine.cpu().set_special(XT_SR_PS,chip?0x40000:0);
        machine.cpu().set_special(XT_SR_INTENABLE,1u<<6);
        CHECK(timed.enqueue(packet(),info,0)==Esp8266WifiDma::RX_ACCEPTED);
        CHECK(machine.step()==XTENSA_OK && target.received.size()==1 && machine.elapsed_us()==28);
        CHECK(machine.step()==XTENSA_OK && machine.cpu().reg(2)==23);
        CHECK(timed.enqueue(packet(),info,machine.elapsed_us())==Esp8266WifiDma::RX_ACCEPTED);
        CHECK(machine.load(Bytes(0x100000,char(0xff)),layout,false));
        CHECK(!timed.pending() && !timed.next_event_us(deadline));
        CHECK(machine.detach_clocked_device(&timed));
        EspWifiReceiver adapter(machine);
        CHECK(adapter.enqueue(packet(),info)==Esp8266WifiDma::RX_DISABLED && !adapter.pending());
        if(!chip) {
            const u32 pll[]={0x01070063,0x015b0363,0x01b10463,0x013b0563,0x01170063};
            for(unsigned n=0;n<5;++n)CHECK(machine.write(0x60000d00,4,pll[n]));
            CHECK(machine.write(0x60009a2c,4,0)); // Native SDK automatic receive configuration.
            CHECK(machine.write(0x3ff20004,4,1u<<31));
            info.channel=2;CHECK(adapter.enqueue(packet(),info)==Esp8266WifiDma::RX_FILTERED);
            CHECK(machine.write(0x60009b08,4,0x08000800));
            info.channel=1;CHECK(adapter.enqueue(packet(),info)==Esp8266WifiDma::RX_DISABLED && !adapter.pending());
            CHECK(machine.write(0x60009b08,4,0x800));
            info.channel=1;CHECK(adapter.enqueue(packet(),info)==Esp8266WifiDma::RX_ACCEPTED && adapter.pending()==1);
            CHECK(machine.load(Bytes(0x100000,char(0xff)),layout,false) && !adapter.pending());
        }
    }
#undef CHECK
    return checks;
}
