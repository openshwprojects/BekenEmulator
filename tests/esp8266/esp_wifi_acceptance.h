#ifndef BK_TEST_ESP_WIFI_ACCEPTANCE_H
#define BK_TEST_ESP_WIFI_ACCEPTANCE_H
#include "esp/esp_machine.h"

/* A real DMA completion must be observed before the guest can recycle it.
 * This monitor uses public device state, never firmware-private RAM globals. */
class EspWifiRxMonitor {
    enum State { IDLE, WAIT_DMA, WAIT_RECYCLE, CONTINUING, COMPLETE, FAILED } state_;
    u64 baseline_,last_instructions_,last_us_,continued_instructions_,continued_us_;
    unsigned resets_;
    u32 descriptor_,capacity_;
    esp::Chip chip_;
    bool received_,recycled_;
    std::string error_;
public:
    struct Observation {
        Observation():received(0),instructions(0),microseconds(0),resets(0),
            eof(0),flags(0),raw_events(0) {}
        u64 received,instructions,microseconds;
        unsigned resets;
        u32 eof,flags,raw_events;
    };
    explicit EspWifiRxMonitor(esp::Chip chip=esp::CHIP_ESP8266):state_(IDLE),baseline_(0),last_instructions_(0),last_us_(0),
        continued_instructions_(0),continued_us_(0),resets_(0),descriptor_(0),capacity_(0),
        chip_(chip),received_(false),recycled_(false) {}
    void reject(const std::string &error) {state_=FAILED;error_=error;}
    void arm(const Observation &sample) {
        if(state_!=IDLE){reject("Wi-Fi RX acceptance was armed more than once");return;}
        if(sample.received==~u64(0)){reject("Wi-Fi RX count cannot advance");return;}
        state_=WAIT_DMA;baseline_=sample.received;resets_=sample.resets;
        last_instructions_=sample.instructions;last_us_=sample.microseconds;
    }
    void observe(const Observation &sample) {
        if(state_==IDLE || state_==FAILED)return;
        if(sample.resets!=resets_ || sample.instructions<last_instructions_ || sample.microseconds<last_us_) {
            reject("reset or clock rollback interrupted Wi-Fi RX acceptance");return;
        }
        last_instructions_=sample.instructions;last_us_=sample.microseconds;
        if(sample.received<baseline_ || sample.received>baseline_+1) {
            reject("Wi-Fi RX count differs from the single injected frame");return;
        }
        const bool idf_dma=(chip_==esp::CHIP_ESP32 || chip_==esp::CHIP_ESP32S3);
        const u32 min_desc=chip_==esp::CHIP_ESP32S3?0x3fc88000u:(chip_==esp::CHIP_ESP32?0x3ffae000u:0x3ffe0000u);
        const u32 max_desc=chip_==esp::CHIP_ESP32S3?0x3fcffff4u:0x3ffffff4u;
        const u32 rx_event=chip_==esp::CHIP_ESP32S3?0x4000u:(chip_==esp::CHIP_ESP32?4u:(1u<<8));
        if(state_==WAIT_DMA) {
            if(sample.received==baseline_)return;
            capacity_=sample.flags&4095;
            if(sample.eof<min_desc || sample.eof>max_desc || (sample.eof&3) ||
               !(sample.flags&0x40000000u) || !capacity_ ||
               (idf_dma && (sample.flags&0x80000000u)) ||
               !((sample.flags>>12)&4095) || ((sample.flags>>12)&4095)>capacity_) {
                reject("new Wi-Fi RX completion did not publish a valid EOF descriptor");return;
            }
            descriptor_=sample.eof;received_=true;state_=WAIT_RECYCLE;return;
        }
        if(sample.received!=baseline_+1) {
            reject("completed Wi-Fi RX count was lost");return;
        }
        if(state_==WAIT_RECYCLE) {
            if(sample.eof!=descriptor_ || (sample.flags&4095)!=capacity_) {
                reject("Wi-Fi RX completion descriptor was replaced before recycling");return;
            }
            if((sample.flags&0x40000000u) || ((sample.flags>>12)&4095)!=capacity_ ||
               (idf_dma && !(sample.flags&0x80000000u)) ||
               (sample.raw_events&rx_event))return;
            recycled_=true;state_=CONTINUING;
            continued_instructions_=sample.instructions;continued_us_=sample.microseconds;
        }
        if(state_==CONTINUING && sample.instructions-continued_instructions_>=100000 &&
           sample.microseconds-continued_us_>=10000)state_=COMPLETE;
    }
    bool armed() const {return state_!=IDLE;}
    bool received() const {return received_;}
    bool recycled() const {return recycled_;}
    bool complete() const {return state_==COMPLETE;}
    bool failed() const {return state_==FAILED;}
    bool needs_descriptor() const {return state_==WAIT_DMA || state_==WAIT_RECYCLE;}
    const std::string &error() const {return error_;}
};

