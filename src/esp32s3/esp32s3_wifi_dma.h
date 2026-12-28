#ifndef BK_ESP32S3_WIFI_DMA_H
#define BK_ESP32S3_WIFI_DMA_H
#include "esp8266/esp8266_wifi_dma.h"

/* ESP32-S3 WDEV MAC TX/RX DMA (0x60033000..0x60035fff).
 * Verified against ESP-IDF v4.4.7 esp32s3 libpp and the native revision-0 ROM:
 * - RX Prepends the 48-byte (12-word) hardware wifi_pkt_rx_ctrl_t header and
 *   appends FCS, raising RX event bit 14 (0x4000) in INT_STATUS (0x60033c3c).
 * - TX captures 8 queues at 0x60033d08 - 8*q (descriptors in 0x3fc00000 | off20),
 *   PLCP1 at 0x600342f8 - 76*q, PMD outcome at 0x60034320 - 76*q, completion mask
 *   in 0x60033cb0 (W1C at 0x60033cac), and TX complete event bit 7 (0x80)
 *   in 0x60033c3c. */
namespace esp32s3_wifi_dma {
typedef std::map<u32, u32> Registers;

Esp8266WifiDma::ReceiveResult receive(XtensaBus &bus, Registers &registers,
    const Bytes &frame, const Esp8266WifiDma::RxInfo &info, u64 now_us, std::string *error);

class Transmitter {
public:
    Transmitter() { reset(); }
    void reset();
    bool write(XtensaBus &bus, Registers &registers, u32 address, u32 value,
        Esp8266WifiDma::Air *air, u64 now_us, std::string *error);
    bool advance(Registers &registers, Esp8266WifiDma::Air *air, u64 now_us);
    bool due(u64 now_us) const { return stage_ != IDLE && now_us >= deadline_; }
    bool pending() const { return stage_ != IDLE; }
    bool next_event(u64 &deadline_us) const {
        if (stage_ == IDLE) return false;
        deadline_us = deadline_;
        return true;
    }
private:
    typedef Esp8266WifiDma Dma;
    struct Pending { Dma::Frame frame; };
    enum Stage { IDLE, ON_AIR, WAIT_ACK };
    Stage stage_;
    u64 deadline_;
    unsigned occupied_;
    Pending current_;
    std::deque<Pending> queue_;
    void begin(Registers &registers, u64 now_us);
    void finish(Registers &registers, u64 now_us);
};
}

#endif
