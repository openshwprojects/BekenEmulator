#include "esp32/esp32_wifi_dma.h"
#include "esp/esp_wifi_frame.h"
#include <stdio.h>

namespace {
class DmaBus:public XtensaBus {
public:
    std::map<u32,u8> memory;
    u32 fail_read,fail_write;
    DmaBus():fail_read(0),fail_write(0){}
    bool read(u32 address,unsigned size,u32 &value,bool) {
        if(address==fail_read)return false;
        value=0;for(unsigned i=0;i<size;++i)value|=u32(memory[address+i])<<(8*i);
        return true;
    }
    bool write(u32 address,unsigned size,u32 value) {
        if(address==fail_write)return false;
        for(unsigned i=0;i<size;++i)memory[address+i]=u8(value>>(8*i));
        return true;
    }
    u32 word(u32 address){u32 value=0;read(address,4,value,false);return value;}
    void bytes(u32 address,const Bytes &value) {
        for(size_t i=0;i<value.size();++i)memory[address+(u32)i]=u8(value[i]);
    }
    Bytes bytes(u32 address,unsigned size) {
        Bytes result;for(unsigned i=0;i<size;++i)result+=char(memory[address+i]);return result;
    }
    void desc(u32 address,u32 flags,u32 buffer,u32 next) {
        write(address,4,flags);write(address+4,4,buffer);write(address+8,4,next);
    }
};
class Air:public Esp8266WifiDma::Air {
public:
    unsigned calls;bool ack;Esp8266WifiDma::Frame last;
    Air():calls(0),ack(false){}
    bool transmit(const Esp8266WifiDma::Frame &frame){++calls;last=frame;return ack;}
};
const u32 DESC=0x3ffb0000,BUFFER=0x3ffb1000,NEXT=DESC+16,QUEUE=0x3ff73d20;
const u32 COMMAND=0xc0000000u|(DESC&0xfffffu);
Bytes beacon()
{
    Bytes frame(37,'\0');frame[0]=char(0x80);frame.replace(4,6,6,char(0xff));
    frame.replace(10,6,"\x02\x77\x88\x99\xaa\xbb",6);frame.replace(16,6,frame.substr(10,6));
    frame[36]=char(0xc5);return frame;
}
void rx_setup(DmaBus &bus,esp32_wifi_dma::Registers &r)
{
    r.clear();r[0x3ff73084]=0x80000000u;r[0x3ff7308c]=DESC;
    bus.memory.clear();bus.fail_read=bus.fail_write=0;
    bus.desc(DESC,0x85000100u,BUFFER,NEXT);
    bus.desc(NEXT,0x80000100u,BUFFER+256,0);
    bus.bytes(BUFFER,Bytes(256,char(0xa5)));
}
void tx_setup(DmaBus &bus,esp32_wifi_dma::Registers &r,const Bytes &frame)
{
    rx_setup(bus,r);r[QUEUE]=COMMAND;r[0x3ff74258]=u32(frame.size()+4)|(11u<<12);
    bus.desc(DESC,0xc5000000u|(u32(frame.size()+4)<<12),BUFFER,0);
    bus.bytes(BUFFER,frame+Bytes("\x20\xa6\xff\x3f",4));
}
/* Existing descriptor-validation cases drive the timed model through all
 * events. Separate checks below assert intermediate hardware visibility. */
bool transmit(XtensaBus &bus,esp32_wifi_dma::Registers &r,u32 address,u32 value,
    Esp8266WifiDma::Air *air,u64 ticks,std::string *error)
{
    esp32_wifi_dma::Transmitter tx;
    if(!tx.write(bus,r,address,value,air,ticks/80,error))return false;
    u64 deadline;while(tx.next_event(deadline))tx.advance(r,air,deadline);
    return true;
}
}

