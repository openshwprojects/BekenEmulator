#include "esp32/esp32_ble_radio.h"
#include "../esp/esp_ble_acceptance.h"
#include <cstdio>

namespace {
class Memory:public XtensaBus {
public:
    Bytes data;u32 failed;unsigned reads,writes;
    Memory():data(65536,0),failed(0),reads(0),writes(0){}
    bool read(u32 a,unsigned n,u32 &v,bool) {
        ++reads;if(a==failed || a<0x3ffb0000 || u64(a)+n>0x3ffc0000)return false;
        v=0;for(unsigned i=0;i<n;++i)v|=u32(u8(data[a-0x3ffb0000+i]))<<(8*i);return true;
    }
    bool write(u32 a,unsigned n,u32 v) {
        ++writes;if(a<0x3ffb0000 || u64(a)+n>0x3ffc0000)return false;
        for(unsigned i=0;i<n;++i)data[a-0x3ffb0000+i]=char(v>>(8*i));
        return true;
    }
    bool fetch_instruction(u32,u32 &,unsigned &,u32 &){return false;}
    void put(u32 offset,unsigned size,u32 value){write(0x3ffb0000+offset,size,value);}
};
class AirLog:public esp32_ble_radio::Air {
public:
    std::vector<esp32_ble_radio::Frame> frames;
    std::vector<esp32_ble_radio::Frame> received_frames;
    std::vector<int> received_rssi;
    void transmit(const esp32_ble_radio::Frame &f){frames.push_back(f);}
    void received(const esp32_ble_radio::Frame &f,int rssi){received_frames.push_back(f);received_rssi.push_back(rssi);}
};
void fixture(Memory &m,esp32_ble_radio::Registers &r) {
    m=Memory();r.clear();
    /* Real SDK5.3.6 BTDM advertising fixture, captured after its native
     * scheduler ISR. HCI parameters:100ms,nonconnectable,all3channels. */
    m.put(0x14,4,0x03e00002);m.put(0x3e0,2,0xf604);
    m.put(0x3e6,2,0xbed6);m.put(0x3e8,2,0x8e89);
    m.put(0x3ea,2,0x5555);m.put(0x3ec,2,0x55);
    m.put(0x3f2,2,7);m.put(0x3f6,2,0x620);
    m.put(0x620,2,0x620);m.put(0x622,2,0x1202);m.put(0x624,2,0xb70);
    const u8 payload[]={2,1,6,8,9,'C','o','d','e','x','B','T'};
    for(unsigned i=0;i<sizeof payload;++i)m.put(0xb70+i,1,payload[i]);
    r[0x3ff71224]=0x34;r[0x3ff71228]=0x200;
    m.reads=m.writes=0;
}
Bytes hex(const char *s) {
    Bytes b;unsigned value=0;
    for(unsigned i=0;s[i];i+=2){std::sscanf(s+i,"%2x",&value);b.push_back(char(value));}
    return b;
}
void scan_fixture(Memory &m) {
    m=Memory();m.put(0x14,4,0x043a0002);m.put(0x43a,2,0xf608);
    m.put(0x43e,2,0x100a);m.put(0x440,2,0xbed6);m.put(0x442,2,0x8e89);
    m.put(0x444,2,0x5555);m.put(0x446,2,0x55);m.put(0x44a,2,0x8027);
    m.put(0x44e,2,0x80a0);m.put(0x454,2,160);m.reads=m.writes=0;
    for(unsigned i=0;i<8;++i) {
        m.put(0x948+i*12,2,0x948+((i+1)&7)*12);
        m.put(0x950+i*12,2,0x15be +i*0x104);
    }
    m.reads=m.writes=0;
}
void active_scan_fixture(Memory &m) {
    scan_fixture(m);m.put(0x43a,2,0xf609);m.put(0x450,2,0x610);
    m.put(0x610,2,0x610);m.put(0x612,2,0x0c03);m.put(0x614,2,0xb24);
}
void connectable_fixture(Memory &m,esp32_ble_radio::Registers &r) {
    fixture(m,r);m.put(0x3e4,2,0x2009);
    m.put(0x620,2,0x618);m.put(0x622,2,0x1200);
    m.put(0x618,2,0x620);m.put(0x61a,2,0x0604);m.put(0x61c,2,0xb4a);
    for(unsigned i=0;i<8;++i) {
        m.put(0x948+i*12,2,0x948+((i+1)&7)*12);
        m.put(0x950+i*12,2,0x15be +i*0x104);
    }
    r[0x3ff7122c]=0x948;
}
}

