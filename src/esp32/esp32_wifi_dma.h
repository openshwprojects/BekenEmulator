#ifndef BK_ESP32_WIFI_DMA_H
#define BK_ESP32_WIFI_DMA_H
#include "esp8266/esp8266_wifi_dma.h"

/* Functional classic-ESP32 legacy MAC DMA. The register/header layout is
 * the existing observed libpp contract; it is not wifi_pkt_rx_ctrl_t, which
 * the driver constructs from the hardware header. Unsupported PHY/security
 * modes remain explicit failures. No firmware-private state is modified. */
namespace esp32_wifi_dma {
typedef std::map<u32,u32> Registers;
Esp8266WifiDma::ReceiveResult receive(XtensaBus &bus,Registers &registers,
    const Bytes &frame,const Esp8266WifiDma::RxInfo &info,u64 now_us,std::string *error);
/* One radio serializes its eight queues in submission order. Descriptor
 * capture is transactional; completion and ACK timeout occur on the virtual
 * PHY clock. EDCA contention and collision/retry policy are not synthesized. */
class Transmitter {
public:
    Transmitter(){reset();}
    void reset();
    bool write(XtensaBus &,Registers &,u32 address,u32 value,
        Esp8266WifiDma::Air *,u64 now_us,std::string *error);
    bool advance(Registers &,Esp8266WifiDma::Air *,u64 now_us);
    bool due(u64 now_us) const {return stage_!=IDLE && now_us>=deadline_;}
    bool pending() const {return stage_!=IDLE;}
    bool next_event(u64 &deadline_us) const {
        if(stage_==IDLE)return false;
        deadline_us=deadline_;return true;
    }
private:
    typedef Esp8266WifiDma Dma;
    struct Pending {Dma::Frame frame;};
    enum Stage {IDLE,ON_AIR,WAIT_ACK};
    Stage stage_;
    u64 deadline_;
    unsigned occupied_;
    Pending current_;
    std::deque<Pending> queue_;
    void begin(Registers &,u64 now_us);
    void finish(Registers &,u64 now_us);
};
}
#endif
