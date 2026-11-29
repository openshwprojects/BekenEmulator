#ifndef BK_ESP32_SPI_DMA_H
#define BK_ESP32_SPI_DMA_H

#include "common.h"

/* Classic ESP32 SPI DMA: IDF lldesc_t / TRM chapters2 and20. Memory access
 * is restricted by the host to DMA-capable SRAM, never MMIO or flash. */
class Esp32SpiDma {
public:
    class Memory {
    public:
        virtual ~Memory() {}
        /* A null data pointer validates the complete range without access. */
        virtual bool spi_dma_access(u32 address,void *data,unsigned length,bool write)=0;
    };
    Esp32SpiDma();
    void bind(Memory *memory) {memory_=memory;}
    void reset();
    bool read(u32 offset,u32 &value) const;
    bool write(u32 offset,u32 value);
    bool prepare(unsigned tx_bytes,unsigned rx_bytes,Bytes &tx);
    bool finish(const Bytes &wire_rx,unsigned rx_bits,bool rx_lsb);
    void cancel();
    bool tx() const {return active_[0];}
    bool rx() const {return active_[1];}
    bool active() const {return tx() || rx();}
    bool armed() const {return armed_[0] || armed_[1];}
    bool interrupt() const {return (registers_[4]&registers_[5])!=0;}
    bool completion_enabled() const {return active() && (registers_[4]&0x1e8)!=0;}
    const char *error() const {return error_;}
private:
    struct Descriptor {u32 address,control,buffer,next;unsigned used;};
    Memory *memory_;
    u32 registers_[0x50/4];
    bool armed_[2],active_[2];
    std::vector<Descriptor> chains_[2];
    const char *error_;
    bool chain(unsigned direction,unsigned bytes);
    bool fail(const char *message,unsigned direction,u32 descriptor=0,bool empty=false);
};

#endif