int esp32_ble_radio_tests() {
    using namespace esp32_ble_radio;
    int checks=0;
#define BLE_CHECK(x) do{++checks;if(!(x)){std::printf("ESP32 BLE radio failure line%d: %s\n",__LINE__,#x);return -1;}}while(0)
    Memory m;Registers r;Advertising out;std::string error;fixture(m,r);
    BLE_CHECK(capture(m,r,5,out,error)==READY && error.empty());
    BLE_CHECK(out.pdu==hex("02123400000000020201060809436f6465784254"));
    BLE_CHECK(out.event_index==5 && out.control==0x3ffb03e0 && out.descriptor==0x3ffb0620);
    BLE_CHECK(out.channel_map==7 && out.access_address==0x8e89bed6 && out.crc_init==0x555555);
    BLE_CHECK(m.writes==0 && m.reads==24);
    const Bytes original=out.pdu;
    BLE_CHECK(capture(m,r,0,out,error)==EMPTY && out.pdu==original);
    BLE_CHECK(capture(m,r,16,out,error)==ERROR && out.pdu==original);
    const u32 mutations[][3]={
        {0x14,4,0x03e00001},{0x14,4,0x03e00012},{0x14,4,0x03e10002},
        {0x14,4,0xfffe0002},{0x3e0,2,5},{0x3e6,2,0xbeef},
        {0x3ea,2,0},{0x3ec,2,0},{0x3ec,2,0x155},{0x3ee,2,1},
        {0x3ee,2,2},{0x3ee,2,4},{0x3ee,2,0x100},{0x3f2,2,0},{0x3f2,2,8},
        {0x3f6,2,0xffff},{0x3f6,2,0xfffa},{0x620,2,0x628},
        {0x620,2,0x8620},{0x622,2,0x1200},{0x622,2,0x1242},
        {0x622,2,0x0502},{0x622,2,0x2602},{0x624,2,0xfff8}
    };
    for(unsigned i=0;i<sizeof mutations/sizeof mutations[0];++i) {
        fixture(m,r);m.put(mutations[i][0],mutations[i][1],mutations[i][2]);m.writes=0;
        BLE_CHECK(capture(m,r,5,out,error)==ERROR && !error.empty());
        BLE_CHECK(out.pdu==original && m.writes==0);
    }
    fixture(m,r);m.put(0x14,4,2);
    BLE_CHECK(capture(m,r,5,out,error)==EMPTY);
    fixture(m,r);m.put(0x3f6,2,0);
    BLE_CHECK(capture(m,r,5,out,error)==EMPTY);
    fixture(m,r);r[0x3ff71228]|=0x10000;
    BLE_CHECK(capture(m,r,5,out,error)==ERROR);
    fixture(m,r);m.failed=0x3ffb0b75;
    BLE_CHECK(capture(m,r,5,out,error)==ERROR && out.pdu==original);
    fixture(m,r);m.put(0x622,2,0x0602);m.put(0x624,2,0xffff);
    BLE_CHECK(capture(m,r,5,out,error)==READY && out.pdu.size()==8);
    fixture(m,r);m.put(0x622,2,0x2502);
    BLE_CHECK(capture(m,r,5,out,error)==READY && out.pdu.size()==39);

    Scan scan;scan_fixture(m);
    BLE_CHECK(capture_scan(m,5,scan,error)==READY && error.empty());
    BLE_CHECK(scan.event_index==5 && scan.control==0x3ffb043a && scan.link==10);
    BLE_CHECK(scan.threshold==1 && scan.channel==39 && scan.automatic_channel);
    BLE_CHECK(scan.window_us==100000 && m.writes==0);
    m.put(0x454,2,80);
    BLE_CHECK(capture_scan(m,5,scan,error)==READY && scan.window_us==50000);
    m.put(0x454,2,0);m.put(0x44a,2,37);
    BLE_CHECK(capture_scan(m,5,scan,error)==READY && scan.window_us==100000 &&
              scan.channel==37 && !scan.automatic_channel);
    const u32 scan_mutations[][3]={
        {0x14,4,0x043a0001},{0x14,4,0x043b0002},{0x14,4,0xfffe0002},
        {0x43a,2,9},{0x43e,2,0x100},{0x440,2,0},{0x442,2,0},
        {0x444,2,0},{0x446,2,0x155},{0x448,2,1},{0x448,2,4},
        {0x448,2,0x100},{0x44a,2,36},{0x44a,2,40},{0x44a,2,0x8125},
        {0x44e,2,160},{0x44e,2,0x8000},{0x44e,2,0xc001},{0x454,2,0x4000}
    };
    for(unsigned i=0;i<sizeof scan_mutations/sizeof scan_mutations[0];++i) {
        scan_fixture(m);m.put(scan_mutations[i][0],scan_mutations[i][1],scan_mutations[i][2]);m.writes=0;
        BLE_CHECK(capture_scan(m,5,scan,error)==ERROR && !error.empty());
        BLE_CHECK(scan.channel==37 && scan.window_us==100000 && m.writes==0);
    }
    scan_fixture(m);m.failed=0x3ffb044e;
    BLE_CHECK(capture_scan(m,5,scan,error)==ERROR && scan.channel==37);
    scan_fixture(m);m.put(0x14,4,2);
    BLE_CHECK(capture_scan(m,5,scan,error)==EMPTY && scan.channel==37);
    /* Actual SDK5.3.6 passive scan publication at PC4008ccc0: HCI100ms
     * interval/window becomes156 native slots after the scheduler margin,
     * with interrupt threshold2 and automatic primary-channel rotation. */
    scan_fixture(m);m.put(0x43a,2,0xf208);m.put(0x43e,2,0x200a);
    m.put(0x44e,2,0x809c);m.put(0x454,2,0x9c);m.put(0x492,2,0x2505);
    BLE_CHECK(capture_scan(m,5,scan,error)==READY && scan.threshold==2 && scan.window_us==97500);

    /* Bluetooth SIG Core6.0 Vol6 PartC section2.1.1 sample data.
     * Compare the complete physical packet to independently published bits,
     * including CRC's MSB-first serialization and channel38 whitening.
     * bluetooth.com/wp-content/uploads/Files/Specification/HTML/Core-60/
     * out/en/low-energy-controller/sample-data.html */
    Advertising sample;sample.channel_map=7;sample.access_address=0x8e89bed6;
    sample.crc_init=0x555555;sample.pdu=hex("4209a6a5a4a3a2c1010203");
    Bytes packet="unchanged";
    BLE_CHECK(encode(sample,38,packet,error));
    BLE_CHECK(packet==hex("aad6be898e94cce285fd7d434e1aa7acefcfa5"));
    Bytes channel37,channel39;
    BLE_CHECK(encode(sample,37,channel37,error) && encode(sample,39,channel39,error));
    BLE_CHECK(channel37!=packet && channel39!=packet && channel37!=channel39);
    Bytes decoded="unchanged";
    BLE_CHECK(decode(38,packet,decoded,error) && decoded==sample.pdu);
    BLE_CHECK(decode(37,channel37,decoded,error) && decoded==sample.pdu);
    BLE_CHECK(decode(39,channel39,decoded,error) && decoded==sample.pdu);
    for(size_t cut=0;cut<packet.size();++cut)
        BLE_CHECK(!decode(38,packet.substr(0,cut),decoded,error) && decoded==sample.pdu);
    for(size_t i=0;i<packet.size();++i)for(unsigned bit=0;bit<8;++bit) {
        Bytes corrupt=packet;corrupt[i]^=char(1u<<bit);
        BLE_CHECK(!decode(38,corrupt,decoded,error) && decoded==sample.pdu);
    }
    BLE_CHECK(!decode(37,packet,decoded,error) && decoded==sample.pdu);
    BLE_CHECK(!decode(39,packet,decoded,error) && decoded==sample.pdu);
    BLE_CHECK(!decode(36,packet,decoded,error) && decoded==sample.pdu);
    BLE_CHECK(!decode(40,packet,decoded,error) && decoded==sample.pdu);
    BLE_CHECK(!decode(38,packet+Bytes(1,0),decoded,error) && decoded==sample.pdu);
    const Bytes saved=packet;
    BLE_CHECK(!encode(sample,36,packet,error) && packet==saved);
    BLE_CHECK(!encode(sample,40,packet,error) && packet==saved);
    sample.channel_map=1;
    BLE_CHECK(!encode(sample,38,packet,error) && packet==saved);
    sample.channel_map=7;sample.pdu[1]=8;
    BLE_CHECK(!encode(sample,38,packet,error) && packet==saved);
    sample.pdu[1]=9;sample.pdu[0]=3;
    BLE_CHECK(!encode(sample,38,packet,error) && packet==saved);
    sample.pdu[0]=2;sample.crc_init=0;
    BLE_CHECK(!encode(sample,38,packet,error) && packet==saved);

    fixture(m,r);Transmitter tx;AirLog air;tx.set_air(&air);
    BLE_CHECK(tx.next_event()==~u64(0) && !tx.due(0));
    tx.note_write(0x3ffb0040,4,379748);
    BLE_CHECK(tx.next_event()==~u64(0));
    tx.note_write(0x3ffb0014,2,379748); // type alone does not publish a pointer
    BLE_CHECK(tx.due(379748));
    BLE_CHECK(tx.advance(m,r,379748,1879,error) && tx.next_event()==~u64(0));
    tx.note_write(0x3ffb0016,2,379748);
    BLE_CHECK(tx.advance(m,r,379748,1879,error));
    BLE_CHECK(tx.next_event()==380994 && !tx.due(380993));
    BLE_CHECK(tx.advance(m,r,380993,3124,error) && air.frames.empty());
    BLE_CHECK(tx.advance(m,r,380994,3125,error) && tx.next_event()==381218);
    BLE_CHECK(tx.advance(m,r,381217,3348,error) && air.frames.empty());
    BLE_CHECK(tx.advance(m,r,381218,3349,error) && air.frames.size()==1);
    BLE_CHECK(tx.transmissions()==1 && tx.events()==0 && r[0x3ff71210]==0);
    BLE_CHECK(air.frames[0].channel==37 && air.frames[0].frequency_mhz==2402);
    BLE_CHECK(air.frames[0].started_us==380994 && air.frames[0].finished_us==381218);
    BLE_CHECK(air.frames[0].pdu==original && air.frames[0].packet.size()==28);
    BLE_CHECK(tx.next_event()==381368);
    r[0x3ff71210]=0x100; // unrelated pending status survives completion
    BLE_CHECK(tx.advance(m,r,381966,4097,error));
    BLE_CHECK(air.frames.size()==3 && tx.transmissions()==3 && tx.events()==1);
    BLE_CHECK(air.frames[1].channel==38 && air.frames[1].frequency_mhz==2426);
    BLE_CHECK(air.frames[1].started_us==381368 && air.frames[1].finished_us==381592);
    BLE_CHECK(air.frames[2].channel==39 && air.frames[2].frequency_mhz==2480);
    BLE_CHECK(air.frames[2].started_us==381742 && air.frames[2].finished_us==381966);
    BLE_CHECK(r[0x3ff71210]==0x108 && tx.next_event()==~u64(0));
    u32 entry=0;m.read(0x3ffb0014,4,entry,false);
    BLE_CHECK(entry==0x03e00002); // no guessed scheduler-status writeback
    BLE_CHECK(tx.advance(m,r,900000,522131,error) && air.frames.size()==3);

    tx.reset();air.frames.clear();fixture(m,r);
    tx.note_write(0x3ffb0014,4,100);
    BLE_CHECK(tx.advance(m,r,100,3125,error) && tx.next_event()==324);
    BLE_CHECK(tx.advance(m,r,324,3349,error) && air.frames.size()==1); // reset retains adapter
    m.put(0x14,2,0);tx.note_write(0x3ffb0014,2,325);
    BLE_CHECK(tx.advance(m,r,325,3350,error) && tx.next_event()==~u64(0));
    BLE_CHECK(tx.advance(m,r,100000,103025,error) && air.frames.size()==1 && tx.events()==0);
    BLE_CHECK(r[0x3ff71210]==0);

    tx.reset();air.frames.clear();fixture(m,r);m.put(0x3f2,2,2);
    tx.note_write(0x3ffb0014,4,100);
    BLE_CHECK(tx.advance(m,r,100,3126,error) && tx.next_event()==10099); // current slot passed
    BLE_CHECK(tx.advance(m,r,10323,13349,error));
    BLE_CHECK(air.frames.size()==1 && air.frames[0].channel==38 && tx.events()==1);
    BLE_CHECK(r[0x3ff71210]==8);

    tx.reset();fixture(m,r);air.frames.clear();
    tx.note_write(0x3ffb0014,4,0);
    BLE_CHECK(tx.advance(m,r,0,0,error) && tx.next_event()==3125);
    m.put(0x18,4,0x03e00002);tx.note_write(0x3ffb0018,4,1);
    BLE_CHECK(!tx.advance(m,r,1,1,error) && error.find("overlapping")!=std::string::npos);
    BLE_CHECK(air.frames.empty() && tx.events()==0);
    tx.reset();BLE_CHECK(tx.next_event()==~u64(0));
    fixture(m,r);m.put(0x622,2,0x1200);tx.note_write(0x3ffb0014,4,1);
    BLE_CHECK(!tx.advance(m,r,1,1,error) && air.frames.empty());
    tx.reset();fixture(m,r);tx.note_write(0x3ffb0014,4,~u64(0)-100);
    BLE_CHECK(!tx.advance(m,r,~u64(0)-100,0,error) && air.frames.empty());
    tx.reset();tx.set_air(0);fixture(m,r);m.put(0x3f2,2,1);
    tx.note_write(0x3ffb0014,4,0);
    BLE_CHECK(tx.advance(m,r,0,3125,error) && tx.advance(m,r,224,3349,error));
    BLE_CHECK(tx.events()==1 && tx.transmissions()==1 && r[0x3ff71210]==8);

    EspBleAdvertisingAcceptance accepted;Transmitter periodic;periodic.set_air(&accepted);
    fixture(m,r);
    for(unsigned event=0;event<3;++event) {
        const u64 at=event*100000;
        periodic.note_write(0x3ffb0014,4,at);
        BLE_CHECK(periodic.advance(m,r,at,3125+at,error));
        BLE_CHECK(periodic.advance(m,r,at+972,4097+at,error));
        BLE_CHECK(!accepted.failed() && accepted.passed()==(event==2));
    }
    BLE_CHECK(accepted.packets()==9 && accepted.events()==3);
    periodic.reset();BLE_CHECK(accepted.failed() && !accepted.passed());
    Frame good;good.channel=37;good.frequency_mhz=2402;
    good.started_us=1000;good.finished_us=1224;good.pdu=original;
    Advertising expected;expected.channel_map=7;expected.access_address=0x8e89bed6;
    expected.crc_init=0x555555;expected.pdu=original;
    BLE_CHECK(encode(expected,37,good.packet,error));
    EspBleAdvertisingAcceptance empty;empty.controller_reset();
    BLE_CHECK(!empty.passed() && !empty.failed());
    empty.transmit(good);BLE_CHECK(!empty.passed() && !empty.failed() && empty.packets()==1);
    empty.transmit(good);BLE_CHECK(empty.failed()); // cannot repeat a channel as another event
    for(unsigned bad=0;bad<6;++bad) {
        EspBleAdvertisingAcceptance validator;Frame changed=good;
        if(bad==0)changed.channel=38;
        if(bad==1)changed.frequency_mhz=2412;
        if(bad==2)changed.pdu[2]^=1;
        if(bad==3)changed.packet[27]^=1;
        if(bad==4)++changed.finished_us;
        if(bad==5)changed.finished_us=changed.started_us-1;
        validator.transmit(changed);
        BLE_CHECK(validator.failed() && !validator.passed() && validator.packets()==0);
    }
    EspBleAdvertisingAcceptance spacing;spacing.transmit(good);
    Frame second=good;second.channel=38;second.frequency_mhz=2426;
    second.started_us=1375;second.finished_us=1599;
    BLE_CHECK(encode(expected,38,second.packet,error));
    spacing.transmit(second);BLE_CHECK(spacing.failed());

    Transmitter scanner;AirLog rxair;scanner.set_air(&rxair);
    scan_fixture(m);r.clear();r[0x3ff7122c]=0x948;
    scanner.note_write(0x3ffb0016,2,0);
    BLE_CHECK(scanner.receive(37,good.packet,-40,0,error)==EMPTY);
    BLE_CHECK(scanner.advance(m,r,0,3125,error) && scanner.scanning());
    BLE_CHECK(scanner.receive_channel()==37 && scanner.next_event()==100000);
    const Bytes before_rx=m.data;const unsigned before_writes=m.writes;
    BLE_CHECK(scanner.receive(38,good.packet,-40,0,error)==EMPTY);
    Bytes corrupt=good.packet;corrupt[10]^=1;
    BLE_CHECK(scanner.receive(37,corrupt,-40,0,error)==EMPTY);
    BLE_CHECK(scanner.receive(37,good.packet,-128,0,error)==EMPTY);
    BLE_CHECK(scanner.receive(37,good.packet,-40,99999,error)==EMPTY);
    BLE_CHECK(m.data==before_rx && m.writes==before_writes);
    BLE_CHECK(scanner.receive(37,good.packet,-40,0,error)==READY && scanner.next_event()==224);
    BLE_CHECK(scanner.receive(37,good.packet,-40,1,error)==EMPTY);
    BLE_CHECK(scanner.advance(m,r,223,3348,error) && scanner.receptions()==0 && m.data==before_rx);
    BLE_CHECK(scanner.advance(m,r,224,3349,error) && scanner.receptions()==1);
    u32 word=0;
    BLE_CHECK(m.read(0x3ffb0948,2,word,false) && word==0x8954);
    BLE_CHECK(m.read(0x3ffb094a,2,word,false) && word==0x5000);
    BLE_CHECK(m.read(0x3ffb094c,2,word,false) && word==0x1202);
    BLE_CHECK(m.read(0x3ffb094e,2,word,false) && word==0x25d8);
    BLE_CHECK(m.data.substr(0x15be,18)==original.substr(2));
    BLE_CHECK(m.read(0x3ffb048e,2,word,false) && word==0x100);
    BLE_CHECK(m.read(0x3ffb043e,2,word,false) && word==0x100a); // threshold preserved
    BLE_CHECK(r[0x3ff7122c]==0x954 && r[0x3ff71210]==2);
    BLE_CHECK(rxair.received_frames.size()==1 && rxair.received_rssi[0]==-40);
    BLE_CHECK(rxair.received_frames[0].pdu==original && rxair.received_frames[0].finished_us==224);
    r[0x3ff71210]=0;
    BLE_CHECK(scanner.receive(37,good.packet,-50,300,error)==READY);
    BLE_CHECK(scanner.advance(m,r,524,3649,error) && scanner.receptions()==2);
    BLE_CHECK(r[0x3ff7122c]==0x960 && r[0x3ff71210]==2);
    BLE_CHECK(m.read(0x3ffb048e,2,word,false) && word==0x200);
    m.put(0x960,2,0x896c);const Bytes owned=m.data;
    BLE_CHECK(scanner.receive(37,good.packet,-50,600,error)==READY);
    BLE_CHECK(scanner.advance(m,r,824,3949,error) && scanner.receptions()==2 && m.data==owned);
    BLE_CHECK(scanner.advance(m,r,100000,103125,error) && !scanner.scanning());
    BLE_CHECK(scanner.scan_events()==1 && scanner.events()==0 && r[0x3ff71210]==10);
    scanner.note_write(0x3ffb0016,2,100000);
    BLE_CHECK(scanner.advance(m,r,100000,103125,error) && scanner.receive_channel()==38);
    BLE_CHECK(m.read(0x3ffb048e,2,word,false) && word==0);
    scanner.cancel();BLE_CHECK(!scanner.scanning() && scanner.next_event()==~u64(0) && scanner.receptions()==2);

    scanner.reset();scan_fixture(m);m.put(0x43e,2,0x200a);r.clear();r[0x3ff7122c]=0x948;
    scanner.note_write(0x3ffb0014,4,0);
    BLE_CHECK(scanner.advance(m,r,0,3125,error));
    BLE_CHECK(scanner.receive(37,good.packet,-40,0,error)==READY);
    BLE_CHECK(scanner.advance(m,r,224,3349,error) && !r[0x3ff71210]);
    BLE_CHECK(scanner.receive(37,good.packet,-40,300,error)==READY);
    BLE_CHECK(scanner.advance(m,r,524,3649,error) && r[0x3ff71210]==2);
    BLE_CHECK(scanner.receive(37,good.packet,-40,600,error)==READY);
    m.put(0x14,2,0);scanner.note_write(0x3ffb0014,2,601);
    const Bytes canceled=m.data;
    BLE_CHECK(scanner.advance(m,r,900,4025,error) && !scanner.scanning() && m.data==canceled);
    BLE_CHECK(scanner.receptions()==2 && scanner.next_event()==~u64(0));
    for(unsigned bad=0;bad<5;++bad) {
        scanner.reset();scan_fixture(m);r.clear();r[0x3ff7122c]=0x948;
        if(bad==0)r[0x3ff7122c]=0x949;
        if(bad==1)m.put(0x948,2,0x7ffa);
        if(bad==2)m.put(0x950,2,0xfff8);
        if(bad==3)m.put(0x950,2,0x948);
        if(bad==4)m.put(0x950,2,0x43a);
        scanner.note_write(0x3ffb0014,4,0);
        BLE_CHECK(scanner.advance(m,r,0,3125,error));
        BLE_CHECK(scanner.receive(37,good.packet,-40,0,error)==READY);
        const Bytes invalid=m.data;
        BLE_CHECK(!scanner.advance(m,r,224,3349,error) && !error.empty());
        BLE_CHECK(m.data==invalid && scanner.receptions()==0 && !r[0x3ff71210]);
    }
    active_scan_fixture(m);
    BLE_CHECK(capture_scan(m,5,scan,error)==READY && scan.active && scan.request_descriptor==0x3ffb0610);
    for(unsigned bad=0;bad<4;++bad) {
        active_scan_fixture(m);
        if(bad==0)m.put(0x450,2,0);
        if(bad==1)m.put(0x450,2,0x611);
        if(bad==2)m.put(0x610,2,0x618);
        if(bad==3)m.put(0x612,2,0x0c83);
        BLE_CHECK(capture_scan(m,5,scan,error)==ERROR && !error.empty());
    }
    Advertising advertisement;advertisement.channel_map=7;advertisement.access_address=0x8e89bed6;
    advertisement.crc_init=0x555555;advertisement.pdu=original;advertisement.pdu[0]=6;advertisement.pdu[2]=0x66;
    Bytes active_packet,response_packet;
    BLE_CHECK(encode(advertisement,37,active_packet,error));
    Advertising response=advertisement;response.pdu[0]=4;
    BLE_CHECK(encode(response,37,response_packet,error));
    scanner.reset();active_scan_fixture(m);r.clear();r[0x3ff7122c]=0x948;r[0x3ff71224]=0x34;r[0x3ff71228]=0x200;
    rxair.frames.clear();rxair.received_frames.clear();scanner.note_write(0x3ffb0014,4,0);
    BLE_CHECK(scanner.advance(m,r,0,3125,error));
    BLE_CHECK(scanner.receive(37,response_packet,-40,0,error)==EMPTY); // unsolicited response
    BLE_CHECK(scanner.receive(37,active_packet,-40,0,error)==READY);
    BLE_CHECK(scanner.advance(m,r,224,3349,error) && scanner.receptions()==1);
    BLE_CHECK(scanner.next_event()==374 && rxair.frames.empty());
    BLE_CHECK(scanner.advance(m,r,374,3499,error) && scanner.next_event()==550);
    BLE_CHECK(scanner.receive(37,response_packet,-40,400,error)==EMPTY); // request still on air
    BLE_CHECK(scanner.advance(m,r,550,3675,error) && rxair.frames.size()==1 && scanner.transmissions()==1);
    BLE_CHECK(rxair.frames[0].started_us==374 && rxair.frames[0].finished_us==550);
    BLE_CHECK(rxair.frames[0].pdu==hex("030c340000000002660000000002"));
    BLE_CHECK(decode(37,rxair.frames[0].packet,decoded,error) && decoded==rxair.frames[0].pdu);
    BLE_CHECK(scanner.receive(37,response_packet,-40,697,error)==EMPTY);
    BLE_CHECK(scanner.receive(37,response_packet,-40,703,error)==EMPTY);
    BLE_CHECK(scanner.receive(38,response_packet,-40,700,error)==EMPTY);
    Advertising wrong=response;wrong.pdu[2]^=1;Bytes wrong_packet;
    BLE_CHECK(encode(wrong,37,wrong_packet,error));
    BLE_CHECK(scanner.receive(37,wrong_packet,-40,700,error)==EMPTY);
    wrong=response;wrong.pdu[0]=0x44;
    BLE_CHECK(encode(wrong,37,wrong_packet,error));
    BLE_CHECK(scanner.receive(37,wrong_packet,-40,700,error)==EMPTY); // address type mismatch
    wrong_packet=response_packet;wrong_packet[wrong_packet.size()-1]^=1;
    BLE_CHECK(scanner.receive(37,wrong_packet,-40,700,error)==EMPTY);
    BLE_CHECK(scanner.receive(37,response_packet,-40,700,error)==READY && scanner.next_event()==924);
    BLE_CHECK(scanner.advance(m,r,924,4049,error) && scanner.receptions()==2);
    BLE_CHECK(rxair.received_frames.size()==2 && rxair.received_frames[1].pdu==response.pdu);
    BLE_CHECK(m.read(0x3ffb0958,2,word,false) && word==0x1204);
    BLE_CHECK(scanner.receive(37,response_packet,-40,1000,error)==EMPTY); // response is not reusable

    // A lost response times out normally. Two failures increase backoff;
    // the next advertisement is received without transmitting a request.
    scanner.reset();active_scan_fixture(m);r[0x3ff7122c]=0x948;rxair.frames.clear();
    scanner.note_write(0x3ffb0014,4,0);BLE_CHECK(scanner.advance(m,r,0,3125,error));
    for(unsigned i=0;i<4;++i) {
        const u64 now=u64(i)*1000;
        BLE_CHECK(scanner.receive(37,active_packet,-40,now,error)==READY);
        BLE_CHECK(scanner.advance(m,r,now+999,now+4124,error));
        BLE_CHECK(rxair.frames.size()==(i==0?1:i<3?2:3));
    }
    BLE_CHECK(scanner.receptions()==4 && scanner.next_event()==100000);
    // Cancellation between reception and request must cancel its deadline
    // and leave the next scan able to request again (no backoff underflow).
    scanner.reset();active_scan_fixture(m);r[0x3ff7122c]=0x948;rxair.frames.clear();
    scanner.note_write(0x3ffb0014,4,0);BLE_CHECK(scanner.advance(m,r,0,3125,error));
    BLE_CHECK(scanner.receive(37,active_packet,-40,0,error)==READY);
    BLE_CHECK(scanner.advance(m,r,224,3349,error));
    m.put(0x14,2,0);scanner.note_write(0x3ffb0014,2,300);
    BLE_CHECK(scanner.advance(m,r,300,3425,error) && scanner.next_event()==~u64(0));
    m.put(0x14,4,0x043a0002);scanner.note_write(0x3ffb0014,4,1000);
    BLE_CHECK(scanner.advance(m,r,1000,3125,error) && scanner.receive_channel()==38);
    Bytes next_channel;
    BLE_CHECK(encode(advertisement,38,next_channel,error));
    BLE_CHECK(scanner.receive(38,next_channel,-40,1000,error)==READY);
    BLE_CHECK(scanner.advance(m,r,1550,3675,error) && rxair.frames.size()==1);
    // Passive scanning accepts scannable advertisements but never requests
    // their scan data. The encoder remains strict about PDU header/length.
    scanner.reset();scan_fixture(m);r[0x3ff7122c]=0x948;rxair.frames.clear();
    scanner.note_write(0x3ffb0014,4,0);BLE_CHECK(scanner.advance(m,r,0,3125,error));
    BLE_CHECK(scanner.receive(37,active_packet,-40,0,error)==READY);
    BLE_CHECK(scanner.advance(m,r,999,4124,error) && rxair.frames.empty());
    for(unsigned type=0;type<8;++type) {
        Advertising p=advertisement;p.pdu[0]=char(type);Bytes encoded;
        const bool supported=type==0 || type==2 || type==4 || type==6;
        BLE_CHECK(encode(p,37,encoded,error)==supported);
        if(supported)BLE_CHECK(decode(37,encoded,decoded,error) && decoded==p.pdu);
    }
    // Captured SDK ADV_IND/SCAN_RSP descriptor ring. The hardware handles
    // requests; the controller still receives CONNECT_IND through normalDMA.
    connectable_fixture(m,r);
    BLE_CHECK(capture(m,r,5,out,error)==READY && out.pdu[0]==0);
    for(unsigned bad=0;bad<5;++bad) {
        connectable_fixture(m,r);
        if(bad==0)m.put(0x620,2,0x619);
        if(bad==1)m.put(0x618,2,0x618);
        if(bad==2)m.put(0x61a,2,0x0602);
        if(bad==3)m.put(0x61a,2,0x0504);
        if(bad==4)m.put(0x61c,2,0xffff),m.put(0x61a,2,0x0804);
        BLE_CHECK(capture(m,r,5,out,error)==ERROR && !error.empty());
    }
    Advertising request=advertisement;
    request.pdu=hex("030c665544332202340000000002");Bytes request_packet;
    BLE_CHECK(encode(request,37,request_packet,error));
    Advertising connect=request;
    connect.pdu=hex("05226655443322023400000000027083329a56341201000018000000c800ffffffff1f05");
    Bytes connect_packet;
    BLE_CHECK(encode(connect,37,connect_packet,error) && connect_packet.size()==44);
    BLE_CHECK(decode(37,connect_packet,decoded,error) && decoded==connect.pdu);
    connectable_fixture(m,r);tx.reset();tx.set_air(&air);air.frames.clear();air.received_frames.clear();
    tx.note_write(0x3ffb0014,4,0);
    BLE_CHECK(tx.advance(m,r,0,3125,error) && tx.next_event()==224);
    BLE_CHECK(tx.advance(m,r,224,3349,error) && air.frames.size()==1 && tx.next_event()==377);
    BLE_CHECK(tx.receive(37,request_packet,-40,371,error)==EMPTY);
    BLE_CHECK(tx.receive(37,request_packet,-40,377,error)==EMPTY);
    BLE_CHECK(tx.receive(38,request_packet,-40,374,error)==EMPTY);
    wrong=request;wrong.pdu[8]^=1;
    BLE_CHECK(encode(wrong,37,wrong_packet,error));
    BLE_CHECK(tx.receive(37,wrong_packet,-40,374,error)==EMPTY);
    wrong=request;wrong.pdu[0]=char(0x83);
    BLE_CHECK(encode(wrong,37,wrong_packet,error));
    BLE_CHECK(tx.receive(37,wrong_packet,-40,374,error)==EMPTY);
    wrong_packet=request_packet;wrong_packet[wrong_packet.size()-1]^=1;
    BLE_CHECK(tx.receive(37,wrong_packet,-40,374,error)==EMPTY);
    BLE_CHECK(tx.receive(37,request_packet,-40,374,error)==READY && tx.next_event()==550);
    BLE_CHECK(tx.advance(m,r,550,3675,error) && tx.receptions()==1 && tx.next_event()==700);
    BLE_CHECK(r[0x3ff7122c]==0x948 && !r[0x3ff71210]); // hardware-handled request
    BLE_CHECK(tx.advance(m,r,700,3825,error) && tx.next_event()==828);
    BLE_CHECK(tx.advance(m,r,828,3953,error) && air.frames.size()==2);
    BLE_CHECK(air.frames[1].pdu==hex("0406340000000002") && air.frames[1].channel==37);
    BLE_CHECK(air.frames[1].started_us==700 && air.frames[1].finished_us==828 && tx.next_event()==978);
    BLE_CHECK(decode(37,air.frames[1].packet,decoded,error) && decoded==air.frames[1].pdu);
    BLE_CHECK(tx.events()==0 && tx.transmissions()==2 && air.received_frames.size()==1);
    connectable_fixture(m,r);tx.reset();air.frames.clear();air.received_frames.clear();
    tx.note_write(0x3ffb0014,4,0);BLE_CHECK(tx.advance(m,r,0,3125,error));
    BLE_CHECK(tx.advance(m,r,224,3349,error));
    BLE_CHECK(tx.receive(37,connect_packet,-40,374,error)==READY && tx.next_event()==726);
    BLE_CHECK(tx.advance(m,r,726,3851,error) && tx.events()==1 && tx.receptions()==1);
    BLE_CHECK(tx.next_event()==~u64(0) && tx.transmissions()==1 && r[0x3ff71210]==8);
    BLE_CHECK(r[0x3ff7122c]==0x954 && air.received_frames.size()==1);
    BLE_CHECK(m.read(0x3ffb0948,2,word,false) && word==0x8954);
    BLE_CHECK(m.read(0x3ffb094a,2,word,false) && word==0x4800);
    BLE_CHECK(m.read(0x3ffb094c,2,word,false) && word==0x2205);
    BLE_CHECK(m.read(0x3ffb0434,2,word,false) && word==0x100);
    BLE_CHECK(m.data.substr(0x15be,34)==connect.pdu.substr(2));
    BLE_CHECK(tx.receive(37,connect_packet,-40,800,error)==EMPTY);
    connectable_fixture(m,r);tx.reset();tx.note_write(0x3ffb0014,4,0);
    BLE_CHECK(tx.advance(m,r,0,3125,error) && tx.advance(m,r,224,3349,error));
    BLE_CHECK(tx.receive(37,connect_packet,-40,374,error)==READY);
    m.put(0x14,2,0);tx.note_write(0x3ffb0014,2,400);const Bytes abandoned=m.data;
    BLE_CHECK(tx.advance(m,r,726,3851,error) && tx.receptions()==0 && m.data==abandoned);
    connectable_fixture(m,r);tx.reset();air.frames.clear();tx.note_write(0x3ffb0014,4,0);
    BLE_CHECK(tx.advance(m,r,0,3125,error) && tx.advance(m,r,1431,4556,error));
    BLE_CHECK(tx.events()==1 && tx.transmissions()==3 && air.frames.size()==3 && r[0x3ff71210]==8);
    BLE_CHECK(air.frames[1].channel==38 && air.frames[1].started_us==527);
    BLE_CHECK(air.frames[2].channel==39 && air.frames[2].started_us==1054);
    connectable_fixture(m,r);tx.reset();tx.note_write(0x3ffb0014,4,0);
    BLE_CHECK(tx.advance(m,r,0,3125,error) && tx.advance(m,r,224,3349,error));
    m.put(0x948,2,0x8954);const Bytes full_ring=m.data;
    BLE_CHECK(tx.receive(37,connect_packet,-40,374,error)==READY);
    BLE_CHECK(tx.advance(m,r,726,3851,error) && m.data==full_ring && tx.receptions()==0);
    BLE_CHECK(tx.next_event()==727 && !r[0x3ff71210]);
    BLE_CHECK(tx.advance(m,r,727,3852,error) && tx.next_event()==877);
    connectable_fixture(m,r);m.put(0x3e4,2,0x200a);m.writes=0;
    tx.reset();tx.note_write(0x3ffb0014,4,0);
    BLE_CHECK(!tx.advance(m,r,0,3125,error) && m.writes==0 && error.find("link label")!=std::string::npos);
    connectable_fixture(m,r);tx.reset();const u64 near_end=~u64(0)-300;
    tx.note_write(0x3ffb0014,4,near_end);
    BLE_CHECK(tx.advance(m,r,near_end,3125,error));
    BLE_CHECK(!tx.advance(m,r,near_end+224,3349,error) && error.find("deadline overflow")!=std::string::npos);
#undef BLE_CHECK
    std::printf("ESP32 BLE radio: %d checks passed\n",checks);return checks;
}
#ifdef ESP32_BLE_RADIO_TEST_MAIN
int main(){return esp32_ble_radio_tests()<0?1:0;}
#endif
