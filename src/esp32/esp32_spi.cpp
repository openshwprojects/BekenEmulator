#include "esp32/esp32_spi.h"
#include <string.h>

namespace {
const u32 USR=1u<<18,DONE=1u<<4;
struct Register {unsigned offset;u32 initial,mask;};
/* Espressif ESP-IDF classic ESP32 spi_reg.h/spi_struct.h. Flash/cache-only
 * registers and reserved words are intentionally absent on these masters. */
const Register configuration[]={
    {4,0,~0u},{8,0x0020a400,0x07f0fc00},{0xc,0x5fff0000,0xffff0000},
    {0x10,0,~0u},{0x14,0x11,0xffff00ff},{0x18,0x80003043,~0u},
    {0x1c,0x80000040,0xfffffcf1},{0x20,0x5c000007,0xfc0000ff},
    {0x24,0x70000000,0xf000ffff},{0x28,0,0xffffff},{0x2c,0,0xffffff},
    {0x30,0,~0u},{0x34,6,0x600039e7},{0x38,0x20,0xf8000fff},
    {0x3c,0x02000000,0xfe00ffff},{0x40,0,~0u},{0x44,0,~0u},
    {0x48,0,0xffffff},{0x4c,0,0xffffff},
    {0xfc,0,3}
};
const Register *definition(unsigned offset)
{
    for(unsigned i=0;i<sizeof(configuration)/sizeof(*configuration);++i)
        if(configuration[i].offset==offset)return &configuration[i];
    return 0;
}
void wire_bit(Bytes &bytes,unsigned bit,bool value)
{
    if(value)bytes[bit/8]=(char)((u8)bytes[bit/8]|(1u<<(7-bit%8)));
}
bool wire_bit(const Bytes &bytes,unsigned bit)
{
    return bit/8>=bytes.size() || (((u8)bytes[bit/8]>>(7-bit%8))&1)!=0;
}
u8 reverse(u8 value) {
    value=(u8)((value>>4)|(value<<4));
    value=(u8)(((value&0xcc)>>2)|((value&0x33)<<2));
    return (u8)(((value&0xaa)>>1)|((value&0x55)<<1));
}
}

Esp32Spi::Esp32Spi():bus_(0),selected_(0),clock_enabled_(true),held_reset_(false)
{
    reset();
}

void Esp32Spi::release(u64 ticks)
{
    if(selected_ && bus_)bus_->deselect(ticks);
    selected_=0;
}

void Esp32Spi::reset(u64 ticks)
{
    release(ticks);
    memset(registers_,0,sizeof(registers_));
    for(unsigned i=0;i<sizeof(configuration)/sizeof(*configuration);++i)
        registers_[configuration[i].offset/4]=configuration[i].initial;
    deadline_=~u64(0);frozen_at_=0;clock_enabled_=true;held_reset_=false;
    dma_.reset();dma_clock_enabled_=true;dma_held_reset_=false;dma_channel_=0;
    selected_polarity_=rx_offset_=0;rx_lsb_=false;error_=0;
}

bool Esp32Spi::attach(Bus *bus)
{
    if(deadline_!=~u64(0) || selected_)return false;
    bus_=bus;return true;
}

int Esp32Spi::controller(u32 address)
{
    if(address>=0x60024000 && address<0x60026000)address-=0x200c0000;
    if(address>=0x3ff64000 && address<0x3ff66000)return (address-0x3ff64000)/0x1000;
    return -1;
}

void Esp32Spi::control(bool clock_enabled,bool held_reset,u64 ticks)
{
    advance(ticks);
    if(held_reset && !held_reset_)reset(ticks);
    clocks(clock_enabled,dma_clock_enabled_,ticks);held_reset_=held_reset;
}

void Esp32Spi::clocks(bool peripheral,bool dma,u64 ticks)
{
    const bool previous=running();
    clock_enabled_=peripheral;dma_clock_enabled_=dma;
    if(previous && !running())frozen_at_=ticks;
    else if(!previous && running() && deadline_!=~u64(0))deadline_+=ticks-frozen_at_;
}

void Esp32Spi::abort(u64 ticks)
{
    release(ticks);deadline_=~u64(0);registers_[0]=0;dma_.cancel();
}

void Esp32Spi::dma_control(bool clock_enabled,bool held_reset,unsigned channel,u64 ticks)
{
    advance(ticks);
    if((held_reset && !dma_held_reset_) || (dma_.active() && channel!=dma_channel_)) {
        if(dma_.active())abort(ticks);
        dma_.reset();
    }
    clocks(clock_enabled_,clock_enabled,ticks);
    dma_held_reset_=held_reset;dma_channel_=channel;
}

