#ifndef BK_ESP_WIFI_FRAME_H
#define BK_ESP_WIFI_FRAME_H
#include "common.h"
#include "wifi_frame.h"

namespace esp_wifi_frame {
/* Legacy 2.4 GHz PHY duration including the hardware FCS. Callers validate
 * the hardware rate code (0..15 except4) before using this shared model. */
inline unsigned airtime_us(unsigned rate,unsigned length)
{
    static const unsigned ofdm[]={48,24,12,6,54,36,18,9};
    static const unsigned cck_twice[]={2,4,11,22};
    const unsigned bits=(length+4)*8;
    if(rate>=8) {
        const unsigned per_symbol=ofdm[rate-8]*4;
        return 26+4*((16+bits+6+per_symbol-1)/per_symbol);
    }
    const unsigned twice=cck_twice[rate&3];
    return (rate>=4?96:192)+(bits*2+twice-1)/twice;
}
/* IEEE 802.11 FCS uses the reflected Ethernet CRC-32 polynomial. Two
 * nibble lookups per octet avoid a bit-at-a-time loop without a large table. */
inline u32 fcs(const Bytes &bytes)
{
    return wifi_frame::crc32(bytes);
}
inline void append_word(Bytes &bytes,u32 value)
{
    for(unsigned byte=0;byte<4;++byte)bytes+=char(value>>(8*byte));
}
}
#endif
