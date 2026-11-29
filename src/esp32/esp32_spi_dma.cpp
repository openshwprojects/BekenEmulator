#include "esp32/esp32_spi_dma.h"
#include <string.h>
#include <set>

namespace {
u32 word(const u8 *p) {return (u32)p[0]|(u32)p[1]<<8|(u32)p[2]<<16|(u32)p[3]<<24;}
void word(u8 *p,u32 value) {for(unsigned i=0;i<4;++i)p[i]=(u8)(value>>(8*i));}
u8 reverse(u8 value) {
    value=(u8)((value>>4)|(value<<4));
    value=(u8)(((value&0xcc)>>2)|((value&0x33)<<2));
    return (u8)(((value&0xaa)>>1)|((value&0x55)<<1));
}
}

Esp32SpiDma::Esp32SpiDma():memory_(0) {reset();}

void Esp32SpiDma::cancel()
{
    for(unsigned i=0;i<2;++i) {armed_[i]=active_[i]=false;chains_[i].clear();}
}

void Esp32SpiDma::reset()
{
    memset(registers_,0,sizeof(registers_));registers_[0]=0x200;
    cancel();error_=0;
}

bool Esp32SpiDma::read(u32 offset,u32 &value) const
{
    if(offset<0x100 || offset>=0x150 || (offset&3))return false;
    if(offset==0x10c)value=(active_[1]?1:0)|(active_[0]?2:0);
    else if(offset==0x118)value=registers_[4]&registers_[5];
    else if(offset==0x11c)value=0;
    else value=registers_[(offset-0x100)/4];
    return true;
}

bool Esp32SpiDma::write(u32 offset,u32 value)
{
    error_=0;
    if(offset==0x100) {
        if(value&0x10000) {error_="ESP32 SPI continuous DMA is not implemented";return false;}
        // The SDK arms RX before resetting TX/FIFOs. AHB FIFO reset must
        // not discard that RX link; the direction-specific resets do.
        for(unsigned i=0;i<2;++i)if(value&(i?4:8)) {
            armed_[i]=active_[i]=false;chains_[i].clear();
        }
        registers_[0]=value&0x1de3c;return true;
    }
    if(offset==0x104 || offset==0x108) {
        const unsigned direction=offset==0x108;
        if(active_[direction] && (value&0x60000000))
            return fail("ESP32 SPI DMA link restarted during an active transfer",direction);
        registers_[(offset-0x100)/4]=value&(direction?0x1fffff:0xfffff);
        if(value&0x10000000) {armed_[direction]=active_[direction]=false;chains_[direction].clear();}
        if(value&0x60000000)armed_[direction]=true;
        return true;
    }
    if(offset==0x110) {registers_[4]=value&511;return true;}
    if(offset==0x11c) {registers_[5]&=~(value&511);return true;}
    return false;
}

bool Esp32SpiDma::fail(const char *message,unsigned direction,u32 descriptor,bool empty)
{
    error_=message;registers_[5]|=direction?(empty?1:4):2;
    if(direction)registers_[8]=descriptor;
    return false;
}

bool Esp32SpiDma::chain(unsigned direction,unsigned bytes)
{
    u32 address=0x3ff00000|(registers_[direction+1]&0xfffff);
    std::set<u32> seen;
    while(bytes) {
        if((address&3) || !memory_ || !memory_->spi_dma_access(address,0,12,true))
            return fail("ESP32 SPI DMA descriptor is not aligned writable SRAM",direction,address);
        if(!seen.insert(address).second)
            return fail("ESP32 SPI DMA descriptor chain contains a cycle",direction,address);
        u8 raw[12];
        if(!memory_->spi_dma_access(address,raw,12,false))
            return fail("ESP32 SPI DMA descriptor cannot be read",direction,address);
        Descriptor d;d.address=address;d.control=word(raw);d.buffer=word(raw+4);d.next=word(raw+8);
        const unsigned size=d.control&4095,length=(d.control>>12)&4095;
        if(!(d.control&0x80000000u))
            return fail("ESP32 SPI DMA descriptor is owned by the CPU",direction,address);
        if((d.control&0x3f000000) || !size || (!direction && (!length || length>size)) ||
           (direction && (size&3)))
            return fail("ESP32 SPI DMA descriptor has an invalid size or control field",direction,address);
        if((d.buffer&3) || !memory_->spi_dma_access(d.buffer,0,size,direction!=0))
            return fail("ESP32 SPI DMA buffer is not aligned DMA-capable SRAM",direction,address);
        const unsigned available=direction?size:length;
        d.used=bytes<available?bytes:available;
        chains_[direction].push_back(d);bytes-=d.used;
        if(!bytes)break;
        if(!d.next || (!direction && (d.control&0x40000000)))
            return fail("ESP32 SPI DMA descriptor chain is shorter than the transfer",direction,address,direction!=0);
        address=d.next;
    }
    return true;
}

