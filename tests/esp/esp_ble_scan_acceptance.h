#ifndef BK_TEST_ESP_BLE_SCAN_ACCEPTANCE_H
#define BK_TEST_ESP_BLE_SCAN_ACCEPTANCE_H
#include "esp/esp_machine.h"

/* An independent advertiser sends a public advertisement every10ms,
 * rotating37/38/39 without consulting the guest's channel. Active mode uses
 * ADV_SCAN_IND and answers verified SCAN_REQ with SCAN_RSP. Only physical RX
 * enters the machine; the SDK must produce its own HCI reports and recycle
 * its eight-descriptor ring. Twelve reports and three completed windows are
 * required, including receptions on all three primary advertising channels. */
class EspBleScanAcceptance:public esp32_ble_radio::Air,public EspMachine::ClockedDevice {
    EspMachine &machine_;
    Bytes pdu_,packets_[3],response_pdu_,responses_[3];
    u64 deadline_,response_deadline_,response_started_,last_adv_finished_;
    unsigned attempts_,queued_,received_,channels_;
    unsigned requests_,response_received_,response_channels_,response_channel_,last_adv_channel_;
    bool armed_,reported_,attached_,active_;
    std::string error_;
public:
    explicit EspBleScanAcceptance(EspMachine &machine,bool active=false):machine_(machine),deadline_(~u64(0)),
        response_deadline_(~u64(0)),response_started_(0),last_adv_finished_(0),
        attempts_(0),queued_(0),received_(0),channels_(0),requests_(0),response_received_(0),response_channels_(0),
        response_channel_(0),last_adv_channel_(0),armed_(false),reported_(false),attached_(false),active_(active) {
        static const u8 pdu[]={2,18,0x66,0x55,0x44,0x33,0x22,2,2,1,6,8,9,'C','o','d','e','x','R','X'};
        pdu_.assign(reinterpret_cast<const char *>(pdu),sizeof pdu);
        if(active_)pdu_[0]=6; // ADV_SCAN_IND: nonconnectable, scannable
        const u8 response[]={4,15,0x66,0x55,0x44,0x33,0x22,2,8,9,'C','o','d','e','x','S','R'};
        response_pdu_.assign(reinterpret_cast<const char *>(response),sizeof response);
        esp32_ble_radio::Advertising adv;adv.channel_map=7;adv.access_address=0x8e89bed6;
        adv.crc_init=0x555555;adv.pdu=pdu_;
        for(unsigned i=0;i<3;++i)if(!esp32_ble_radio::encode(adv,37+i,packets_[i],error_))return;
        adv.pdu=response_pdu_;
        for(unsigned i=0;i<3;++i)if(!esp32_ble_radio::encode(adv,37+i,responses_[i],error_))return;
        if(machine_.chip()!=esp::CHIP_ESP32) {error_="BLE scanning requires classic ESP32";return;}
        attached_=machine_.attach_clocked_device(this);
        if(!attached_ || !machine_.set_ble_air(this))error_="Could not attach BLE scan acceptance advertiser";
    }
    ~EspBleScanAcceptance() {
        if(attached_) {machine_.detach_clocked_device(this);machine_.set_ble_air(0);}
    }
    void reset(u64) {
        if(queued_ && error_.empty())error_="Machine reset after BLE scanning began";
        deadline_=response_deadline_=~u64(0);armed_=false;
    }
    void controller_reset() {
        if(queued_ && error_.empty())error_="BLE controller reset after reception began";
    }
    bool next_event_us(u64 &deadline) const {
        deadline=deadline_<response_deadline_?deadline_:response_deadline_;
        return deadline!=~u64(0) && error_.empty();
    }
    void observe(const Bytes &uart,u64 now) {
        if(!armed_ && uart.find("BT_SCAN_COMMAND_ACCEPTED")!=Bytes::npos) {
            armed_=true;deadline_=now+10000;
        }
        if(uart.find(active_?"BT_ACTIVE_SCAN_REPORT_OK":"BT_SCAN_REPORT_OK")!=Bytes::npos)reported_=true;
        if(uart.find("BT_SMOKE_FAIL")!=Bytes::npos && error_.empty())error_="SDK BLE scan fixture reported failure";
    }
    void advance(u64 now) {
        if(!armed_ || !error_.empty())return;
        if(now>=response_deadline_) {
            const u64 expected=response_deadline_;response_deadline_=~u64(0);
            std::string reason;
            if(now>expected+2 || machine_.receive_ble(response_channel_,responses_[response_channel_-37],-40,&reason)!=esp32_ble_radio::READY) {
                error_="BLE scan response was not accepted at its required inter-frame spacing: "+reason;return;
            }
            ++queued_;
        }
        if(now<deadline_)return;
        const unsigned channel=37+attempts_%3;++attempts_;
        std::string reason;
        const esp32_ble_radio::Result result=machine_.receive_ble(channel,packets_[channel-37],-40,&reason);
        if(result==esp32_ble_radio::ERROR)error_=reason;
        else if(result==esp32_ble_radio::READY)++queued_;
        deadline_=now+10000;
    }
    void transmit(const esp32_ble_radio::Frame &frame) {
        if(!error_.empty())return;
        if(!active_) {error_="Passive BLE scan unexpectedly transmitted a packet";return;}
        static const u8 request[]={3,12,0x34,0,0,0,0,2,0x66,0x55,0x44,0x33,0x22,2};
        Bytes decoded;std::string reason;
        if(frame.channel!=last_adv_channel_ || frame.started_us!=last_adv_finished_+150 ||
           frame.finished_us-frame.started_us!=176 ||
           frame.pdu!=Bytes(reinterpret_cast<const char *>(request),sizeof request) ||
           !esp32_ble_radio::decode(frame.channel,frame.packet,decoded,reason) || decoded!=frame.pdu ||
           response_deadline_!=~u64(0)) {
            error_="BLE scan request address/channel/bytes/inter-frame spacing mismatch";return;
        }
        ++requests_;response_channel_=frame.channel;
        response_started_=response_deadline_=frame.finished_us+150;
    }
    void received(const esp32_ble_radio::Frame &frame,int rssi) {
        if(!error_.empty())return;
        const bool response=frame.pdu==response_pdu_;
        if(frame.channel<37 || frame.channel>39 || (frame.pdu!=pdu_ && !(active_ && response)) ||
           frame.packet!=(response?responses_[frame.channel-37]:packets_[frame.channel-37]) || rssi!=-40 ||
           frame.frequency_mhz!=(frame.channel==37?2402:frame.channel==38?2426:2480) ||
           frame.finished_us<frame.started_us || frame.finished_us-frame.started_us!=frame.packet.size()*8) {
            error_="BLE received packet bytes/channel/RSSI/airtime mismatch";return;
        }
        if(response) {
            if(frame.started_us<response_started_ || frame.started_us>response_started_+2) {
                error_="BLE scan response reception has incorrect inter-frame spacing";return;
            }
            ++response_received_;response_channels_|=1u<<(frame.channel-37);
        } else {last_adv_finished_=frame.finished_us;last_adv_channel_=frame.channel;}
        ++received_;channels_|=1u<<(frame.channel-37);
    }
    bool passed() const {return error_.empty() && reported_ && received_>=12 && channels_==7 && machine_.ble_scan_events()>=3 &&
        (!active_ || (requests_>=12 && response_received_>=12 && response_channels_==7));}
    bool failed() const {return !error_.empty();}
    const std::string &diagnostic() const {return error_;}
    unsigned attempts() const {return attempts_;}
    unsigned queued() const {return queued_;}
    unsigned received() const {return received_;}
    unsigned channels() const {return channels_;}
    bool reported() const {return reported_;}
    unsigned requests() const {return requests_;}
    unsigned responses() const {return response_received_;}
};
#endif
