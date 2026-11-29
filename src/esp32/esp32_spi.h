#ifndef BK_ESP32_SPI_H
#define BK_ESP32_SPI_H

#include "common.h"
#include "esp32/esp32_spi_dma.h"

/* Classic ESP32 SPI2/SPI3 single-line FIFO/DMA master. Transfer buffers contain
 * wire-order bits, packed MSB first regardless of guest FIFO bit order.
 * The external bus is caller-owned; absent/undriven input reads high. */
class Esp32Spi {
public:
    struct Transfer {
        Bytes command,address,tx;
        unsigned command_bits,address_bits,dummy_cycles,tx_bits,rx_bits;
        unsigned chip_selects,active_high,mode;
        bool full_duplex,continued,keep_selected,dummy_clock_idle;
    };
    class Bus {
    public:
        virtual ~Bus() {}
        /* Mode here describes the initial clock configuration. A retained CS
         * may span mode changes; each exchange reports its current mode. */
        virtual void select(unsigned chip_selects,unsigned active_high,unsigned mode,u64 ticks)=0;
        /* Called at completion. Missing RX bytes represent undriven MISO.
         * Half duplex receives after TX; full duplex receives during TX. */
        virtual void exchange(const Transfer &transfer,Bytes &rx,u64 ticks)=0;
        virtual void deselect(u64 ticks)=0;
    };

    Esp32Spi();
    void reset(u64 ticks=0);
    bool attach(Bus *bus);
    static int controller(u32 address);
    bool read(u32 offset,u64 ticks,u32 &value);
    bool write(u32 offset,u64 ticks,u32 value);
    void control(bool clock_enabled,bool held_reset,u64 ticks);
    void bind_dma(Esp32SpiDma::Memory *memory) {dma_.bind(memory);}
    void dma_control(bool clock_enabled,bool held_reset,unsigned channel,u64 ticks);
    bool dma_busy() const {return dma_.active();}
    bool dma_armed() const {return dma_.armed();}
    unsigned dma_channel() const {return dma_channel_;}
    bool dma_interrupt() const {return dma_.interrupt();}
    bool advance_if_due(u64 ticks) {
        if(!running() || held_reset_ || ticks<deadline_)return false;
        advance(ticks);return true;
    }
    bool next_event(u64 ticks,u64 &delta) const;
    bool interrupt() const {return (registers_[0x38/4]&0x210)==0x210;}
    const char *error() const {return error_;}
private:
    Bus *bus_;
    Esp32SpiDma dma_;
    u32 registers_[0x120/4];
    Transfer transfer_;
    u64 deadline_,frozen_at_;
    unsigned selected_,selected_polarity_,rx_offset_;
    bool clock_enabled_,held_reset_,rx_lsb_,dma_clock_enabled_,dma_held_reset_;
    unsigned dma_channel_;
    const char *error_;

    bool begin(u64 ticks);
    void advance(u64 ticks);
    void release(u64 ticks);
    bool running() const {return clock_enabled_ && (!dma_.active() || dma_clock_enabled_);}
    void clocks(bool peripheral,bool dma,u64 ticks);
    void abort(u64 ticks);
    bool fail(const char *error) {error_=error;return false;}
};

#endif
