#ifndef BK_ESP32S3_I2C_H
#define BK_ESP32S3_I2C_H

#include "esp32/esp32_i2c.h"

/* ESP32-S3 I2C master: the command list (RSTART/WRITE/READ/STOP/END with
 * the S3 op codes), 32-byte TX/RX FIFOs and the master interrupt bits.
 * A command list runs to its STOP, END or first unexpected acknowledge when
 * TRANS_START is written. Without an attached bus nothing acknowledges, so
 * an address probe ends in NACK as it does on an empty board. */
class Esp32s3I2c {
public:
    Esp32s3I2c();
    void reset();
    bool attach(Esp32I2c::Bus *bus) { bus_=bus; return true; }
    bool read(u32 offset, u64 ticks, u32 &value);
    bool write(u32 offset, u64 ticks, u32 value);
    bool interrupt() const { return (raw_ & registers_[0x28/4]) != 0; }

private:
    Esp32I2c::Bus *bus_;
    u32 registers_[0x100/4], raw_;
    u8 tx_[32], rx_[32];
    unsigned tx_count_, tx_read_, rx_count_, rx_read_;
    bool in_transaction_, expect_address_, last_nack_;

    void execute(u64 ticks);
    u8 pop_tx();
    void push_rx(u8 value);
};

#endif
