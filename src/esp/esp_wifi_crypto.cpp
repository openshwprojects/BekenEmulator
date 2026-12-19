#include "esp/esp_wifi_crypto.h"
#include "wpa2_ccmp.h"
#include "wpa2_tkip.h"
#include "wifi_frame.h"

namespace esp_wifi_crypto {
namespace {
u32 reg(const Registers &r,u32 address)
{
    Registers::const_iterator it=r.find(address);return it==r.end()?0:it->second;
}
Bytes bytes(const Registers &r,u32 address,unsigned count)
{
    Bytes result;result.reserve(count);
    for(unsigned i=0;i<count;++i)result+=char(reg(r,(address+i)&~3u)>>(((address+i)&3)*8));
    return result;
}
bool fail(std::string *error,const char *message) {if(error)*error=message;return false;}
bool reject(std::string *error,Failure *failure,Failure kind,const char *message)
{if(failure)*failure=kind;return fail(error,message);}
struct Header {
    unsigned header_size,key_id;bool management;
    Header():header_size(0),key_id(0),management(false) {}
};
bool layout(const Bytes &frame,Header &header)
{
    unsigned priority=0;
    if(!wifi_frame::layout(frame,header.header_size,priority,header.management) ||
       !(u8(frame[1])&0x40) || frame.size()<header.header_size+8 ||
       (u8(frame[header.header_size+3])&63)!=32)return false;
    header.key_id=u8(frame[header.header_size+3])>>6;return true;
}
bool select_key(const Registers &r,Chip chip,unsigned iface,const Bytes &frame,
                const Header &header,bool transmitting,Key &key,std::string *error,Failure *failure=0)
{
    if(iface>1)return reject(error,failure,UNSUPPORTED,"unsupported Wi-Fi crypto interface");
    const u32 ctrl_base=chip==ESP32S3?0x60033800u:(chip==ESP32?0x3ff73800u:0x3ff20800u);
    const u32 mask_reg=chip==ESP32S3?0x60033814u:(chip==ESP32?0x3ff73814u:0x3ff2080cu);
    const u32 control=reg(r,ctrl_base+4*iface);
    /* Both official HALs enable with 0x10103/0x10303 and disable with
     * 0x30000. NONOS3.0.5 enables with0x30303. */
    if((control&3)!=3)return reject(error,failure,DISABLED,"Wi-Fi crypto engine is disabled");
    if(header.management)return reject(error,failure,UNSUPPORTED,"ESP Wi-Fi protected management DMA is unsupported");
    const bool group=(u8(frame[4])&1)!=0;
    const Bytes peer=frame.substr(transmitting?4:10,6);
    const u32 mask=reg(r,mask_reg)&0x1ffffffu;
    for(unsigned index=0;index<25;++index) {
        if(!(mask&(1u<<index)))continue;
        Key candidate;read_key(r,chip,index,candidate);
        if(candidate.interface_id!=iface || candidate.key_id!=header.key_id)continue;
        /* SDK group entries have match=6, peer entries=2/3. Bit2 selects
         * the group lookup; peer lookups additionally compare the MAC. */
        if(group ? candidate.match!=6 :
           ((candidate.match!=2 && candidate.match!=3) || candidate.address!=peer))continue;
        if(candidate.cipher!=2 && candidate.cipher!=3)
            return reject(error,failure,UNSUPPORTED,"ESP Wi-Fi key uses an unsupported cipher");
        key=candidate;return true;
    }
    return reject(error,failure,NO_KEY,"ESP Wi-Fi key does not match the interface, address and key ID");
}
}
bool read_key(const Registers &r,Chip chip,unsigned index,Key &key)
{
    key=Key();if(index>=25)return false;
    const u32 base=(chip==ESP32S3?0x60034400u:(chip==ESP32?0x3ff74400u:0x3ff21400u))+40*index;
    const u32 mask_reg=chip==ESP32S3?0x60033814u:(chip==ESP32?0x3ff73814u:0x3ff2080cu);
    const u32 high=reg(r,base+4);
    /* IDF hal_crypto_set_key_entry and ESP8266 RTOS wDev_Insert_KeyEntry:
     * MAC[0..5], cipher[20:18], match[23:21], interface[25:24], keyID[31:30],
     * then 32 key bytes. The two chips keep validity in different words. */
    key.valid=(reg(r,mask_reg)&(1u<<index))!=0;
    key.cipher=(high>>18)&7;key.match=(high>>21)&7;
    key.interface_id=(high>>24)&((chip==ESP32 || chip==ESP32S3)?3:1);key.key_id=high>>30;
    key.address=bytes(r,base,6);key.temporal=bytes(r,base+8,16);
    /* ESP32 esp_wifi_set_ap_key_internal and NONOS wpa_auth_set_key swap
     * authenticator Michael keys before writing RAM: TK16,RX MIC8,TX MIC8. */
    if(key.cipher==2) {
        key.receive_mic=bytes(r,base+24,8);key.transmit_mic=bytes(r,base+32,8);
    }
    return true;
}
bool transmit_interface(const Registers &r,Chip chip,const Bytes &frame,unsigned &iface)
{
    if(frame.size()<16)return false;
    const Bytes transmitter=frame.substr(10,6);
    for(unsigned i=0;i<2;++i) {
        const u32 address=(chip==ESP32S3?0x60033040u:(chip==ESP32?0x3ff73000u:0x3ff20c48u))+8*i;
        const u32 mask=(chip==ESP32S3?0x60033060u:(chip==ESP32?0x3ff73020u:0x3ff20c58u))+8*i;
        if((reg(r,mask+4)&0x10000u) && bytes(r,address,6)==transmitter) {iface=i;return true;}
    }
    return false;
}
bool valid_protected_frame(const Bytes &frame)
{
    wpa2_ccmp::Header ccmp;wpa2_tkip::Header tkip;
    return wpa2_ccmp::inspect(frame,ccmp) || wpa2_tkip::inspect(frame,tkip);
}
bool encrypt(const Registers &r,Chip chip,unsigned iface,const Bytes &prepared,
             Bytes &wire,std::string *error)
{
    if(error)error->clear();
    Header header;Key key;
    if(!layout(prepared,header)) {
        wire.clear();return fail(error,"invalid ESP Wi-Fi protected TX header");
    }
    if(!select_key(r,chip,iface,prepared,header,true,key,error)) {wire.clear();return false;}
    if(key.cipher==2) {
        wpa2_tkip::Header tkip;
        if(!wpa2_tkip::inspect(prepared,tkip) || prepared.size()<header.header_size+20) {
            wire.clear();return fail(error,"invalid ESP Wi-Fi TKIP TX header or trailer reservation");
        }
        const Bytes plain=prepared.substr(0,header.header_size)+
            prepared.substr(header.header_size+8,prepared.size()-header.header_size-20);
        if(!wpa2_tkip::encrypt(key.temporal,key.transmit_mic,plain,tkip.packet_number,header.key_id,wire))
            return fail(error,"fragmented or invalid ESP Wi-Fi TKIP TX frame");
        return true;
    }
    wpa2_ccmp::Header ccmp;
    if(!wpa2_ccmp::inspect(prepared,ccmp)) {
        wire.clear();return fail(error,"invalid ESP Wi-Fi CCMP TX header or MIC reservation");
    }
    const Bytes plain=prepared.substr(0,header.header_size)+
        prepared.substr(header.header_size+8,prepared.size()-header.header_size-16);
    if(!wpa2_ccmp::encrypt(key.temporal,plain,ccmp.packet_number,header.key_id,wire))
        return fail(error,"invalid ESP Wi-Fi CCMP TX frame");
    return true;
}
bool decrypt(const Registers &r,Chip chip,unsigned iface,const Bytes &wire,
             Bytes &dma,std::string *error,Failure *failure)
{
    if(error)error->clear();
    if(failure)*failure=NONE;
    Header header;Key key;Bytes plain;
    if(!layout(wire,header)) {
        dma.clear();return reject(error,failure,INVALID_HEADER,"invalid ESP Wi-Fi protected RX header");
    }
    if(!select_key(r,chip,iface,wire,header,false,key,error,failure)) {dma.clear();return false;}
    if(key.cipher==2) {
        if((u8(wire[1])&4) || (u8(wire[22])&15)) {
            dma.clear();return reject(error,failure,UNSUPPORTED,"ESP Wi-Fi TKIP fragmented RX is unsupported");
        }
        wpa2_tkip::Header tkip;wpa2_tkip::Failure tkip_failure;
        if(!wpa2_tkip::decrypt(key.temporal,key.receive_mic,wire,plain,&tkip,true,&tkip_failure)) {
            dma.clear();
            if(tkip_failure==wpa2_tkip::BAD_ICV)
                return reject(error,failure,BAD_ICV,"ESP Wi-Fi TKIP ICV authentication failed");
            if(tkip_failure==wpa2_tkip::BAD_MIC)
                return reject(error,failure,BAD_MIC,"ESP Wi-Fi TKIP Michael authentication failed");
            return reject(error,failure,tkip_failure==wpa2_tkip::INVALID_FRAME?INVALID_HEADER:UNSUPPORTED,
                          "Invalid or unsupported ESP Wi-Fi TKIP RX frame");
        }
        Bytes result=wire.substr(0,header.header_size+8)+plain.substr(header.header_size);
        dma.swap(result);return true;
    }
    if(!wpa2_ccmp::decrypt(key.temporal,wire,plain)) {
        dma.clear();return reject(error,failure,AUTHENTICATION,"ESP Wi-Fi CCMP authentication failed");
    }
    Bytes result=wire;
    result.replace(header.header_size+8,plain.size()-header.header_size,
                   plain,header.header_size,plain.size()-header.header_size);
    dma.swap(result);return true;
}
}