bool Esp32Spi::next_event(u64 ticks,u64 &delta) const
{
    if(!running() || held_reset_ || deadline_==~u64(0) ||
       (!(registers_[0x38/4]&0x200) && !dma_.completion_enabled()))return false;
    delta=deadline_>ticks?deadline_-ticks:1;return true;
}

bool Esp32Spi::begin(u64 ticks)
{
    if(!clock_enabled_ || held_reset_)return fail("ESP32 SPI master clock disabled or held in reset");
    if(deadline_!=~u64(0))return fail("ESP32 SPI master transfer already active");
    const u32 user=registers_[0x1c/4],ctrl=registers_[8/4],pin=registers_[0x34/4];
    if(registers_[0x38/4]&0x80000000u)return fail("ESP32 SPI master held in software reset");
    if(registers_[0x38/4]&(1u<<30))return fail("ESP32 SPI slave operation is not implemented");
    if((ctrl&0x01904000) || (user&0xf000))return fail("ESP32 SPI dual/quad transfer is not implemented");
    if(user&0xff0000)return fail("ESP32 SPI three-wire/held-phase transfer is not implemented");
    if(user&0xc00)return fail("ESP32 SPI big-endian byte ordering is not implemented");
    if(pin&0x3820)return fail("ESP32 SPI disabled or chip-select-routed clock is not implemented");
    const unsigned tx_offset=(user&(1u<<25))?32:0,rx_offset=(user&(1u<<24))?32:0;
    const unsigned tx_bits=(user&(1u<<27))?registers_[0x28/4]+1:0;
    const unsigned rx_bits=(user&(1u<<28))?registers_[0x2c/4]+1:0;
    if(dma_.armed() && (!dma_clock_enabled_ || dma_held_reset_ || !dma_channel_ || dma_channel_>2))
        return fail("ESP32 SPI DMA channel is disabled, invalid, or held in reset");
    Bytes dma_tx;
    if(!dma_.prepare((tx_bits+7)/8,(rx_bits+7)/8,dma_tx))return fail(dma_.error());
    if(dma_.rx() && (rx_bits&7)) {
        dma_.cancel();return fail("ESP32 SPI DMA reception requires a whole number of bytes");
    }
    if(dma_.active() && !(user&1) && tx_bits && rx_bits) {
        dma_.cancel();return fail("ESP32 SPI DMA cannot combine both data phases in half duplex");
    }
    if((!dma_.tx() && tx_bits>(64-tx_offset)*8) || (!dma_.rx() && rx_bits>(64-rx_offset)*8)) {
        dma_.cancel();
        return fail("ESP32 SPI transfer exceeds selected FIFO buffer");
    }
    const bool lsb=(ctrl&(1u<<26))!=0;
    transfer_.command_bits=(user&(1u<<31))?(registers_[0x24/4]>>28)+1:0;
    transfer_.address_bits=(user&(1u<<30))?(registers_[0x20/4]>>26)+1:0;
    transfer_.dummy_cycles=(user&(1u<<29))?(registers_[0x20/4]&255)+1:0;
    transfer_.tx_bits=tx_bits;transfer_.rx_bits=rx_bits;
    transfer_.command.assign((transfer_.command_bits+7)/8,'\0');
    transfer_.address.assign((transfer_.address_bits+7)/8,'\0');
    transfer_.tx.assign((tx_bits+7)/8,'\0');
    for(unsigned i=0;i<transfer_.command_bits;++i)
        wire_bit(transfer_.command,i,(registers_[0x24/4]>>(i/8*8+(lsb?i%8:7-i%8)))&1);
    for(unsigned i=0;i<transfer_.address_bits;++i)
        wire_bit(transfer_.address,i,(registers_[(i<32?4:0x30)/4]>>(24-(i%32)/8*8+(lsb?i%8:7-i%8)))&1);
    if(dma_.tx()) {
        for(unsigned i=0;i<dma_tx.size();++i)transfer_.tx[i]=(char)(lsb?reverse((u8)dma_tx[i]):(u8)dma_tx[i]);
        if(tx_bits&7)transfer_.tx[transfer_.tx.size()-1]&=(char)(255u<<(8-(tx_bits&7)));
    } else for(unsigned i=0;i<tx_bits;++i) {
        const unsigned byte=tx_offset+i/8;
        wire_bit(transfer_.tx,i,(registers_[(0x80+byte)/4]>>(byte%4*8+(lsb?i%8:7-i%8)))&1);
    }
    transfer_.chip_selects=(~pin)&7;transfer_.active_high=(pin>>6)&7;
    const unsigned idle=(pin>>29)&1;
    transfer_.mode=idle*2+(idle^((user>>7)&1));
    transfer_.full_duplex=(user&1)!=0;transfer_.keep_selected=(pin&(1u<<30))!=0;
    transfer_.dummy_clock_idle=(user&(1u<<26))!=0;
    transfer_.continued=selected_ && selected_==transfer_.chip_selects &&
        !((selected_polarity_^transfer_.active_high)&selected_);
    if(!transfer_.continued) {
        release(ticks);
        selected_=transfer_.chip_selects;selected_polarity_=transfer_.active_high;
        if(selected_ && bus_)bus_->select(selected_,selected_polarity_,transfer_.mode,ticks);
    }
    rx_offset_=rx_offset;rx_lsb_=(ctrl&(1u<<25))!=0;
    const u32 clock=registers_[0x18/4];
    const unsigned divider=clock&0x80000000u?1:(((clock>>18)&8191)+1)*(((clock>>12)&63)+1);
    const u32 timing=registers_[0x14/4];
    u64 cycles=transfer_.command_bits+transfer_.address_bits+transfer_.dummy_cycles;
    cycles+=transfer_.full_duplex?(tx_bits>rx_bits?tx_bits:rx_bits):tx_bits+rx_bits;
    if(user&32)cycles+=(timing&15)+1;
    if(user&16)cycles+=(timing>>4)&15;
    if(!cycles)cycles=1;
    deadline_=ticks+cycles*divider;
    registers_[0]=USR;registers_[0x38/4]&=~DONE;return true;
}

