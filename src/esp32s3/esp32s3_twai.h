#ifndef BK_ESP32S3_TWAI_H
#define BK_ESP32S3_TWAI_H

#include "common.h"
#include <deque>

/* ESP32-S3 TWAI (CAN 2.0) controller, SJA1000 PeliCAN register layout:
 * ESP-IDF components/soc/esp32s3/include/soc/twai_struct.h and
 * hal/esp32s3/include/hal/twai_ll.h.
 *
 * The bus model is one quiet node: every transmitted frame is acknowledged
 * at once (transmit interrupt, no error counting) and nothing is received
 * except the controller's own frames on a self-reception request. */
class Esp32s3Twai {
public:
    Esp32s3Twai() { reset(); }
    void reset();
    bool read(u32 offset, u32 &value);
    bool write(u32 offset, u32 value);
    bool interrupt() const {
        return ((interrupts_ | (rx_.empty() ? 0u : 1u)) & registers_[0x10/4] & 0xffu) != 0;
    }
    u64 transmissions() const { return transmissions_; }

private:
    u32 registers_[0x80/4], interrupts_;
    u8 tx_[13];
    std::deque<std::vector<u8> > rx_;
    u64 transmissions_;
    bool reset_mode() const { return (registers_[0] & 1u) != 0; }
    u32 status() const;
    void transmit(bool self_receive);
};

#endif
