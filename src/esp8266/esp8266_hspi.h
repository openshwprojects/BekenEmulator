#ifndef BK_ESP8266_HSPI_H
#define BK_ESP8266_HSPI_H

#include "esp32/esp32_spi.h"

/* ESP8266 SPI1/HSPI register adapter. The wire/FIFO transaction engine is
 * shared with ESP32; packed lengths, duplex input and reset differ here.
 * SPI0 at 0x60000200 remains the separate onboard flash controller. */
class Esp8266Hspi {
public:
    typedef Esp32Spi::Bus Bus;
    Esp8266Hspi() {reset();}
    void reset(u64 ticks=0);
    bool attach(Bus *bus) {return engine_.attach(bus);}
    bool read(u32 offset,u64 ticks,u32 &value);
    bool write(u32 offset,u64 ticks,u32 value);
    bool advance_if_due(u64 ticks) {return engine_.advance_if_due(ticks);}
    bool next_event(u64 ticks,u64 &delta) const {return engine_.next_event(ticks,delta);}
    bool interrupt() const {return engine_.interrupt();}
    const char *error() const {return error_?error_:engine_.error();}
private:
    Esp32Spi engine_;
    u32 user_,user1_,control2_,slave1_;
    const char *error_;
    static u32 translate(u32 offset);
    bool fail(const char *error) {error_=error;return false;}
};

#endif
