#include "esp32/esp32_i2c.h"

namespace {
const u32 DONE=0x80000000u;
const u32 RX_FULL=1,TX_EMPTY=2,RX_OVERFLOW=4,END_DETECT=8;
const u32 ARB_LOST=32,BYTE_COMPLETE=64,TRANS_COMPLETE=128,TIMED_OUT=256,TRANS_START=512,ACK_ERROR=1024;
const u64 NEVER=~u64(0);

u8 reverse_byte(u8 value)
{
    value=(u8)(((value&0x55)<<1)|((value>>1)&0x55));
    value=(u8)(((value&0x33)<<2)|((value>>2)&0x33));
    return (u8)((value<<4)|(value>>4));
}

u32 writable_mask(u32 offset)
{
    if(offset>=0x58 && offset<=0x94)return DONE|0x3fff;
    switch(offset) {
    case 0x00:case 0x38:case 0x48:return 0x3fff;
    case 0x04:return 0x1f7;
    case 0x0c:return 0xfffff;
    case 0x10:return 0x80007fffu;
    case 0x18:return 0x03ffffff;
    case 0x24:case 0x28:return 0x1fff;
    case 0x30:case 0x34:case 0x40:case 0x44:case 0x4c:return 0x3ff;
    case 0x50:case 0x54:return 15;
    default:return 0;
    }
}
}

Esp32I2c::Esp32I2c():bus_(0),busy_(false)
{
    reset();
}

void Esp32I2c::reset()
{
    if(bus_ && busy_)bus_->abort();
    for(unsigned i=0;i<sizeof(registers_)/sizeof(registers_[0]);++i)registers_[i]=0;
    registers_[1]=3;
    registers_[0x18/4]=(0x15<<20)|(0x15<<14)|(4<<5)|11;
    registers_[0x40/4]=registers_[0x44/4]=8;
    registers_[0x50/4]=registers_[0x54/4]=8;
    date_=0x16042000;raw_=status_=0;
    tx_head_=tx_count_=rx_head_=rx_count_=command_=remaining_=ten_address_=0;
    active_command_=shift_=0;
    clock_enabled_=held_reset_=active_=busy_=read_mode_=selected_=false;
    ten_pending_=ten_valid_=false;expect_address_=true;
    event_=IDLE;deadline_=NEVER;frozen_at_=0;error_=0;
}

bool Esp32I2c::attach(Bus *bus)
{
    if(active_ || busy_)return false;
    bus_=bus;return true;
}

int Esp32I2c::controller(u32 address)
{
    const u32 page=address&~0xfffu;
    return page==0x3ff53000 || page==0x60013000?0:
        page==0x3ff67000 || page==0x60027000?1:-1;
}

void Esp32I2c::fifo_flags()
{
    const u32 conf=registers_[0x18/4];
    if(rx_count_>(conf&31))raw_|=RX_FULL;
    if(tx_count_<((conf>>5)&31))raw_|=TX_EMPTY;
}

void Esp32I2c::schedule(Event event,u64 ticks,u64 duration)
{
    event_=event;
    if(!duration)duration=1;
    deadline_=duration<NEVER-ticks?ticks+duration:NEVER;
}

void Esp32I2c::halt()
{
    active_=false;event_=IDLE;deadline_=NEVER;
    registers_[0x04/4]&=~32u;
}

bool Esp32I2c::validate_commands()
{
    for(unsigned i=0;i<16;++i) {
        const unsigned op=(registers_[0x58/4+i]>>11)&7;
        if(op>4){error_="unsupported ESP32 I2C command opcode";return false;}
        if(op==3 || op==4)return true;
    }
    /* Hardware has no seventeenth command. Do not invent a STOP. */
    return true;
}

void Esp32I2c::begin_command(u64 ticks)
{
    if(command_>=16){raw_|=END_DETECT;halt();return;}
    active_command_=registers_[0x58/4+command_]&0x3fff;
    registers_[0x58/4+command_]&=~DONE;
    remaining_=active_command_&255;
    switch((active_command_>>11)&7) {
    case 0:schedule(START,ticks,registers_[0x40/4]+registers_[0x44/4]);break;
    case 1:case 2:
        if(remaining_)schedule_byte(ticks);
        else finish_command(ticks);
        break;
    case 3:schedule(STOP,ticks,registers_[0x48/4]+registers_[0x4c/4]);break;
    case 4:schedule(END,ticks,1);break;
    default:error_="unsupported ESP32 I2C command opcode";halt();break;
    }
}