void Esp32Spi::advance(u64 ticks)
{
    if(!running() || held_reset_ || deadline_==~u64(0) || ticks<deadline_)return;
    Bytes rx;
    if(selected_ && bus_)bus_->exchange(transfer_,rx,deadline_);
    const bool rx_dma=dma_.rx();
    if(dma_.active() && !dma_.finish(rx,transfer_.rx_bits,rx_lsb_)) {
        error_=dma_.error();abort(deadline_);return;
    }
    if(!rx_dma)for(unsigned i=0;i<transfer_.rx_bits;++i) {
        const unsigned byte=rx_offset_+i/8,shift=byte%4*8+(rx_lsb_?i%8:7-i%8);
        u32 &word=registers_[(0x80+byte)/4];
        word=(word&~(1u<<shift))|(wire_bit(rx,i)?1u<<shift:0);
    }
    registers_[0]=0;
    const u32 slave=registers_[0x38/4],count=(((slave>>23)+1)&15)<<23;
    registers_[0x38/4]=(slave&~(15u<<23))|count|DONE;
    if(!transfer_.keep_selected)release(deadline_);
    deadline_=~u64(0);
}

bool Esp32Spi::read(u32 offset,u64 ticks,u32 &value)
{
    error_=0;advance(ticks);
    if(error_)return false;
    if(offset>=0x100 && offset<0x150)return dma_.read(offset,value);
    if(offset==0x3fc){value=0x01604270;return true;}
    if((offset&3) || (offset && !(offset>=0x80 && offset<0xc0) && !definition(offset)))return false;
    value=offset==0x11c?0:registers_[offset/4];return true;
}

bool Esp32Spi::write(u32 offset,u64 ticks,u32 value)
{
    error_=0;advance(ticks);
    if(error_)return false;
    if(offset&3)return false;
    if(offset==0) {
        if(!value)return true;
        return value==USR?begin(ticks):fail("ESP32 SPI2/SPI3 accepts only user master commands");
    }
    if(offset>=0x80 && offset<0xc0){registers_[offset/4]=value;return true;}
    if(offset>=0x100 && offset<0x150) {
        if(dma_.active() && ((offset==0x100 && (value&0x3c)) ||
           ((offset==0x104 || offset==0x108) && (value&0x10000000))))abort(ticks);
        const bool result=dma_.write(offset,value);
        if(!result && dma_.error())error_=dma_.error();
        return result;
    }
    const Register *reg=definition(offset);
    if(!reg || !reg->mask)return false;
    if(offset==0x38) {
        if(value&(1u<<30))return fail("ESP32 SPI slave operation is not implemented");
        if(value&0x80000000u) {
            abort(ticks);
            registers_[0x38/4]&=~((15u<<23)|DONE);
            value&=~DONE;
        }
    }
    if(offset==0x34 && !(value&(1u<<30)) && deadline_==~u64(0))release(ticks);
    if(offset==0x11c)return true;
    registers_[offset/4]=(registers_[offset/4]&~reg->mask)|(value&reg->mask);return true;
}
