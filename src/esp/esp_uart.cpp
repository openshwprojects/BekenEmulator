#include "esp/esp_uart.h"
#include <string.h>

namespace {
const u32 RX_FULL=1,TX_EMPTY=2,RX_OVERFLOW=16,RX_TIMEOUT=256,TX_DONE=0x4000;
}

EspUart::EspUart() { reset(true); }

void EspUart::reset(bool esp32,bool keep_output,bool s3) {
    esp32_=esp32 || s3;s3_=s3;timeout_armed_=false;received_at_=0;
    memset(registers_,0,sizeof(registers_));
    registers_[0x14/4]=0x2b6;
    if(s3) {
        registers_[0x20/4]=0x1000001cu;
        registers_[0x24/4]=0x00018060u;
        registers_[0x28/4]=registers_[0x2c/4]=0xfffu;
        registers_[0x60/4]=0x00140012u;
        registers_[0x70/4]=registers_[0x74/4]=0xfffu;
        registers_[0x78/4]=0x03701000u;
        registers_[0x7c/4]=0x02008000u;
        registers_[0x80/4]=0x40000500u;
    } else {
        registers_[0x20/4]=(esp32?0x08000000u:0)|0x1c;
        registers_[0x24/4]=0x6060;
        registers_[0x28/4]=registers_[0x2c/4]=0xfffff;
        if(esp32) {
            registers_[0x58/4]=0x88; // one128byteblock perFIFO
            registers_[0x68/4]=registers_[0x6c/4]=0xfffff;
            registers_[0x78/4]=0x15122500;registers_[0x7c/4]=0x500;
        }
    }
    raw_=TX_EMPTY;rx_.clear();line_.clear();line_at_=0;if(!keep_output)output_.clear();
}

bool EspUart::valid_offset(u32 offset) const {
    if(s3_) return !(offset&3) && offset<=0x80;
    return !(offset&3) && (offset<=0x30 || (esp32_ && offset>=0x34 && offset<=0x6c) || offset==0x78 || offset==0x7c);
}

u64 EspUart::timeout_ticks(unsigned apb_mhz) const {
    const unsigned threshold=s3_?((registers_[0x60/4]>>17)&0x3ffu):((registers_[0x24/4]>>24)&127u);
    const bool enabled=s3_?((registers_[0x24/4]&0x00800000u)!=0):((registers_[0x24/4]&0x80000000u)!=0);
    if(!enabled || !threshold) return 0;
    const u32 divider=registers_[0x14/4];
    const u64 div16=u64(divider&0xfffff)*16+(esp32_?(divider>>20)&15:0);
    if(!div16) return 0;
    if(!esp32_) {
        // ESP8266 RTOS SDK documents timeout in configured UART symbol periods.
        const u32 conf=registers_[0x20/4];
        const unsigned stop=(conf>>4)&3;
        const unsigned half_bits=2+2*(5+((conf>>2)&3)+((conf>>1)&1))+(stop==2?3:stop==3?4:2);
        return (div16*threshold*half_bits+31)/32;
    }
    // ESP-IDF esp32/uart_ll.h: APB counts baud/8. REF_TICK mode needs
    // threshold*8 for the same bit duration due to the silicon divider quirk.
    if(!s3_ && (registers_[0x20/4]&0x08000000u)) return (div16*threshold+1)/2;
    return (div16*threshold*apb_mhz+127)/128;
}

