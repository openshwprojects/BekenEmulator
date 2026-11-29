#ifndef BK_WIFI_FRAME_H
#define BK_WIFI_FRAME_H
#include "common.h"

namespace wifi_frame {
/* Shared PV0 management/data layout. Cipher-specific restrictions belong to
 * the caller; HT Control is included in the length but is not authenticated
 * by CCMP. All outputs are reset on a malformed/truncated header. */
inline bool layout(const Bytes &frame,unsigned &size,unsigned &priority,bool &management)
{
    size=priority=0;management=false;
    if(frame.size()<24)return false;
    const unsigned fc=u8(frame[0])|(unsigned(u8(frame[1]))<<8),type=(fc>>2)&3;
    if((fc&3) || (type!=0 && type!=2) || (type==0 && (fc&0x300)))return false;
    const bool addr4=type==2 && (fc&0x300)==0x300,qos=type==2 && (fc&0x80);
    const unsigned length=24+(addr4?6:0)+(qos?2:0)+(((qos || type==0) && (fc&0x8000))?4:0);
    if(frame.size()<length)return false;
    size=length;management=type==0;priority=qos?u8(frame[24+(addr4?6:0)])&15:0;
    return true;
}
/* Reflected IEEE CRC-32, shared by 802.11 FCS and TKIP ICV. */
inline u32 crc32(const Bytes &bytes)
{
    static const u32 table[16]={
        0x00000000u,0x1db71064u,0x3b6e20c8u,0x26d930acu,
        0x76dc4190u,0x6b6b51f4u,0x4db26158u,0x5005713cu,
        0xedb88320u,0xf00f9344u,0xd6d6a3e8u,0xcb61b38cu,
        0x9b64c2b0u,0x86d3d2d4u,0xa00ae278u,0xbdbdf21cu
    };
    u32 crc=0xffffffffu;
    for(size_t i=0;i<bytes.size();++i) {
        crc^=u8(bytes[i]);crc=(crc>>4)^table[crc&15];crc=(crc>>4)^table[crc&15];
    }
    return ~crc;
}
}
#endif