int esp32_wifi_dma_tests()
{
    int checks=0;std::string error;DmaBus bus;esp32_wifi_dma::Registers r;
    typedef Esp8266WifiDma Dma;Dma::RxInfo info;info.rate=10;info.channel=6;info.rssi_dbm=-43;
    const Bytes frame=beacon();const unsigned total=unsigned(frame.size())+32;
#define CHECK(x) do { ++checks; if(!(x)) { printf("[FAIL] ESP32 Wi-Fi DMA line %d: %s (%s)\n",__LINE__,#x,error.c_str());return -1; } } while(0)
    CHECK(esp_wifi_frame::fcs(Bytes())==0);
    CHECK(esp_wifi_frame::fcs("123456789")==0xcbf43926u);
    CHECK(esp32_wifi_dma::receive(bus,r,frame,info,123,&error)==Dma::RX_DISABLED);
    rx_setup(bus,r);
    CHECK(esp32_wifi_dma::receive(bus,r,frame,info,123,&error)==Dma::RX_ACCEPTED);
    CHECK(error.empty() && r[0xffff3004u]==1 && r[0x3ff73c48]==4);
    CHECK(r[0x3ff73090]==DESC && r[0x3ff73094]==DESC && r[0x3ff73098]==BUFFER && r[0x3ff7308c]==NEXT);
    CHECK(bus.word(DESC)==(0x45000100u|(total<<12)));
    CHECK(bus.word(BUFFER)==(u32(53)|(10u<<8)|(1u<<28)));
    CHECK(bus.word(BUFFER+8)==123);
    CHECK(bus.word(BUFFER+24)==((frame.size()+4)|((frame.size()+4)<<12)));
    CHECK(bus.bytes(BUFFER+28,unsigned(frame.size()))==frame);
    CHECK(bus.word(BUFFER+28+unsigned(frame.size()))==esp_wifi_frame::fcs(frame));
    CHECK(bus.bytes(BUFFER+total,256-total)==Bytes(256-total,char(0xa5)));
    CHECK(esp32_wifi_dma::receive(bus,r,frame,info,124,&error)==Dma::RX_NO_BUFFER);

    /* Every failed write, including final descriptor publication, restores
     * the prior bytes and leaves all completion registers unchanged. */
    for(unsigned i=0;i<total;i+=(i%4==0 && total-i>=4)?4:1) {
        rx_setup(bus,r);const Bytes before=bus.bytes(BUFFER,256);bus.fail_write=BUFFER+i;
        const esp32_wifi_dma::Registers original=r;
        CHECK(esp32_wifi_dma::receive(bus,r,frame,info,123,&error)==Dma::RX_INVALID);
        CHECK(error.find("rolled back")!=std::string::npos && r==original);
        CHECK(bus.bytes(BUFFER,256)==before && bus.word(DESC)==0x85000100u);
    }
    rx_setup(bus,r);bus.fail_write=DESC;
    CHECK(esp32_wifi_dma::receive(bus,r,frame,info,123,&error)==Dma::RX_INVALID);
    CHECK(bus.bytes(BUFFER,256)==Bytes(256,char(0xa5)) && !r.count(0xffff3004u));
    rx_setup(bus,r);bus.fail_read=BUFFER+4;
    CHECK(esp32_wifi_dma::receive(bus,r,frame,info,123,&error)==Dma::RX_INVALID);
    CHECK(bus.bytes(BUFFER,256)==Bytes(256,char(0xa5)) && !r.count(0xffff3004u));
    rx_setup(bus,r);bus.write(DESC+4,4,0x3ffffff0u);
    CHECK(esp32_wifi_dma::receive(bus,r,frame,info,0,&error)==Dma::RX_INVALID);
    rx_setup(bus,r);bus.write(DESC+4,4,DESC);
    CHECK(esp32_wifi_dma::receive(bus,r,frame,info,0,&error)==Dma::RX_INVALID);
    rx_setup(bus,r);bus.write(DESC+4,4,NEXT);
    CHECK(esp32_wifi_dma::receive(bus,r,frame,info,0,&error)==Dma::RX_INVALID);
    rx_setup(bus,r);bus.write(DESC+8,4,DESC+4);
    CHECK(esp32_wifi_dma::receive(bus,r,frame,info,0,&error)==Dma::RX_INVALID);
    rx_setup(bus,r);bus.write(DESC+8,4,DESC);
    CHECK(esp32_wifi_dma::receive(bus,r,frame,info,0,&error)==Dma::RX_INVALID);
    rx_setup(bus,r);bus.write(DESC,4,0x80000020u);
    CHECK(esp32_wifi_dma::receive(bus,r,frame,info,0,&error)==Dma::RX_NO_BUFFER);
    rx_setup(bus,r);bus.write(DESC,4,0x40000100u);
    CHECK(esp32_wifi_dma::receive(bus,r,frame,info,0,&error)==Dma::RX_BUSY);
    rx_setup(bus,r);info.rate=4;
    CHECK(esp32_wifi_dma::receive(bus,r,frame,info,0,&error)==Dma::RX_INVALID);info.rate=10;
    info.rssi_dbm=32;
    CHECK(esp32_wifi_dma::receive(bus,r,frame,info,0,&error)==Dma::RX_INVALID);info.rssi_dbm=-43;
    Bytes protected_frame=frame;protected_frame[1]=0x40;
    CHECK(esp32_wifi_dma::receive(bus,r,protected_frame,info,0,&error)==Dma::RX_INVALID);
    CHECK(esp32_wifi_dma::receive(bus,r,Bytes(10,'\0'),info,0,&error)==Dma::RX_INVALID);

    /* Unaligned payload buffers are valid; the transfer itself uses aligned
     * words and byte edges so no bus alignment exception is introduced. */
    rx_setup(bus,r);bus.write(DESC+4,4,BUFFER+1);
    CHECK(esp32_wifi_dma::receive(bus,r,frame,info,123,&error)==Dma::RX_ACCEPTED);
    CHECK(bus.bytes(BUFFER+29,unsigned(frame.size()))==frame);
    CHECK(bus.word(BUFFER+29+unsigned(frame.size()))==esp_wifi_frame::fcs(frame));

    Air air;tx_setup(bus,r,frame);
    CHECK(transmit(bus,r,QUEUE,COMMAND,&air,800,&error));
    CHECK(air.calls==1 && air.last.bytes==frame && !air.last.ack_requested);
    CHECK(air.last.outcome==Dma::PENDING && air.last.started==800 && air.last.rate==11);
    CHECK(r[0x3ff74270]==0); // no error, no invented 40MHz channel or ACK RSSI
    CHECK((bus.word(DESC)&0x80000000u) && r[0xffff3000u]==1 && r[0x3ff73c48]==0x80);
    CHECK(r[QUEUE]==(COMMAND&~0x40000000u));
    /* The firmware retries/reuses a TX chain by re-arming its queue, without
     * rewriting descriptors. TX must leave their flags intact. */
    const u32 original_flags=bus.word(DESC);bus.fail_write=DESC;
    CHECK(transmit(bus,r,QUEUE,COMMAND,&air,900,&error));
    CHECK(bus.word(DESC)==original_flags && r[0xffff3000u]==2 && air.calls==2);
    tx_setup(bus,r,frame);bus.desc(DESC,0x80010000u,BUFFER,NEXT);
    bus.desc(NEXT,0xc0000000u|((u32(frame.size())+4-16)<<12),BUFFER+16,0);
    CHECK(transmit(bus,r,QUEUE,COMMAND,&air,0,&error));
    CHECK(air.last.bytes==frame && (bus.word(NEXT)&0x80000000u));
    /* The hardware generates the FCS; arbitrary reserved bytes are neither
     * read as payload nor passed to Air. The reservation may straddle DMA
     * descriptors or occupy the final descriptor by itself. */
    for(unsigned reserved_in_first=0;reserved_in_first<4;++reserved_in_first) {
        tx_setup(bus,r,frame);
        const unsigned first_length=(unsigned)frame.size()+reserved_in_first;
        bus.desc(DESC,0x80000000u|(first_length<<12),BUFFER,NEXT);
        bus.desc(NEXT,0xc0000000u|((4-reserved_in_first)<<12),BUFFER+256,0);
        bus.fail_read=BUFFER+(unsigned)frame.size();
        CHECK(transmit(bus,r,QUEUE,COMMAND,&air,0,&error));
        CHECK(air.last.bytes==frame && r[0xffff3000u]==1);
    }
    tx_setup(bus,r,frame);r[0x3ff74258]++;
    CHECK(!transmit(bus,r,QUEUE,COMMAND,&air,0,&error));
    CHECK(error.find("EOF")!=std::string::npos && !r.count(0xffff3000u));
    tx_setup(bus,r,frame);r[0x3ff74258]--;
    CHECK(!transmit(bus,r,QUEUE,COMMAND,&air,0,&error));
    CHECK(error.find("length")!=std::string::npos && !r.count(0xffff3000u));
    tx_setup(bus,r,Bytes(9,'\0'));
    CHECK(!transmit(bus,r,QUEUE,COMMAND,&air,0,&error));
    CHECK(!r.count(0xffff3000u));
    tx_setup(bus,r,frame);bus.write(DESC,4,bus.word(DESC)&~0x40000000u);
    CHECK(!transmit(bus,r,QUEUE,COMMAND,&air,0,&error));
    CHECK(bus.word(DESC)&0x80000000u);CHECK(!r.count(0xffff3000u));
    tx_setup(bus,r,frame);bus.write(DESC+4,4,0x3ffffff0u);
    CHECK(!transmit(bus,r,QUEUE,COMMAND,&air,0,&error));
    CHECK(!r.count(0xffff3000u));
    tx_setup(bus,r,frame);bus.write(DESC,4,bus.word(DESC)&~0x80000000u);
    CHECK(!transmit(bus,r,QUEUE,COMMAND,&air,0,&error));
    tx_setup(bus,r,frame);bus.fail_read=BUFFER+4;const unsigned calls=air.calls;
    CHECK(!transmit(bus,r,QUEUE,COMMAND,&air,0,&error));
    CHECK(air.calls==calls && !r.count(0xffff3000u));
    tx_setup(bus,r,frame);bus.desc(DESC,0x80001000u,BUFFER,DESC);
    CHECK(!transmit(bus,r,QUEUE,COMMAND,&air,0,&error));
    CHECK(error.find("cycles")!=std::string::npos && !r.count(0xffff3000u));
    tx_setup(bus,r,protected_frame);
    CHECK(!transmit(bus,r,QUEUE,COMMAND,&air,0,&error));
    tx_setup(bus,r,frame);bus.desc(DESC,0x80010000u,BUFFER,NEXT);
    bus.desc(NEXT,0xc0000000u|((u32(frame.size())+4-16)<<12),BUFFER+16,0);bus.fail_write=NEXT;
    CHECK(transmit(bus,r,QUEUE,COMMAND,&air,0,&error));
    CHECK(bus.word(DESC)==0x80010000u && r[0xffff3000u]==1);
    Bytes unicast=frame;unicast.replace(4,6,"\x02\x01\x02\x03\x04\x05",6);
    tx_setup(bus,r,unicast);
    CHECK(transmit(bus,r,QUEUE,COMMAND,0,0,&error));
    CHECK(error.empty() && r[0xffff3000u]==1 && r[0x3ff74270]==0x5000);
    CHECK((bus.word(DESC)&0x80000000u) && r[0x3ff73c48]==0x80);
    tx_setup(bus,r,unicast);air.ack=true;
    CHECK(transmit(bus,r,QUEUE,COMMAND,&air,0,&error));
    CHECK(air.last.ack_requested && r[0xffff3000u]==1 && r[0x3ff74270]==0);
    tx_setup(bus,r,frame);r[0x3ff74258]|=1u<<25;
    CHECK(!transmit(bus,r,QUEUE,COMMAND,&air,0,&error));
    CHECK(!r.count(0xffff3000u));
    Bytes qos(26,'\0');qos[0]=char(0x88);qos.replace(4,6,unicast.substr(4,6));qos[24]=0x20;
    tx_setup(bus,r,qos);air.ack=false;
    CHECK(transmit(bus,r,QUEUE,COMMAND,&air,0,&error));
    CHECK(!air.last.ack_requested && r[0x3ff74270]==0);
    qos[24]=0x60;tx_setup(bus,r,qos);
    CHECK(!transmit(bus,r,QUEUE,COMMAND,&air,0,&error));

    esp32_wifi_dma::Transmitter tx;Air timed;u64 deadline=0;
    tx_setup(bus,r,frame);
    CHECK(tx.write(bus,r,QUEUE,COMMAND,&timed,100,&error));
    CHECK(tx.next_event(deadline) && deadline==186);
    CHECK(!timed.calls && !r.count(0xffff3000u) && !(r[0x3ff73c48]&0x80));
    CHECK(r[QUEUE]==COMMAND && (r[0x3ff73cb8]&0x2000));
    CHECK(!tx.advance(r,&timed,185) && !timed.calls);
    CHECK(tx.advance(r,&timed,186) && timed.calls==1);
    CHECK(timed.last.started==8000 && timed.last.air_finished==14880 && timed.last.completed==14880);
    CHECK(!tx.pending() && !tx.next_event(deadline) && r[0xffff3000u]==1);
    CHECK(!(r[0x3ff73cb8]&0x2000) && (r[0x3ff73c48]&0x80));

    // No completion or success is published before the ACK exchange ends.
    tx.reset();timed=Air();tx_setup(bus,r,unicast);
    CHECK(tx.write(bus,r,QUEUE,COMMAND,&timed,0,&error));
    CHECK(!tx.advance(r,&timed,86) && timed.calls==1 && timed.last.ack_requested);
    CHECK(timed.last.outcome==Dma::PENDING && timed.last.completed==146*80);
    CHECK(tx.next_event(deadline) && deadline==146 && !r.count(0xffff3000u));
    CHECK(!tx.advance(r,&timed,145) && (r[QUEUE]&0x40000000u));
    CHECK(tx.advance(r,&timed,146) && r[0x3ff74270]==0x5000 && r[0xffff3000u]==1);
    timed.ack=true;
    CHECK(tx.write(bus,r,QUEUE,COMMAND,&timed,146,&error));
    CHECK(!tx.advance(r,&timed,232) && timed.calls==2);
    CHECK(tx.advance(r,&timed,292) && r[0x3ff74270]==0 && r[0xffff3000u]==2);

    // Independent queues share one transmitter. Capture snapshots the DMA
    // input; later CPU writes cannot alter a frame already handed to radio.
    tx.reset();timed=Air();tx_setup(bus,r,frame);
    r[0x3ff74258-60]=r[0x3ff74258];
    CHECK(tx.write(bus,r,QUEUE,COMMAND,&timed,0,&error));
    CHECK(tx.write(bus,r,QUEUE-8,COMMAND,&timed,1,&error));
    CHECK(!tx.write(bus,r,QUEUE-8,COMMAND,&timed,1,&error));
    CHECK(error.find("already active")!=std::string::npos);
    bus.bytes(BUFFER,Bytes(frame.size(),'x'));
    CHECK(tx.advance(r,&timed,86) && timed.calls==1 && timed.last.bytes==frame);
    CHECK(tx.next_event(deadline) && deadline==172 && (r[0x3ff73cb8]&0x2000));
    CHECK(tx.advance(r,&timed,172) && timed.calls==2 && timed.last.queue==1);
    CHECK(timed.last.started==86*80 && timed.last.bytes==frame);
    CHECK(r[0x3ff73cc8]==3 && r[0xffff3000u]==2 && !tx.pending());

    // Cancelling a waiting queue or resetting the MAC cannot leak a late
    // frame, whereas disabling a currently transmitting queue cannot undo it.
    tx.reset();timed=Air();tx_setup(bus,r,frame);r[0x3ff74258-60]=r[0x3ff74258];
    CHECK(tx.write(bus,r,QUEUE,COMMAND,&timed,0,&error));
    CHECK(tx.write(bus,r,QUEUE-8,COMMAND,&timed,0,&error));
    CHECK(tx.write(bus,r,QUEUE-8,0,&timed,1,&error));
    CHECK(tx.write(bus,r,QUEUE,0,&timed,1,&error));
    CHECK(tx.advance(r,&timed,1000) && timed.calls==1 && r[QUEUE]==0 && r[QUEUE-8]==0);
    CHECK(r[0x3ff73cc8]==1 && !tx.pending());
    tx_setup(bus,r,frame);timed=Air();
    CHECK(tx.write(bus,r,QUEUE,COMMAND,&timed,0,&error));tx.reset();
    CHECK(!tx.advance(r,&timed,1000) && !timed.calls && !r.count(0xffff3000u));
    CHECK(!tx.next_event(deadline));

    const unsigned duration[16]={520,356,252,222,0,260,156,126,34,42,58,86,34,38,46,66};
    for(unsigned rate=0;rate<16;++rate)if(rate!=4) {
        tx.reset();timed=Air();tx_setup(bus,r,frame);r[0x3ff74258]=41|(rate<<12);
        CHECK(esp_wifi_frame::airtime_us(rate,37)==duration[rate]);
        CHECK(tx.write(bus,r,QUEUE,COMMAND,&timed,7,&error));
        CHECK(tx.next_event(deadline) && deadline==7+duration[rate]);
        CHECK(!tx.advance(r,&timed,deadline-1) && !timed.calls);
        CHECK(tx.advance(r,&timed,deadline) && timed.calls==1);
    }
#undef CHECK
    return checks;
}
#ifdef ESP32_WIFI_DMA_TEST_MAIN
int main(){const int checks=esp32_wifi_dma_tests();printf("ESP32 Wi-Fi DMA checks: %d\n",checks);return checks<0;}
#endif