bool Esp32SpiDma::prepare(unsigned tx_bytes,unsigned rx_bytes,Bytes &tx)
{
    error_=0;tx.clear();
    for(unsigned i=0;i<2;++i) {active_[i]=false;chains_[i].clear();}
    const unsigned bytes[2]={tx_bytes,rx_bytes};
    for(unsigned i=0;i<2;++i) {
        if(!armed_[i] || !bytes[i])continue;
        if(registers_[0]&0x3c)return fail("ESP32 SPI DMA is held in reset",i);
        if(!chain(i,bytes[i])) {chains_[0].clear();chains_[1].clear();return false;}
    }
    // Both chains are validated before reading payload or changing ownership.
    if(!chains_[0].empty()) {
        tx.resize(tx_bytes);unsigned offset=0;
        for(unsigned i=0;i<chains_[0].size();++i) {
            const Descriptor &d=chains_[0][i];
            if(!memory_->spi_dma_access(d.buffer,&tx[offset],d.used,false))
                return fail("ESP32 SPI DMA transmit buffer cannot be read",0,d.address);
            offset+=d.used;
        }
    }
    for(unsigned i=0;i<2;++i) {
        active_[i]=!chains_[i].empty();
        if(!active_[i])continue;
        const Descriptor &d=chains_[i][0];
        const unsigned base=i?10:15;
        registers_[base]=d.address;registers_[base+1]=d.next;registers_[base+2]=d.buffer;
    }
    return true;
}

bool Esp32SpiDma::finish(const Bytes &wire_rx,unsigned rx_bits,bool rx_lsb)
{
    // Revalidate every write target before any buffer/descriptor writeback.
    for(unsigned dir=0;dir<2;++dir)for(unsigned i=0;i<chains_[dir].size();++i) {
        const Descriptor &d=chains_[dir][i];
        if(!memory_->spi_dma_access(d.address,0,12,true) ||
           (dir && !memory_->spi_dma_access(d.buffer,0,d.used,true)))
            return fail("ESP32 SPI DMA memory became unavailable during transfer",dir,d.address);
    }
    for(unsigned dir=0;dir<2;++dir) {
        unsigned offset=0;
        for(unsigned i=0;i<chains_[dir].size();++i) {
            const Descriptor &d=chains_[dir][i];
            const bool last=i+1==chains_[dir].size();
            u32 control=d.control;
            if(dir) {
                Bytes data(d.used,'\xff');
                for(unsigned j=0;j<d.used;++j) {
                    u8 value=offset+j<wire_rx.size()?(u8)wire_rx[offset+j]:255;
                    data[j]=(char)(rx_lsb?reverse(value):value);
                }
                if(last && (rx_bits&7)) {
                    u8 previous;
                    if(!memory_->spi_dma_access(d.buffer+d.used-1,&previous,1,false))return false;
                    const u8 mask=rx_lsb?(u8)((1u<<(rx_bits&7))-1):(u8)(255u<<(8-(rx_bits&7)));
                    data[d.used-1]=(char)(((u8)data[d.used-1]&mask)|(previous&~mask));
                }
                if(!memory_->spi_dma_access(d.buffer,&data[0],d.used,true))return false;
                control=(control&0x3f000fff)|(d.used<<12)|(last?0x40000000:0);
                registers_[5]|=8;
                if(last) {registers_[5]|=32;registers_[9]=d.address;}
            } else if(d.used==((d.control>>12)&4095)) {
                control&=~0x80000000u;registers_[5]|=64;
                if(control&0x40000000) {
                    registers_[5]|=128;registers_[13]=d.buffer;registers_[14]=d.address;
                    if(!d.next)registers_[5]|=256;
                }
            }
            u8 raw[4];word(raw,control);
            if(!memory_->spi_dma_access(d.address,raw,4,true))return false;
            const unsigned base=dir?10:15;
            registers_[base]=d.address;registers_[base+1]=d.next;registers_[base+2]=d.buffer;
            offset+=d.used;
        }
        active_[dir]=armed_[dir]=false;chains_[dir].clear();
    }
    return true;
}