void Esp32I2c::finish_command(u64 ticks)
{
    registers_[0x58/4+command_]|=DONE;
    ++command_;begin_command(ticks);
}

void Esp32I2c::schedule_byte(u64 ticks)
{
    const bool writing=((active_command_>>11)&7)==1;
    status_&=~64u;
    if(writing) {
        if(!tx_count_ || (registers_[0x18/4]&(1<<13))) {
            event_=WAIT_TX;
            deadline_=registers_[0x0c/4]?ticks+registers_[0x0c/4]:NEVER;
            fifo_flags();return;
        }
        shift_=tx_[tx_head_];tx_head_=(tx_head_+1)&31;--tx_count_;
        if(registers_[0x04/4]&(1<<6))shift_=reverse_byte(shift_);
        fifo_flags();
    }
    const u64 low=registers_[0x00/4],high=registers_[0x38/4];
    const u32 stretch=bus_?bus_->stretch_ticks():0,timeout=registers_[0x0c/4];
    if(timeout && low+stretch>timeout)schedule(TIMEOUT,ticks,timeout);
    else if(timeout && high>timeout)schedule(TIMEOUT,ticks,low+stretch+timeout);
    else schedule(writing?WRITE:READ,ticks,9*(low+high)+stretch);
}

bool Esp32I2c::write_byte(u8 value,u64 ticks)
{
    if(ten_pending_) {
        ten_pending_=false;expect_address_=false;
        ten_address_=(ten_address_&0x300)|value;
        selected_=selected_ && bus_ && bus_->address(ten_address_,false,true,ticks);
        ten_valid_=selected_;read_mode_=false;return selected_;
    }
    if(expect_address_) {
        expect_address_=false;read_mode_=(value&1)!=0;
        if((value&0xf8)==0xf0) {
            const unsigned high=(value&6)<<7;
            if(read_mode_)selected_=ten_valid_ && (ten_address_&0x300)==high && bus_ &&
                bus_->address(ten_address_,true,true,ticks);
            else {
                ten_address_=high;ten_valid_=false;ten_pending_=true;
                selected_=bus_ && bus_->address_prefix(high>>8,ticks);
            }
        } else {
            ten_valid_=false;
            selected_=bus_ && bus_->address(value>>1,read_mode_,false,ticks);
        }
        return selected_;
    }
    return selected_ && !read_mode_ && bus_ && bus_->write(value,ticks);
}

void Esp32I2c::complete(u64 ticks)
{
    if(event_==WAIT_TX || event_==TIMEOUT) {
        status_|=4;raw_|=TIMED_OUT;halt();return;
    }
    if(bus_ && bus_->arbitration_lost() && event_!=END) {
        status_|=8;raw_|=ARB_LOST;selected_=busy_=false;
        bus_->abort();halt();return;
    }
    switch(event_) {
    case START:
        if(bus_)bus_->start(busy_,ticks);
        busy_=true;expect_address_=true;ten_pending_=false;selected_=false;
        raw_|=TRANS_START;finish_command(ticks);break;
    case WRITE: {
        const bool ack=write_byte(shift_,ticks);
        status_=(status_&~1u)|(ack?0:1);status_|=64;raw_|=BYTE_COMPLETE;
        if((active_command_&(1<<8)) && (!ack)!=((active_command_&(1<<9))!=0)) {
            raw_|=ACK_ERROR;halt();break;
        }
        if(--remaining_)schedule_byte(ticks);else finish_command(ticks);
        break;
    }
    case READ: {
        const bool ack=(active_command_&(1<<10))==0;
        u8 value=selected_ && read_mode_ && bus_?bus_->read(ack,ticks):0xff;
        if(registers_[0x04/4]&(1<<7))value=reverse_byte(value);
        if(rx_count_<32 && !(registers_[0x18/4]&(1<<12))) {
            rx_[(rx_head_+rx_count_)&31]=value;++rx_count_;
        } else raw_|=RX_OVERFLOW;
        status_|=64;raw_|=BYTE_COMPLETE;fifo_flags();
        if(--remaining_)schedule_byte(ticks);else finish_command(ticks);
        break;
    }
    case STOP:
        if(bus_ && busy_)bus_->stop(ticks);
        busy_=selected_=ten_pending_=ten_valid_=false;expect_address_=true;
        registers_[0x58/4+command_]|=DONE;raw_|=TRANS_COMPLETE;halt();break;
    case END:
        registers_[0x58/4+command_]|=DONE;raw_|=END_DETECT;halt();break;
    default:break;
    }
}

