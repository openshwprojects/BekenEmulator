#include "esp8266/esp_wifi_acceptance.h"
#include <stdio.h>

int esp_wifi_acceptance_tests()
{
    int checks=0;
#define CHECK(x) do {++checks;if(!(x)){printf("[FAIL] ESP Wi-Fi acceptance line %d: %s\n",__LINE__,#x);return -1;}}while(0)
    EspWifiRxMonitor::Observation sample;
    sample.eof=0x3ffe8000;sample.flags=0x80080080;
    EspWifiRxMonitor idle;idle.observe(sample);
    CHECK(!idle.armed() && !idle.complete());
    EspWifiRxMonitor monitor;monitor.arm(sample);
    CHECK(monitor.armed() && !monitor.received());
    sample.flags=0xc0028080;sample.raw_events=1u<<8;
    monitor.observe(sample);
    CHECK(!monitor.received()); // stale EOF without a newly completed RX
    sample.received=1;sample.instructions=100;sample.microseconds=10;
    monitor.observe(sample);
    CHECK(monitor.received() && !monitor.recycled() && !monitor.failed());
    sample.raw_events=0;monitor.observe(sample);
    CHECK(!monitor.recycled()); // IRQ acknowledgement alone does not recycle
    sample.raw_events=1u<<8;sample.flags=0x80080080;monitor.observe(sample);
    CHECK(!monitor.recycled()); // descriptor recycling alone does not acknowledge
    sample.raw_events=0;sample.instructions=200;sample.microseconds=20;
    monitor.observe(sample);
    CHECK(monitor.recycled() && !monitor.complete() && !monitor.needs_descriptor());
    sample.instructions=100199;sample.microseconds=10020;monitor.observe(sample);
    CHECK(!monitor.complete());
    sample.instructions=100200;sample.microseconds=10019;monitor.observe(sample);
    CHECK(monitor.failed()); // time regression cannot be used as elapsed time

    EspWifiRxMonitor success;sample=EspWifiRxMonitor::Observation();
    sample.received=7;success.arm(sample);
    sample.received=8;sample.eof=0x3ffec2b0;sample.flags=0xdf028640;
    sample.raw_events=1u<<8;sample.instructions=500;sample.microseconds=100;
    success.observe(sample);
    CHECK(success.received() && !success.complete());
    sample.flags=0x9f640640;sample.raw_events=0;success.observe(sample);
    CHECK(success.recycled()); // ignored software bits and owner do not matter
    sample.instructions=100500;sample.microseconds=10099;success.observe(sample);
    CHECK(!success.complete());
    sample.microseconds=10100;success.observe(sample);
    CHECK(success.complete() && !success.failed());
    sample.resets=1;success.observe(sample);
    CHECK(!success.complete() && success.failed()); // reset invalidates an old pass

    EspWifiRxMonitor missing;sample=EspWifiRxMonitor::Observation();missing.arm(sample);
    sample.received=1;sample.eof=0x3ffe8000;sample.flags=0x80080080;
    missing.observe(sample);
    CHECK(missing.failed() && !missing.error().empty()); // publication was never observed

    EspWifiRxMonitor replaced;sample=EspWifiRxMonitor::Observation();replaced.arm(sample);
    sample.received=1;sample.eof=0x3ffe8000;sample.flags=0xc0028080;replaced.observe(sample);
    sample.eof+=16;sample.flags=0x80080080;replaced.observe(sample);
    CHECK(replaced.failed() && !replaced.recycled());

    EspWifiRxMonitor length;sample=EspWifiRxMonitor::Observation();length.arm(sample);
    sample.received=1;sample.eof=0x3ffe8000;sample.flags=0xc0028080;length.observe(sample);
    sample.flags=0x80028080;length.observe(sample);
    CHECK(!length.recycled() && !length.complete()); // clearing EOF without returning capacity

    EspWifiRxMonitor overflow;sample=EspWifiRxMonitor::Observation();overflow.arm(sample);
    sample.received=2;overflow.observe(sample);
    CHECK(overflow.failed()); // one injected frame cannot certify two receptions

    EspWifiRxMonitor malformed;sample=EspWifiRxMonitor::Observation();malformed.arm(sample);
    sample.received=1;sample.eof=0x3ffe8001;sample.flags=0xc0028080;malformed.observe(sample);
    CHECK(malformed.failed());
    EspWifiRxMonitor empty;sample=EspWifiRxMonitor::Observation();empty.arm(sample);
    sample.received=1;sample.eof=0x3ffe8000;sample.flags=0xc0000080;empty.observe(sample);
    CHECK(empty.failed()); // an empty EOF cannot represent the injected frame
    EspWifiRxMonitor armed;sample=EspWifiRxMonitor::Observation();armed.arm(sample);armed.arm(sample);
    CHECK(armed.failed());

    Bytes request(24,'\0'),response;request[0]=0x40;
    request.replace(4,6,6,(char)0xff);
    request.replace(10,6,"\x02\x11\x22\x33\x44\x55",6);
    CHECK(EspWifiRxAcceptance::response_for(request,response));
    CHECK(response.size()==55 && u8(response[0])==0x50);
    CHECK(response.substr(4,6)==request.substr(10,6)); // actual station, not a fixture-private MAC
    CHECK(response.substr(10,6)==Bytes("\x02\x77\x88\x99\xaa\xbb",6));
    CHECK(response.substr(16,6)==response.substr(10,6));
    CHECK(response.substr(36,10)==Bytes("\0\x08sim-test",10));
    CHECK(response.substr(52,3)==Bytes("\x03\x01\x01",3));
    request[0]=0x80;CHECK(!EspWifiRxAcceptance::response_for(request,response));
    request[0]=0x40;request[1]=0x40;CHECK(!EspWifiRxAcceptance::response_for(request,response));
    request[1]=1;CHECK(!EspWifiRxAcceptance::response_for(request,response));
    request.resize(23);CHECK(!EspWifiRxAcceptance::response_for(request,response));
    Bytes beacon(36,'\0');beacon[0]=0x80;
    beacon.append("\0\x07test-ap",9);
    beacon.append("\x03\x01\x01",3);
    CHECK(EspWifiRxAcceptance::response_for(beacon,response));
    CHECK(response.size()==39 && u8(response[0])==0x40);
    CHECK(response.substr(4,6)==Bytes(6,(char)0xff));
    CHECK(response.substr(10,6)==Bytes("\x02\x77\x88\x99\xaa\xbb",6));
    CHECK(response.substr(16,6)==Bytes(6,(char)0xff));
    CHECK(response.substr(24,9)==Bytes("\0\x07test-ap",9));
    CHECK(response.substr(33,6)==Bytes("\x01\x04\x82\x84\x8b\x96",6));
    CHECK(u8(response[22])==0x10 && u8(response[23])==0x32);
    beacon.replace(10,6,"\x02\x11\x22\x33\x44\x55",6);
    beacon.replace(16,6,beacon.substr(10,6));
    CHECK(EspWifiRxAcceptance::response_for(beacon,response));
    Bytes reply=beacon;reply[0]=0x50;reply.replace(4,6,response.substr(10,6));
    reply[22]=0xe0;reply[23]=0xab; // AP sequence is independent of our request.
    CHECK(EspWifiRxAcceptance::matches_probe_reply(beacon,response,reply));
    Bytes unrelated=reply;unrelated[0]=0x80;
    CHECK(!EspWifiRxAcceptance::matches_probe_reply(beacon,response,unrelated));
    const unsigned peer_fields[]={4,10,16};
    for(unsigned i=0;i<3;++i) {
        unrelated=reply;unrelated[peer_fields[i]]^=2;
        CHECK(!EspWifiRxAcceptance::matches_probe_reply(beacon,response,unrelated));
    }
    unrelated=reply;unrelated[38]='X';
    CHECK(!EspWifiRxAcceptance::matches_probe_reply(beacon,response,unrelated));
    const unsigned invalid_flags[]={1,2,4,0x40};
    for(unsigned i=0;i<4;++i) {
        unrelated=reply;unrelated[1]=(char)invalid_flags[i];
        CHECK(!EspWifiRxAcceptance::matches_probe_reply(beacon,response,unrelated));
    }
    unrelated=reply;unrelated[22]|=1;
    CHECK(!EspWifiRxAcceptance::matches_probe_reply(beacon,response,unrelated));
    unrelated=reply;unrelated.append("\0\0",2);
    CHECK(!EspWifiRxAcceptance::matches_probe_reply(beacon,response,unrelated));
    unrelated=reply;unrelated.resize(unrelated.size()-1);
    CHECK(!EspWifiRxAcceptance::matches_probe_reply(beacon,response,unrelated));
    unrelated=reply;unrelated.resize(36);
    CHECK(!EspWifiRxAcceptance::matches_probe_reply(beacon,response,unrelated));
    unrelated=reply;unrelated[1]=8; // A valid retransmission is still a reply.
    CHECK(EspWifiRxAcceptance::matches_probe_reply(beacon,response,unrelated));
    Bytes malformed_beacon=beacon;malformed_beacon.resize(beacon.size()-1);
    CHECK(!EspWifiRxAcceptance::response_for(malformed_beacon,response));
    malformed_beacon=beacon;malformed_beacon.append("\0\0",2);
    CHECK(!EspWifiRxAcceptance::response_for(malformed_beacon,response)); // duplicate SSID
    malformed_beacon=beacon;malformed_beacon.resize(36);
    CHECK(!EspWifiRxAcceptance::response_for(malformed_beacon,response)); // no SSID
    malformed_beacon.append("\0\x21",2);malformed_beacon.append(33,'x');
    CHECK(!EspWifiRxAcceptance::response_for(malformed_beacon,response));
    beacon.resize(36);beacon.append("\0\0",2);
    CHECK(EspWifiRxAcceptance::response_for(beacon,response)); // hidden SSID wildcard probe
    CHECK(response.size()==32 && response.substr(24,2)==Bytes("\0\0",2));
    CHECK(EspWifiRxAcceptance::matches_probe_reply(beacon,response,reply)); // wildcard probe
    EspWifiRxMonitor esp32(esp::CHIP_ESP32);sample=EspWifiRxMonitor::Observation();
    esp32.arm(sample);sample.received=1;sample.eof=0x3ffb1000;sample.flags=0x40040080;
    sample.raw_events=4;esp32.observe(sample);
    CHECK(esp32.received() && !esp32.failed());
    sample.flags=0x00080080;sample.raw_events=0;esp32.observe(sample);
    CHECK(!esp32.recycled()); // ESP32 must return ownership as well as the capacity
    sample.flags|=0x80000000u;sample.raw_events=4;esp32.observe(sample);
    CHECK(!esp32.recycled());
    sample.raw_events=0;esp32.observe(sample);
    CHECK(esp32.recycled());
    sample.instructions=100000;sample.microseconds=10000;esp32.observe(sample);
    CHECK(esp32.complete() && !esp32.failed());
    EspWifiRxMonitor premature(esp::CHIP_ESP32);sample=EspWifiRxMonitor::Observation();
    premature.arm(sample);sample.received=1;sample.eof=0x3ffb1000;sample.flags=0xc0040080;
    premature.observe(sample);
    CHECK(premature.failed()); // hardware still owning an alleged completed descriptor
#undef CHECK
    return checks;
}

#ifdef ESP_WIFI_ACCEPTANCE_TEST_MAIN
int main(){int checks=esp_wifi_acceptance_tests();printf("Wi-Fi acceptance checks: %d\n",checks);return checks<0;}
#endif
