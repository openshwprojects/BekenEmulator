#ifndef BK_ESP_UART_H
#define BK_ESP_UART_H

#include "common.h"

/* Shared ESP UART register/FIFO model. Time is measured in APB clock ticks;
 * transmitted bytes reach the host synchronously, receive timeouts do not. */
class EspUart {
public:
    EspUart();
    void reset(bool esp32,bool keep_output=false,bool s3=false);
    bool read(u32 offset, u64 ticks, unsigned apb_mhz, u32 &value);
    bool write(u32 offset, u64 ticks, unsigned apb_mhz, u32 value);
    void receive(const Bytes &bytes, u64 ticks, unsigned apb_mhz);
    /* Bytes from an external line arrive one character time apart at the
     * configured baud rate and frame format, like a real wire. */
    void receive_line(const Bytes &bytes, u64 ticks, unsigned apb_mhz);
    bool has_pending_line() const { return !line_.empty(); }
    void transmit(u8 byte, u64 ticks, unsigned apb_mhz);
    void advance(u64 ticks, unsigned apb_mhz);
    bool has_pending_timeout() const {
        if(!timeout_armed_ || !registers_[0x14/4])return false;
        if(s3_)return (registers_[0x24/4]&0x00800000u) && ((registers_[0x60/4]>>17)&0x3ffu);
        return (registers_[0x24/4]&0x80000000u) && (registers_[0x24/4]&0x7f000000u);
    }
    bool interrupt() const;
    bool next_event_ticks(u64 ticks, unsigned apb_mhz, u64 &delta) const;
    const std::string &output() const { return output_; }
private:
    bool esp32_, s3_, timeout_armed_;
    u64 received_at_;
    u32 registers_[33], raw_;
    std::deque<u8> rx_, line_;
    u64 line_at_;
    std::string output_;
    u64 timeout_ticks(unsigned apb_mhz) const;
    u64 char_ticks(unsigned apb_mhz) const;
    void deliver_line(u64 ticks, unsigned apb_mhz);
    void update_fifo_flags();
    bool valid_offset(u32 offset) const;
};

#endif
