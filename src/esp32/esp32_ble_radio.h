#ifndef BK_ESP32_BLE_RADIO_H
#define BK_ESP32_BLE_RADIO_H
#include "arch/xtensa/xtensa_cpu.h"

/* Classic ESP32 RWBLE exchange-memory format. This layer reads hardware
 * descriptors, never the SDK's task state or HCI command buffers. */
namespace esp32_ble_radio {
typedef std::map<u32,u32> Registers;
enum Result { EMPTY, READY, ERROR };
struct Advertising {
    Advertising():event_index(0),control(0),descriptor(0),channel_map(0),
        access_address(0),crc_init(0){}
    unsigned event_index;
    u32 control,descriptor; // absolute exchange-memory addresses
    unsigned channel_map; // bits0..2 select primary channels37..39
    u32 access_address,crc_init;
    Bytes pdu; // unwhitened Link Layer header and payload, without CRC
};
/* Transactional, bounded decode of one scheduler entry. Only the verified
 * legacy nonconnectable advertising format is implemented. Unsupported
 * receive/connection/privacy contracts are explicit errors. */
Result capture(XtensaBus &,const Registers &,unsigned event_index,
               Advertising &,std::string &error);
struct Scan {
    Scan():event_index(0),control(0),request_descriptor(0),link(0),threshold(0),channel(0),
        automatic_channel(false),active(false),window_us(0){}
    unsigned event_index;
    u32 control,request_descriptor;
    unsigned link,threshold,channel;
    bool automatic_channel,active;
    u64 window_us;
};
/* Public-address, unfiltered scanning. The window is decoded from
 * RWBLE's wide625us RX window and maximum event duration fields. */
Result capture_scan(XtensaBus &,unsigned event_index,Scan &,std::string &error);
/* LE1M bitstream packed least-significant-bit first in each octet, including
 * preamble, access address, CRC and channel-dependent whitening. */
bool encode(const Advertising &,unsigned channel,Bytes &packet,std::string &error);
/* Decode a supported legacy advertising-channel PDU and verify its CRC.
 * Invalid input leaves the caller's PDU unchanged. */
bool decode(unsigned channel,const Bytes &packet,Bytes &pdu,std::string &error);
struct Frame {
    Frame():channel(0),frequency_mhz(0),started_us(0),finished_us(0){}
    unsigned channel,frequency_mhz;
    u64 started_us,finished_us;
    Bytes pdu,packet;
};
class Air {
public:
    virtual ~Air(){}
    virtual void transmit(const Frame &)=0;
    virtual void received(const Frame &,int){}
    virtual void controller_reset(){}
};
/* Functional nonconnectable advertising: exact LE1M packet airtime with a
 * deterministic150us channel-change gap. This gap is a model policy, not a
 * claim about ESP32 RF settling timing. Active scanning uses the specified
 *150us inter-frame space; connections remain unsupported. */
class Transmitter {
public:
    Transmitter():air_(0){reset();}
    void reset(); // retains the caller-owned air adapter
    void cancel(); // cancel queued work without resetting counters or the controller
    void set_air(Air *air){air_=air;}
    void note_write(u32 address,unsigned size,u64 now_us);
    bool advance(XtensaBus &,Registers &,u64 now_us,u64 ble_clock_us,std::string &error);
    /* READY queues a physical packet; EMPTY means off-channel, outside a
     * scan window, busy or invalid CRC/PDU. Only DMA faults are fatal. */
    Result receive(unsigned channel,const Bytes &packet,int rssi,u64 now_us,std::string &error);
    bool scanning() const {return stage_==SCAN_WINDOW;}
    unsigned receive_channel() const {return scanning()?channel_:0;}
    u64 next_event() const {
        u64 next=check_at_<deadline_?check_at_:deadline_;
        if(scan_action_us_<next)next=scan_action_us_;
        return rx_deadline_<next?rx_deadline_:next;
    }
    bool due(u64 now_us) const {return next_event()!=~u64(0) && now_us>=next_event();}
    u64 transmissions() const {return transmissions_;}
    u64 events() const {return events_;}
    u64 receptions() const {return receptions_;}
    u64 scan_events() const {return scans_;}
private:
    enum Stage { IDLE,WAIT_START,ON_AIR,CHANNEL_GAP,SCAN_WINDOW,
                 ADV_LISTEN,ADV_RESPONSE_GAP,ADV_RESPONSE_ON_AIR };
    enum ScanPhase { SCAN_IDLE,SCAN_REQ_GAP,SCAN_REQ_ON_AIR,SCAN_RSP_WAIT };
    Air *air_;
    Stage stage_;
    ScanPhase scan_phase_;
    unsigned touched_,published_,channel_;
    u64 check_at_,deadline_,rx_deadline_,transmissions_,events_,receptions_,scans_;
    u64 scan_action_us_,scan_response_at_;
    bool scan_mode_;
    bool rx_response_;
    unsigned received_in_window_;
    unsigned backoff_count_,backoff_limit_,scan_successes_,scan_failures_;
    u32 random_;
    int rx_rssi_;
    Advertising current_;
    Scan scan_;
    Frame frame_,rx_frame_;
    bool begin(u64 now_us,std::string &error);
    bool begin_scan(XtensaBus &,u64 now_us,std::string &error);
    bool finish_receive(XtensaBus &,Registers &,std::string &error);
    bool request_scan(const Registers &,std::string &error);
    bool finish_advertising_channel(Registers &,u64 now_us,std::string &error);
    void finish_scan_attempt(bool success);
};
}
#endif