u64 EspUart::char_ticks(unsigned apb_mhz) const {
    const u32 divider=registers_[0x14/4];
    u64 div16=s3_?u64(divider&0xfffu)*16+((divider>>20)&15):u64(divider&0xfffff)*16+(esp32_?(divider>>20)&15:0);
    if(!div16) div16=16;
    const u32 conf=registers_[0x20/4];
    const unsigned stop=(conf>>4)&3;
    // start + data + parity + stop bits, counted in half bits
    const unsigned half_bits=2+2*(5+((conf>>2)&3)+((conf>>1)&1))+(stop==2?3:stop==3?4:2);
    u64 sclk_ticks=(div16*half_bits+31)/32;
    if(!s3_ || !apb_mhz) return sclk_ticks?sclk_ticks:1;
    // ESP32-S3 UART_CLK_CONF: SCLK_SEL 1=APB, 2=RC_FAST (17.5 MHz), 3=XTAL (40 MHz)
    const u32 clk=registers_[0x78/4];
    const unsigned sel=(clk>>20)&3;
    sclk_ticks*=(clk&0xffu)+1;
    const u64 ticks=sel==1?sclk_ticks:(sel==2?sclk_ticks*apb_mhz*2/35:sclk_ticks*apb_mhz/40);
    return ticks?ticks:1;
}

void EspUart::deliver_line(u64 ticks,unsigned apb_mhz) {
    bool delivered=false;
    while(!line_.empty() && ticks>=line_at_) {
        if(!(registers_[0x20/4]&(1u<<17))) {
            if(rx_.size()<128) rx_.push_back(line_.front());
            else raw_|=RX_OVERFLOW;
        }
        line_.pop_front();
        received_at_=line_at_;timeout_armed_=true;delivered=true;
        line_at_+=char_ticks(apb_mhz);
    }
    if(delivered) update_fifo_flags();
}

void EspUart::receive_line(const Bytes &bytes,u64 ticks,unsigned apb_mhz) {
    deliver_line(ticks,apb_mhz);
    if(bytes.empty()) return;
    if(line_.empty()) line_at_=ticks+char_ticks(apb_mhz);
    for(size_t i=0;i<bytes.size();++i) line_.push_back((u8)bytes[i]);
}

void EspUart::advance(u64 ticks,unsigned apb_mhz) {
    if(!line_.empty()) deliver_line(ticks,apb_mhz);
    if(!timeout_armed_ || rx_.empty()) return;
    const u64 duration=timeout_ticks(apb_mhz);
    if(duration && ticks>=received_at_ && ticks-received_at_>=duration) {
        raw_|=RX_TIMEOUT;timeout_armed_=false;
    }
}

bool EspUart::interrupt() const { return (raw_&registers_[0xc/4])!=0; }

bool EspUart::next_event_ticks(u64 ticks,unsigned apb_mhz,u64 &delta) const {
    bool found=false;
    if(!line_.empty()) {
        delta=line_at_>ticks?line_at_-ticks:1;found=true;
    }
    if(!timeout_armed_ || rx_.empty() || !(registers_[0xc/4]&RX_TIMEOUT) || (raw_&RX_TIMEOUT)) return found;
    const u64 duration=timeout_ticks(apb_mhz);
    if(!duration) return found;
    const u64 elapsed=ticks>=received_at_?ticks-received_at_:0;
    const u64 timeout=elapsed<duration?duration-elapsed:1;
    if(!found || timeout<delta) delta=timeout;
    return true;
}

void EspUart::update_fifo_flags() {
    unsigned full=s3_?(registers_[0x24/4]&0x3ffu):(registers_[0x24/4]&127u);
    if(!full) full=1;
    if(rx_.size()>=full) raw_|=RX_FULL;else raw_&=~RX_FULL;
    // The FIFO drains synchronously to the host, so TXempty stays asserted
    // while its threshold is enabled. W1C cannot remove an active condition.
    const unsigned tx_empty=s3_?((registers_[0x24/4]>>10)&0x3ffu):((registers_[0x24/4]>>8)&127u);
    if(tx_empty)raw_|=TX_EMPTY;else raw_&=~TX_EMPTY;
    if(rx_.empty()) timeout_armed_=false;
}

void EspUart::receive(const Bytes &bytes,u64 ticks,unsigned apb_mhz) {
    advance(ticks,apb_mhz);
    if(bytes.empty() || (registers_[0x20/4]&(1u<<17))) return;
    for(size_t i=0;i<bytes.size();++i) {
        if(rx_.size()<128) rx_.push_back((u8)bytes[i]);
        else raw_|=RX_OVERFLOW;
    }
    received_at_=ticks;timeout_armed_=true;update_fifo_flags();
}

