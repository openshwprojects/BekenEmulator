#include "esp32s3/esp32s3_twai.h"
#include <string.h>

namespace {
const u32 MODE = 0x00, CMD = 0x04, STATUS = 0x08, INTR = 0x0c, INTR_ENA = 0x10;
const u32 EWL = 0x34, BUFFER = 0x40, RMC = 0x74, CDR = 0x7c;
const u32 ST_RBS = 1u << 0, ST_TBS = 1u << 2, ST_TCS = 1u << 3;
const u32 IR_RI = 1u << 0, IR_TI = 1u << 1;
const unsigned RX_FIFO_FRAMES = 64 / 13 + 1; /* 64-byte FIFO, at most 5 frames */
}

void Esp32s3Twai::reset()
{
    memset(registers_, 0, sizeof(registers_));
    memset(tx_, 0, sizeof(tx_));
    registers_[MODE / 4] = 1u; /* reset mode */
    registers_[EWL / 4] = 96u;
    interrupts_ = 0;
    rx_.clear();
    transmissions_ = 0;
}

u32 Esp32s3Twai::status() const
{
    return ST_TBS | ST_TCS | (rx_.empty() ? 0u : ST_RBS);
}

void Esp32s3Twai::transmit(bool self_receive)
{
    ++transmissions_;
    /* Frame information byte: FF (bit 7) selects the 29-bit format, DLC
     * (bits 0..3) the payload length; RTR frames carry no payload. */
    const bool extended = (tx_[0] & 0x80u) != 0, remote = (tx_[0] & 0x40u) != 0;
    unsigned dlc = tx_[0] & 0x0fu;
    if (dlc > 8u) dlc = 8u;
    const unsigned length = 1u + (extended ? 4u : 2u) + (remote ? 0u : dlc);
    if (self_receive && rx_.size() < RX_FIFO_FRAMES) {
        rx_.push_back(std::vector<u8>(tx_, tx_ + length));
        interrupts_ |= IR_RI;
    }
    interrupts_ |= IR_TI;
}

bool Esp32s3Twai::read(u32 offset, u32 &value)
{
    if (offset & 3u || offset >= sizeof(registers_)) { value = 0; return true; }
    switch (offset) {
    case CMD: value = 0; return true;
    case STATUS: value = status(); return true;
    case INTR:
        /* Reading the interrupt register clears it; RI follows the FIFO. */
        value = interrupts_ | (rx_.empty() ? 0u : IR_RI);
        interrupts_ = 0;
        return true;
    case RMC: value = (u32)rx_.size(); return true;
    default:
        if (offset >= BUFFER && offset < BUFFER + 13u * 4u && !reset_mode()) {
            const unsigned index = (offset - BUFFER) / 4u;
            value = (!rx_.empty() && index < rx_.front().size()) ? rx_.front()[index] : 0u;
            return true;
        }
        value = registers_[offset / 4];
        return true;
    }
}

bool Esp32s3Twai::write(u32 offset, u32 value)
{
    if (offset & 3u || offset >= sizeof(registers_)) return true;
    switch (offset) {
    case MODE:
        registers_[MODE / 4] = value & 0x0fu;
        if (value & 1u) interrupts_ = 0;
        return true;
    case CMD:
        if (reset_mode()) return true;
        if (value & (1u << 2)) { /* release receive buffer */
            if (!rx_.empty()) rx_.pop_front();
        }
        if (value & ((1u << 0) | (1u << 4))) transmit((value & (1u << 4)) != 0);
        return true;
    case STATUS: case INTR: case RMC:
        return true;
    case INTR_ENA:
        registers_[INTR_ENA / 4] = value & 0xffu;
        return true;
    case CDR:
        registers_[CDR / 4] = value & 0xffu;
        return true;
    default:
        if (offset >= BUFFER && offset < BUFFER + 13u * 4u && !reset_mode()) {
            tx_[(offset - BUFFER) / 4u] = u8(value);
            return true;
        }
        registers_[offset / 4] = value & 0xffffu;
        return true;
    }
}
