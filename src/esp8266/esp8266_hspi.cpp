#include "esp8266/esp8266_hspi.h"

u32 Esp8266Hspi::translate(u32 offset)
{
    if(offset<=0x24)return offset;
    if(offset>=0x28 && offset<=0x3c)return offset+8;
    if(offset>=0x40 && offset<0x80)return offset+0x40;
    return offset==0xfc?offset:~0u;
}

void Esp8266Hspi::reset(u64 ticks)
{
    engine_.reset(ticks);user_=0x80000040;user1_=0x5c000007;control2_=slave1_=0;error_=0;
    engine_.write(0x14,ticks,0);
    engine_.write(0x38,ticks,0);
    engine_.write(0x3c,ticks,0);
}

bool Esp8266Hspi::read(u32 offset,u64 ticks,u32 &value)
{
    error_=0;
    if(offset&3)return false;
    if(offset==0x1c){engine_.advance_if_due(ticks);value=user_;return true;}
    if(offset==0x20){engine_.advance_if_due(ticks);value=user1_;return true;}
    if(offset==0x14){engine_.advance_if_due(ticks);value=control2_;return true;}
    if(offset==0x34){engine_.advance_if_due(ticks);value=slave1_;return true;}
    if(offset==0xf8) {
        engine_.read(0,ticks,value);
        if(value)return fail("ESP8266 HSPI internal phase-state read while busy is not implemented");
        return true;
    }
    const u32 mapped=translate(offset);
    return mapped!=~0u && engine_.read(mapped,ticks,value);
}

bool Esp8266Hspi::write(u32 offset,u64 ticks,u32 value)
{
    error_=0;
    if(offset&3)return false;
    if(offset==0x1c) {
        if(value&4)return fail("ESP8266 HSPI flash operation mode is not implemented");
        // DOUTDIN captures MISO during MOSI even without a separate MISO phase.
        // Arduino SPI uses exactly this configuration for transfer()/transferBytes().
        const u32 normalized=value|((value&1) && (value&(1u<<27))?1u<<28:0);
        if(!engine_.write(offset,ticks,normalized))return false;
        user_=value&0xfffffcf1;return true;
    }
    if(offset==0x20) {
        if(!engine_.write(0x20,ticks,value&0xfc0000ff) ||
           !engine_.write(0x28,ticks,(value>>17)&511) ||
           !engine_.write(0x2c,ticks,(value>>8)&511))return false;
        user1_=value;return true;
    }
    if(offset==0x14) {
        // ESP8266 reserves the low16 bits; ESP32 places CS timing there.
        if(!engine_.write(offset,ticks,value&0xffff0000))return false;
        control2_=value&0xffff0000;return true;
    }
    if(offset==0x2c) {
        // PIN.slave_mode is bit19; SLAVE.slave_mode is separately bit30.
        if(value&(1u<<19))return fail("ESP8266 HSPI slave operation is not implemented");
        return engine_.write(0x34,ticks,value&0x20000007);
    }
    if(offset==0x30) {
        if(!engine_.write(0x38,ticks,value&0xf8000fff))return false;
        // ESP8266 SDK spi_set_mode() asserts SYNC_RESET once; this is a
        // pulse, not the ESP32 level reset that software later deasserts.
        return !(value&0x80000000u) || engine_.write(0x38,ticks,value&0x78000fef);
    }
    if(offset==0x34) {
        // Slave buffer lengths live here on8266, unlike ESP32. Configuration
        // round-trips, while enabling slave operation remains unsupported.
        engine_.advance_if_due(ticks);slave1_=value;return true;
    }
    const u32 mapped=translate(offset);
    return mapped!=~0u && engine_.write(mapped,ticks,value);
}