/* A deterministic isolated radio fixture. The guest's first probe request
 * selects its station address; a softAP beacon selects a probe request instead.
 * Only public over-the-air management fields are used, never dump credentials.
 * Delivery waits for actual TX completion, an idle MAC, and a 10us turnaround.
 * Channel1 is the explicit test radio channel, not inferred hardware tuning. */
class EspWifiRxAcceptance:public Esp8266WifiDma::Air {
public:
    struct TxObservation {
        Bytes bytes;
        u64 microseconds;
        unsigned length,rate,queue;
    };
private:
    EspMachine &machine_;
    EspWifiRxMonitor monitor_;
    Bytes response_,first_frame_,first_probe_frame_,beacon_;
    bool selected_,injected_,require_reply_,reply_seen_;
    u64 tx_baseline_,after_us_,injected_us_,reply_tx_baseline_;
    u64 received_us_,recycled_us_;
    std::vector<TxObservation> post_injection_tx_;
    unsigned resets_;

    static bool management_ssid(const Bytes &frame,size_t offset,Bytes &ssid) {
        if(frame.size()<offset)return false;
        bool found=false;
        for(size_t at=offset;at<frame.size();) {
            if(frame.size()-at<2)return false;
            const unsigned id=u8(frame[at]),length=u8(frame[at+1]);
            if(frame.size()-at-2<length)return false;
            if(id==0) {
                if(found || length>32)return false;
                ssid=frame.substr(at,2+length);found=true;
            }
            at+=2+length;
        }
        return found;
    }
    EspWifiRxMonitor::Observation snapshot() const {
        EspWifiRxMonitor::Observation sample;
        sample.received=machine_.wifi_receptions();
        sample.instructions=machine_.instructions();
        sample.microseconds=machine_.elapsed_us();sample.resets=machine_.reset_count();
        return sample;
    }
public:
    explicit EspWifiRxAcceptance(EspMachine &machine,bool require_reply=false):machine_(machine),monitor_(machine.chip()),
        selected_(false),injected_(false),require_reply_(require_reply),reply_seen_(false),
        tx_baseline_(0),after_us_(0),injected_us_(0),reply_tx_baseline_(0),
        received_us_(0),recycled_us_(0),resets_(machine.reset_count()) {}
    static bool response_for(const Bytes &request,Bytes &response) {
        if(request.size()<24 || (u8(request[1])&0x43))return false;
        if(u8(request[0])==0x80) {
            if(request.size()<36)return false;
            /* A directed SSID probe exercises the AP's normal management RX
             * path. Parse complete IEs so a truncated/malformed beacon cannot
             * manufacture an otherwise valid test exchange. */
            Bytes ssid;
            if(!management_ssid(request,36,ssid))return false;
            response.assign(24,'\0');response[0]=0x40;
            response.replace(4,6,6,(char)0xff);
            response.replace(10,6,"\x02\x77\x88\x99\xaa\xbb",6);
            response.replace(16,6,6,(char)0xff);
            response[22]=0x10;response[23]=0x32; // isolated probe sequence 0x321
            response+=ssid;
            response.append("\x01\x04\x82\x84\x8b\x96",6);
            return true;
        }
        if(u8(request[0])!=0x40)return false;
        response.assign(36,'\0');response[0]=0x50;
        response.replace(4,6,request.substr(10,6));
        response.replace(10,6,"\x02\x77\x88\x99\xaa\xbb",6);
        response.replace(16,6,response.substr(10,6));
        response[32]=100;response[34]=1; // 100TU beacon interval, ESS capability
        response.append("\0\x08sim-test",10);
        response.append("\x01\x04\x82\x84\x8b\x96\x03\x01\x01",9);
        return true;
    }
    static bool matches_probe_reply(const Bytes &beacon,const Bytes &probe,const Bytes &reply) {
        if(beacon.size()<36 || probe.size()<24 || reply.size()<36 ||
           u8(beacon[0])!=0x80 || u8(probe[0])!=0x40 || u8(reply[0])!=0x50 ||
           (u8(reply[1])&0x47) || (u8(reply[22])&15))return false;
        if(reply.compare(4,6,probe,10,6) || reply.compare(10,6,beacon,10,6) ||
           reply.compare(16,6,beacon,16,6))return false;
        Bytes requested,advertised;
        if(!management_ssid(probe,24,requested) || !management_ssid(reply,36,advertised))return false;
        // Probe responses use the AP's own sequence space, not an echo of
        // the request. The caller additionally requires post-injection TX.
        return requested.size()==2 || requested==advertised;
    }
    bool transmit(const Esp8266WifiDma::Frame &frame) {
        if(injected_ && post_injection_tx_.size()<16) {
            TxObservation sample;sample.bytes=frame.bytes.substr(0,256);
            sample.microseconds=machine_.elapsed_us();sample.length=(unsigned)frame.bytes.size();
            sample.rate=frame.rate;sample.queue=frame.queue;
            post_injection_tx_.push_back(sample);
        }
        if(first_frame_.empty())first_frame_=frame.bytes;
        if(first_probe_frame_.empty() && !frame.bytes.empty() &&
           (u8(frame.bytes[0])==0x40 || u8(frame.bytes[0])==0x80))first_probe_frame_=frame.bytes;
        if(injected_ && !reply_seen_ && matches_probe_reply(beacon_,response_,frame.bytes)) {
            reply_seen_=true;reply_tx_baseline_=machine_.wifi_transmissions();
        }
        if(!selected_ && !monitor_.failed() &&
           (!require_reply_ || (!frame.bytes.empty() && u8(frame.bytes[0])==0x80)) &&
           response_for(frame.bytes,response_)) {
            selected_=true;tx_baseline_=machine_.wifi_transmissions();
            if(u8(frame.bytes[0])==0x80)beacon_=frame.bytes;
            after_us_=std::max(machine_.elapsed_us(),frame.air_finished/80)+10;
            resets_=machine_.reset_count();
        }
        return false; // this radio fixture never claims to have sent a MAC ACK
    }
    void observe() {
        if(monitor_.failed())return;
        EspWifiRxMonitor::Observation sample=snapshot();
        if(selected_ && sample.resets!=resets_) {
            monitor_.reject("reset interrupted the radio exchange");return;
        }
        if(selected_ && !injected_ && machine_.wifi_transmissions()>tx_baseline_ &&
           sample.microseconds>=after_us_) {
            u32 tx_state=0;
            if(machine_.chip()==esp::CHIP_ESP8266) {
                if(!machine_.read(0x3ff20410,4,tx_state,false)) {
                    monitor_.reject("cannot read TX state before RX injection");return;
                }
                if(tx_state&15)return;
            }
            monitor_.arm(sample);injected_=true;injected_us_=sample.microseconds;
            Esp8266WifiDma::RxInfo info;info.rate=0;info.channel=1;
            std::string error;
            Esp8266WifiDma::ReceiveResult result=machine_.receive_wifi(response_,info,&error);
            if(result!=Esp8266WifiDma::RX_ACCEPTED) {
                if(error.empty())error="synthetic probe frame was not accepted by RX DMA";
                error+=strf(" (RX result=%u)",(unsigned)result);
                EspMachine::WifiRadioState radio;
                if(machine_.wifi_radio_state(radio))
                    error+=strf(" radio: channel=%u frequency_khz=%u PLL=%u power_blocked=%u tuning=%u calibration_held=%u calibration_pending=%u digital_rx=%u mac_rx=%u generation=%llu",
                        radio.channel,radio.frequency_khz,radio.pll_enabled?1:0,radio.power_blocked?1:0,
                        radio.channel_tuning?1:0,radio.calibration_held?1:0,radio.calibration_pending?1:0,
                        radio.digital_rx_enabled?1:0,radio.mac_rx_enabled?1:0,(unsigned long long)radio.generation);
                if(machine_.chip()==esp::CHIP_ESP32) {
                    u32 bandwidth=0,center=0,sideband=0;
                    if(machine_.read(0x3ff00024,4,bandwidth,false) &&
                       machine_.read(0x3ff5d000,4,center,false) &&
                       machine_.read(0x3ff5cc0c,4,sideband,false))
                        error+=strf(" RF registers: bandwidth=%08x HT20_center=%08x sideband=%08x",
                            bandwidth,center,sideband);
                }
                monitor_.reject(error);return;
            }
        }
        if(!injected_)return;
        if(require_reply_ && !probe_replied() && sample.microseconds-injected_us_>=1000000) {
            monitor_.reject("no matching AP probe response within one simulated second");return;
        }
        const esp::Chip chip=machine_.chip();
        const u32 eof_register=chip==esp::CHIP_ESP32S3?0x60033090u:(chip==esp::CHIP_ESP32?0x3ff73090u:0x3ff20014u);
        const u32 evt_register=chip==esp::CHIP_ESP32S3?0x60033c3cu:(chip==esp::CHIP_ESP32?0x3ff73c48u:0x3ff20c1cu);
        if(monitor_.needs_descriptor() && monitor_.received()) {
            if(!machine_.read(eof_register,4,sample.eof,false) ||
               !machine_.read(sample.eof,4,sample.flags,false) ||
               !machine_.read(evt_register,4,sample.raw_events,false)) {
                monitor_.reject("cannot observe completed RX descriptor");return;
            }
        } else if(monitor_.needs_descriptor() && sample.received>0) {
            if(!machine_.read(eof_register,4,sample.eof,false) ||
               (sample.eof && !machine_.read(sample.eof,4,sample.flags,false))) {
                monitor_.reject("cannot observe RX EOF publication");return;
            }
        }
        monitor_.observe(sample);
        if(monitor_.received() && !received_us_)received_us_=sample.microseconds;
        if(monitor_.recycled() && !recycled_us_)recycled_us_=sample.microseconds;
    }
    bool injected() const {return injected_;}
    bool selected() const {return selected_;}
    u64 tx_baseline() const {return tx_baseline_;}
    u64 after_us() const {return after_us_;}
    bool received() const {return monitor_.received();}
    bool recycled() const {return monitor_.recycled();}
    bool probe_replied() const {return reply_seen_ && machine_.wifi_transmissions()>reply_tx_baseline_;}
    bool probe_expected() const {return !beacon_.empty();}
    bool continued() const {return monitor_.complete();}
    bool complete() const {return monitor_.complete() && (!require_reply_ || probe_replied());}
    bool failed() const {return monitor_.failed();}
    const std::string &error() const {return monitor_.error();}
    const Bytes &first_frame() const {return first_frame_;}
    const Bytes &first_probe_frame() const {return first_probe_frame_;}
    const Bytes &injected_frame() const {return response_;}
    u64 injected_us() const {return injected_us_;}
    u64 received_us() const {return received_us_;}
    u64 recycled_us() const {return recycled_us_;}
    const std::vector<TxObservation> &post_injection_tx() const {return post_injection_tx_;}
};
#endif
