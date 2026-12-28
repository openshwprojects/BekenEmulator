#include "esp32s3/esp32s3_i2c.h"
#include <string.h>

/* Register offsets and bitfields: ESP-IDF components/soc/esp32s3/include/soc/
 * i2c_struct.h and hal/esp32s3/include/hal/i2c_ll.h. */
namespace {
const u32 CTR = 0x04, SR = 0x08, FIFO_ST = 0x14, FIFO_CONF = 0x18, DATA = 0x1c;
const u32 INT_RAW = 0x20, INT_CLR = 0x24, INT_ENA = 0x28, INT_STATUS = 0x2c;
const u32 COMD0 = 0x58, SCL_SP_CONF = 0x80, DATE = 0xf8;
const u32 END_DETECT = 1u << 3, TRANS_COMPLETE = 1u << 7, NACK = 1u << 10;
enum { OP_WRITE = 1, OP_STOP = 2, OP_READ = 3, OP_END = 4, OP_RSTART = 6 };
}

Esp32s3I2c::Esp32s3I2c() : bus_(0) { reset(); }

void Esp32s3I2c::reset()
{
    memset(registers_, 0, sizeof(registers_));
    registers_[CTR / 4] = 0x0000020bu;
    registers_[0x0c / 4] = 0x00000010u;
    registers_[FIFO_CONF / 4] = 0x0000408bu;
    registers_[0x54 / 4] = 0x00200000u;
    registers_[DATE / 4] = 0x20070201u;
    raw_ = 2u; /* TXFIFO_WM: the empty FIFO is below its watermark */
    tx_count_ = tx_read_ = rx_count_ = rx_read_ = 0;
    in_transaction_ = expect_address_ = last_nack_ = false;
}

u8 Esp32s3I2c::pop_tx()
{
    if (tx_read_ >= tx_count_) return 0xff;
    return tx_[tx_read_++];
}

void Esp32s3I2c::push_rx(u8 value)
{
    if (rx_count_ < sizeof(rx_)) rx_[rx_count_++] = value;
}

void Esp32s3I2c::execute(u64 ticks)
{
    for (unsigned c = 0; c < 8; ++c) {
        u32 &command = registers_[(COMD0 + c * 4) / 4];
        const unsigned op = (command >> 11) & 7u, count = command & 0xffu;
        const bool ack_check = (command >> 8) & 1u;
        const unsigned ack_expected = (command >> 9) & 1u, ack_value = (command >> 10) & 1u;
        command |= 0x80000000u; /* COMMAND_DONE */
        switch (op) {
        case OP_RSTART:
            if (bus_) bus_->start(in_transaction_, ticks);
            in_transaction_ = expect_address_ = true;
            break;
        case OP_WRITE:
            for (unsigned i = 0; i < count; ++i) {
                const u8 value = pop_tx();
                bool ack = false;
                if (expect_address_) {
                    ack = bus_ && bus_->address(value >> 1, (value & 1u) != 0, false, ticks);
                    expect_address_ = false;
                } else {
                    ack = bus_ && bus_->write(value, ticks);
                }
                last_nack_ = !ack;
                if (ack_check && (ack ? 0u : 1u) != ack_expected) {
                    /* The master stops at the unexpected acknowledge. */
                    if (bus_) bus_->abort();
                    in_transaction_ = false;
                    raw_ |= NACK;
                    return;
                }
            }
            break;
        case OP_READ:
            for (unsigned i = 0; i < count; ++i)
                push_rx(bus_ ? bus_->read(ack_value == 0, ticks) : 0xffu);
            break;
        case OP_STOP:
            if (bus_ && in_transaction_) bus_->stop(ticks);
            in_transaction_ = false;
            raw_ |= TRANS_COMPLETE;
            return;
        case OP_END:
            raw_ |= END_DETECT;
            return;
        default:
            break;
        }
    }
}

bool Esp32s3I2c::read(u32 offset, u64 ticks, u32 &value)
{
    if (offset & 3u || offset >= sizeof(registers_)) { value = 0; return true; }
    switch (offset) {
    case SR:
        value = (last_nack_ ? 1u : 0u) | (in_transaction_ ? 0x10u : 0u) |
                (u32(rx_count_ - rx_read_) << 8) | (u32(tx_count_ - tx_read_) << 18);
        return true;
    case FIFO_ST:
        value = (rx_read_ & 31u) | ((rx_count_ & 31u) << 5) |
                ((tx_read_ & 31u) << 10) | ((tx_count_ & 31u) << 15);
        return true;
    case DATA:
        value = rx_read_ < rx_count_ ? rx_[rx_read_++] : 0u;
        if (rx_read_ >= rx_count_) rx_read_ = rx_count_ = 0;
        return true;
    case INT_RAW: value = raw_; return true;
    case INT_STATUS: value = raw_ & registers_[INT_ENA / 4]; return true;
    case INT_CLR: value = 0; return true;
    default: value = registers_[offset / 4]; return true;
    }
    (void)ticks;
}

bool Esp32s3I2c::write(u32 offset, u64 ticks, u32 value)
{
    if (offset & 3u || offset >= sizeof(registers_)) return true;
    switch (offset) {
    case CTR:
        if (value & (1u << 10)) { /* FSM_RST */
            in_transaction_ = expect_address_ = false;
        }
        registers_[CTR / 4] = value & ~((1u << 5) | (1u << 10) | (1u << 11));
        if (value & (1u << 5)) execute(ticks); /* TRANS_START */
        return true;
    case SR: case FIFO_ST: case INT_RAW: case INT_STATUS: case DATE:
        return true;
    case FIFO_CONF:
        if (value & (1u << 12)) rx_count_ = rx_read_ = 0;
        if (value & (1u << 13)) tx_count_ = tx_read_ = 0;
        registers_[FIFO_CONF / 4] = value & ~((1u << 12) | (1u << 13));
        return true;
    case DATA:
        if (tx_read_ >= tx_count_) tx_read_ = tx_count_ = 0;
        if (tx_count_ < sizeof(tx_)) tx_[tx_count_++] = u8(value);
        return true;
    case INT_CLR:
        raw_ &= ~(value & 0x3fffu);
        raw_ |= 2u;
        return true;
    case INT_ENA:
        registers_[INT_ENA / 4] = value & 0x3fffu;
        return true;
    case SCL_SP_CONF:
        /* SCL_RST_SLV_EN self-clears once the recovery pulses are sent. */
        registers_[SCL_SP_CONF / 4] = value & ~1u;
        return true;
    default:
        registers_[offset / 4] = value;
        return true;
    }
}
