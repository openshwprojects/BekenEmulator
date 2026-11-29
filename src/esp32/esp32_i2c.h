#ifndef BK_ESP32_I2C_H
#define BK_ESP32_I2C_H

#include "common.h"

/* Classic ESP32 I2C master, using the ESP-IDF v4.4 register layout.
 * Bytes complete on the guest APB clock; idle controllers do no work.
 * The external bus owns address decoding and never implicitly ACKs. */
class Esp32I2c {
public:
    class Bus {
    public:
        virtual ~Bus() {}
        virtual void start(bool repeated,u64 ticks)=0;
        virtual bool address(unsigned address,bool read,bool ten_bit,u64 ticks)=0;
        /* The first byte of a 10-bit write is ACKed only by a matching prefix. */
        virtual bool address_prefix(unsigned high_bits,u64 ticks) { (void)high_bits;(void)ticks;return false; }
        virtual bool write(u8 value,u64 ticks)=0;
        virtual u8 read(bool ack,u64 ticks)=0;
        virtual void stop(u64 ticks)=0;
        virtual void abort() {}
        virtual u32 stretch_ticks() const { return 0; }
        virtual bool arbitration_lost() const { return false; }
    };

    Esp32I2c();
    void reset();
    bool attach(Bus *bus);
    static int controller(u32 address);
    bool read(u32 offset,u64 ticks,u32 &value);
    bool write(u32 offset,u64 ticks,u32 value);
    void control(bool clock_enabled,bool held_reset,u64 ticks);
    void advance(u64 ticks);
    bool advance_if_due(u64 ticks) {
        if(!clock_enabled_ || held_reset_ || ticks<deadline_)return false;
        advance(ticks);return true;
    }
    bool interrupt() const { return (raw_&registers_[0x28/4])!=0; }
    bool next_event(u64 ticks,u64 &delta) const;
    const char *error() const { return error_; }

private:
    enum Event { IDLE, START, WRITE, READ, STOP, END, WAIT_TX, TIMEOUT };
    Bus *bus_;
    u32 registers_[0x98/4],date_,raw_,status_;
    u8 tx_[32],rx_[32],shift_;
    unsigned tx_head_,tx_count_,rx_head_,rx_count_,command_,remaining_;
    unsigned ten_address_;
    u32 active_command_;
    bool clock_enabled_,held_reset_,active_,busy_,expect_address_,read_mode_,selected_;
    bool ten_pending_,ten_valid_;
    Event event_;
    u64 deadline_,frozen_at_;
    const char *error_;

    void fifo_flags();
    void halt();
    void finish_command(u64 ticks);
    void begin_command(u64 ticks);
    void schedule_byte(u64 ticks);
    void complete(u64 ticks);
    bool write_byte(u8 value,u64 ticks);
    void schedule(Event event,u64 ticks,u64 duration);
    bool validate_commands();
};

#endif