void EspUart::transmit(u8 byte,u64 ticks,unsigned apb_mhz) {
    advance(ticks,apb_mhz);
    if(registers_[0x20/4]&(1u<<18)) return;
    output_+=(char)byte;
    const unsigned tx_empty=s3_?((registers_[0x24/4]>>10)&0x3ffu):((registers_[0x24/4]>>8)&127u);
    if(tx_empty) raw_|=TX_EMPTY;
    if(esp32_) raw_|=TX_DONE;
    if(registers_[0x20/4]&(1u<<14)) receive(Bytes(1,(char)byte),ticks,apb_mhz);
}

bool EspUart::read(u32 offset,u64 ticks,unsigned apb_mhz,u32 &value) {
    if(!valid_offset(offset)) return false;
    advance(ticks,apb_mhz);
    switch(offset) {
    case 0:
        value=rx_.empty()?0:rx_.front();
        if(!rx_.empty()) rx_.pop_front();
        update_fifo_flags();break;
    case 4:value=raw_;break;
    case 8:value=raw_&registers_[0xc/4];break;
    case 0x10:value=0;break;
    case 0x1c:value=(s3_?0xe000c000u:0x80008000u)|(u32)rx_.size();break; // idleRXD/TXD, synchronousTXempty
    case 0x60:value=s3_?registers_[0x60/4]:(u32(rx_.size()%128)<<13);break;
    case 0x64:value=0;break;
    case 0x68:value=s3_?(0x00100200u|(u32(rx_.size()&0x3ffu)<<11)):registers_[0x68/4];break;
    case 0x6c:value=s3_?0u:registers_[0x6c/4];break;
    default:value=registers_[offset/4];break;
    }
    return true;
}

bool EspUart::write(u32 offset,u64 ticks,unsigned apb_mhz,u32 value) {
    if(!valid_offset(offset)) return false;
    advance(ticks,apb_mhz);
    if(s3_ && (offset==0x70 || offset==0x74)) return false;
    switch(offset) {
    case 0:transmit((u8)value,ticks,apb_mhz);return true;
    case 4:case 8:case 0x1c:case 0x28:case 0x2c:case 0x30:
    case 0x5c:case 0x64:case 0x68:case 0x6c:return false;
    case 0x60:
        if(!s3_) return false;
        registers_[0x60/4]=value&0x1ffffffeu;
        break;
    case 0xc:registers_[offset/4]=value&(s3_?0xfffffu:(esp32_?0x7ffffu:0x1ffu));break;
    case 0x10:
        raw_&=~value;
        if(value&RX_TIMEOUT) { received_at_=ticks;timeout_armed_=!rx_.empty(); }
        break;
    case 0x14:registers_[offset/4]=value&(esp32_?0xffffffu:0xfffffu);break;
    case 0x20:
        registers_[offset/4]=value&(s3_?0x1fffffffu:(esp32_?0x0fffffffu:0x01ffffffu));
        if(value&(1u<<17)) { rx_.clear();raw_&=~(RX_FULL|RX_OVERFLOW|RX_TIMEOUT);timeout_armed_=false; }
        if(value&(1u<<18)) raw_&=~TX_DONE;
        break;
    case 0x24:
        registers_[offset/4]=value&(s3_?0x00ffffffu:0xffff7f7fu);
        update_fifo_flags();
        if(s3_?((value>>10)&0x3ffu):((value>>8)&127u)) raw_|=TX_EMPTY;
        break;
    case 0x80:
        registers_[0x80/4]=(value&0x7fffffffu)|0x40000000u;
        break;
    default:registers_[offset/4]=value;break;
    }
    // FIFO occupancy/configuration only changes at bus operations. Keep its
    // level flags current here instead of recomputing them every CPU cycle.
    update_fifo_flags();
    return true;
}