void Esp32I2c::advance(u64 ticks)
{
    if(!clock_enabled_ || held_reset_)return;
    while(active_ && deadline_!=NEVER && ticks>=deadline_)complete(deadline_);
}

void Esp32I2c::control(bool clock_enabled,bool held_reset,u64 ticks)
{
    advance(ticks);
    if(held_reset)reset();
    else if(clock_enabled_ && !clock_enabled)frozen_at_=ticks;
    else if(!clock_enabled_ && clock_enabled && deadline_!=NEVER) {
        const u64 elapsed=ticks-frozen_at_;
        deadline_=elapsed<NEVER-deadline_?deadline_+elapsed:NEVER;
    }
    clock_enabled_=clock_enabled;held_reset_=held_reset;
}

bool Esp32I2c::next_event(u64 ticks,u64 &delta) const
{
    if(!clock_enabled_ || held_reset_ || deadline_==NEVER)return false;
    delta=deadline_>ticks?deadline_-ticks:0;return true;
}

bool Esp32I2c::read(u32 offset,u64 ticks,u32 &value)
{
    if(offset&3)return false;
    advance(ticks);
    if(offset==0xf8){value=date_;return true;}
    if(offset>=sizeof(registers_) || offset==0x3c)return false;
    switch(offset) {
    case 0x08:
        value=status_|(busy_?16:0)|(rx_count_<<8)|(tx_count_<<18);
        if(active_) {
            if(event_==START)value|=1u<<28;
            else if(event_==STOP)value|=6u<<28;
            else if(event_==READ || event_==WRITE) {
                value|=(event_==READ?3u:expect_address_?1u:4u)<<24;
                value|=3u<<28;
            }
        }
        return true;
    case 0x14:
        value=rx_head_|(((rx_head_+rx_count_)&31)<<5)|(tx_head_<<10)|(((tx_head_+tx_count_)&31)<<15);return true;
    case 0x1c:
        value=rx_count_?rx_[rx_head_]:0;
        if(rx_count_){rx_head_=(rx_head_+1)&31;--rx_count_;}
        return true;
    case 0x20:value=raw_;return true;
    case 0x24:value=0;return true;
    case 0x2c:value=raw_&registers_[0x28/4];return true;
    default:value=registers_[offset/4];return true;
    }
}

bool Esp32I2c::write(u32 offset,u64 ticks,u32 value)
{
    error_=0;
    if(offset&3)return false;
    advance(ticks);
    if(offset==0xf8){if(!held_reset_)date_=value;return true;}
    if(offset>=sizeof(registers_))return false;
    if(held_reset_)return writable_mask(offset)!=0 || offset==0x1c;
    if(offset==0x1c) {
        if(!(registers_[0x18/4]&(1<<13)) && tx_count_<32) {
            tx_[(tx_head_+tx_count_)&31]=(u8)value;++tx_count_;
            if(active_ && event_==WAIT_TX)schedule_byte(clock_enabled_?ticks:frozen_at_);
        }
        fifo_flags();return true;
    }
    const u32 mask=writable_mask(offset);
    if(!mask)return false;
    value&=mask;
    if(offset==0x24) {raw_&=~value;fifo_flags();return true;}
    if(offset==0x04 && (value&32) && !active_) {
        if(!(value&16)){error_="ESP32 I2C slave transactions require an external master";return false;}
        if(registers_[0x18/4]&(1<<10)){error_="ESP32 I2C non-FIFO transactions are not implemented";return false;}
        if(!validate_commands())return false;
        registers_[offset/4]=value;active_=true;status_=0;command_=0;
        begin_command(ticks);
        if(!clock_enabled_)frozen_at_=ticks;
        return true;
    }
    if(offset==0x04 && active_)value|=32;
    registers_[offset/4]=value;
    if(offset==0x18) {
        if(value&(1<<12))rx_head_=rx_count_=0;
        if(value&(1<<13))tx_head_=tx_count_=0;
        fifo_flags();
    }
    return true;
}
