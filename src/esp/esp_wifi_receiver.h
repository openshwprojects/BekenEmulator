#ifndef BK_ESP_WIFI_RECEIVER_H
#define BK_ESP_WIFI_RECEIVER_H
#include "esp/esp_machine.h"

/* A bounded virtual peer transmit queue. Serialization happens before RX
 * DMA, so simultaneous host callbacks cannot overwrite an on-air frame.
 * This is an ideal single-peer medium, without collisions or random backoff. */
class EspWifiRxQueue:public EspMachine::ClockedDevice {
public:
    typedef Esp8266WifiDma::ReceiveResult Result;
    typedef Esp8266WifiDma::RxInfo Info;
    class Target {
    public:
        virtual ~Target() {}
        virtual Result filter(const Info &info)=0;
        virtual Result receive(const Bytes &,const Info &,std::string *)=0;
    };
    enum { MAX_FRAMES=64, MAX_BYTES=65536, RETRY_US=16, MAX_WAIT_US=100000 };
    explicit EspWifiRxQueue(Target &target);
    Result enqueue(const Bytes &,const Info &,u64 now,std::string *error=0);
    void hold_until(u64 microseconds);
    void reset(u64 now);
    bool next_event_us(u64 &deadline) const;
    void advance(u64 now);
    size_t pending() const {return frames_.size();}
    size_t pending_bytes() const {return bytes_;}
    u64 received() const {return received_;}
    u64 dropped() const {return dropped_;}
    const std::string &error() const {return error_;}
private:
    struct Frame {Bytes bytes;Info info;u64 expires;};
    Target &target_;
    std::deque<Frame> frames_;
    size_t bytes_;
    u64 available_,deadline_,received_,dropped_;
    std::string error_;
    void pop();
    EspWifiRxQueue(const EspWifiRxQueue &);
    EspWifiRxQueue &operator=(const EspWifiRxQueue &);
};

/* Attach one queue to the machine clock, including WAITI and reset paths. */
class EspWifiReceiver:private EspWifiRxQueue::Target {
public:
    explicit EspWifiReceiver(EspMachine &machine);
    ~EspWifiReceiver();
    EspWifiRxQueue::Result enqueue(const Bytes &frame,const EspWifiRxQueue::Info &info,
                                  std::string *error=0);
    void transmitted(const Esp8266WifiDma::Frame &frame);
    const std::string &error() const {return queue_.error();}
    size_t pending() const {return queue_.pending();}
    u64 dropped() const {return queue_.dropped();}
private:
    EspMachine &machine_;
    EspWifiRxQueue queue_;
    EspWifiRxQueue::Result filter(const EspWifiRxQueue::Info &info);
    EspWifiRxQueue::Result receive(const Bytes &,const EspWifiRxQueue::Info &,std::string *);
    EspWifiReceiver(const EspWifiReceiver &);
    EspWifiReceiver &operator=(const EspWifiReceiver &);
};
#endif
