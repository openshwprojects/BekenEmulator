#ifndef BK_TEST_ESP_BLE_ACCEPTANCE_H
#define BK_TEST_ESP_BLE_ACCEPTANCE_H
#include "esp32/esp32_ble_radio.h"

/* Strict air-side acceptance for tests/esp/bt_smoke --advertising using the
 * simulator's default ESP32 public address. Command-complete text alone is
 * insufficient: three complete guest-scheduled advertising events must reach
 * the air adapter without a controller/baseband watchdog reset. */
class EspBleAdvertisingAcceptance:public esp32_ble_radio::Air {
    unsigned packets_;
    u64 last_finished_,event_started_;
    std::string error_;
public:
    EspBleAdvertisingAcceptance():packets_(0),last_finished_(0),event_started_(0){}
    void controller_reset() {
        if(packets_ && error_.empty())error_="BLE controller reset after advertising began";
    }
    void transmit(const esp32_ble_radio::Frame &frame) {
        if(!error_.empty())return;
        static const u8 pdu[]={2,18,0x34,0,0,0,0,2,2,1,6,8,9,'C','o','d','e','x','B','T'};
        const unsigned channel=37+packets_%3;
        if(frame.channel!=channel || frame.frequency_mhz!=(channel==37?2402:channel==38?2426:2480)) {
            error_="BLE advertising channel sequence/frequency mismatch";return;
        }
        if(frame.pdu!=Bytes(reinterpret_cast<const char *>(pdu),sizeof pdu)) {
            error_="BLE advertising address/header/payload mismatch";return;
        }
        esp32_ble_radio::Advertising expected;expected.channel_map=7;
        expected.access_address=0x8e89bed6;expected.crc_init=0x555555;expected.pdu=frame.pdu;
        Bytes packet;std::string why;
        if(!esp32_ble_radio::encode(expected,channel,packet,why) || packet!=frame.packet) {
            error_="BLE physical packet CRC/whitening mismatch";return;
        }
        if(frame.finished_us<frame.started_us ||
           frame.finished_us-frame.started_us!=frame.packet.size()*8 ||
           (packets_ && frame.started_us<last_finished_)) {
            error_="BLE packet airtime or chronological order mismatch";return;
        }
        if(channel==37) {
            if(packets_ && (frame.started_us<event_started_ ||
               frame.started_us-event_started_<100000 || frame.started_us-event_started_>110000)) {
                error_="BLE advertising event interval outside requested100–110ms";return;
            }
            event_started_=frame.started_us;
        } else if(frame.started_us-last_finished_!=150) {
            error_="BLE functional channel-change interval mismatch";return;
        }
        last_finished_=frame.finished_us;++packets_;
    }
    bool passed() const {return error_.empty() && packets_>=9;}
    bool failed() const {return !error_.empty();}
    const std::string &diagnostic() const {return error_;}
    unsigned packets() const {return packets_;}
    unsigned events() const {return packets_/3;}
};
#endif
