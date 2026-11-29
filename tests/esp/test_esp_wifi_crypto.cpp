#include "esp/esp_wifi_crypto.h"
#include "wpa2_ccmp.h"
#include "wpa2_tkip.h"
#include "esp32/esp32_wifi_dma.h"
#include "esp/esp_wifi_frame.h"
#include <stdio.h>

namespace {
typedef esp_wifi_crypto::Registers Registers;
typedef esp_wifi_crypto::Chip Chip;
void put(Registers &r,u32 address,const Bytes &bytes)
{
    for(unsigned i=0;i<bytes.size();++i) {
        const u32 at=(address+i)&~3u,shift=((address+i)&3)*8;
        r[at]=(r[at]&~(255u<<shift))|(u32(u8(bytes[i]))<<shift);
    }
}
void key(Registers &r,Chip chip,unsigned index,unsigned iface,unsigned id,
         unsigned match,const Bytes &peer,const Bytes &tk,unsigned cipher=3)
{
    const u32 base=(chip==esp_wifi_crypto::ESP32?0x3ff74400u:0x3ff21400u)+40*index;
    put(r,base,peer);r[base+4]=(r[base+4]&0xffffu)|(cipher<<18)|(match<<21)|(iface<<24)|(id<<30);
    put(r,base+8,tk);
    r[chip==esp_wifi_crypto::ESP32?0x3ff73814u:0x3ff2080cu]|=1u<<index;
    r[(chip==esp_wifi_crypto::ESP32?0x3ff73800u:0x3ff20800u)+4*iface]=0x10103;
}
Bytes frame(const Bytes &destination,const Bytes &source,bool qos=false)
{
    Bytes value(24,0);value[0]=qos?char(0x88):char(0x08);value[1]=2;
    value.replace(4,6,destination);value.replace(10,6,source);value.replace(16,6,source);
    if(qos) {value+=char(7);value+=char(0);}
    for(unsigned i=0;i<65;++i)value+=char(i);
    return value;
}
Bytes prepare(const Bytes &plain,const Bytes &wire,unsigned header,unsigned trailer=8)
{
    return wire.substr(0,header+8)+plain.substr(header)+Bytes(trailer,char(0xa5));
}
class CryptoBus:public XtensaBus {
public:
    std::map<u32,u8> memory;
    bool read(u32 address,unsigned size,u32 &value,bool) {
        value=0;for(unsigned i=0;i<size;++i)value|=u32(memory[address+i])<<(8*i);return true;
    }
    bool write(u32 address,unsigned size,u32 value) {
        for(unsigned i=0;i<size;++i)memory[address+i]=u8(value>>(8*i));
        return true;
    }
    void store(u32 address,const Bytes &value) {
        for(unsigned i=0;i<value.size();++i)memory[address+i]=u8(value[i]);
    }
    Bytes load(u32 address,unsigned count) {
        Bytes result;for(unsigned i=0;i<count;++i)result+=char(memory[address+i]);return result;
    }
    void desc(u32 at,u32 flags,u32 buffer,u32 next) {
        write(at,4,flags);write(at+4,4,buffer);write(at+8,4,next);
    }
};
class CryptoAir:public Esp8266WifiDma::Air {
public:
    Bytes frame;unsigned count;
    CryptoAir():count(0) {}
    bool transmit(const Esp8266WifiDma::Frame &value) {++count;frame=value.bytes;return true;}
};
}
int esp_wifi_crypto_tests()
{
    int checks=0;
#define CHECK(x) do {++checks;if(!(x)){printf("[FAIL] ESP Wi-Fi crypto line%d: %s\n",__LINE__,#x);return -1;}} while(0)
    const Bytes ap("\x02\x10\x20\x30\x40\x50",6),sta("\x02\xa1\xb2\xc3\xd4\xe5",6);
    Bytes tk;for(unsigned i=0;i<16;++i)tk+=char(i);
    for(unsigned c=0;c<2;++c) {
        const Chip chip=c?esp_wifi_crypto::ESP8266:esp_wifi_crypto::ESP32;
        const u32 keys=c?0x3ff21400u:0x3ff74400u,mask=c?0x3ff2080cu:0x3ff73814u;
        const u32 cfg=c?0x3ff20800u:0x3ff73800u,mac=c?0x3ff20c48u:0x3ff73000u;
        const u32 mac_mask=c?0x3ff20c58u:0x3ff73020u;
        Registers r;key(r,chip,9,1,0,c?2:3,sta,tk);
        esp_wifi_crypto::Failure failure;
        esp_wifi_crypto::Key decoded;
        CHECK(esp_wifi_crypto::read_key(r,chip,9,decoded));
        CHECK(decoded.valid && decoded.cipher==3 && decoded.interface_id==1 && decoded.key_id==0);
        CHECK(decoded.match==(c?2u:3u) && decoded.address==sta && decoded.temporal==tk);
        CHECK(esp_wifi_crypto::read_key(r,chip,24,decoded) && !decoded.valid);
        CHECK(!esp_wifi_crypto::read_key(r,chip,25,decoded) && !decoded.valid);
        unsigned iface=99;Bytes plain=frame(sta,ap),wire,actual,dma;
        CHECK(!esp_wifi_crypto::transmit_interface(r,chip,plain,iface));
        put(r,mac+8,ap);r[mac_mask+12]=0x10000;
        CHECK(esp_wifi_crypto::transmit_interface(r,chip,plain,iface) && iface==1);
        r[mac_mask+12]=0;CHECK(!esp_wifi_crypto::transmit_interface(r,chip,plain,iface));
        r[mac_mask+12]=0x10000;
        CHECK(wpa2_ccmp::encrypt(tk,plain,0x010203040506ull,0,wire));
        Bytes prepared=prepare(plain,wire,24);const Registers before=r;
        CHECK(esp_wifi_crypto::encrypt(r,chip,1,prepared,actual) && actual==wire);
        CHECK(r==before); // Firmware owns key and PN state.
        CHECK(esp_wifi_crypto::encrypt(r,chip,1,prepared,prepared) && prepared==wire);
        CHECK(!esp_wifi_crypto::encrypt(r,chip,0,prepare(plain,wire,24),actual) && actual.empty());
        r[cfg]=0x10103;
        CHECK(!esp_wifi_crypto::encrypt(r,chip,0,prepare(plain,wire,24),actual));
        CHECK(!esp_wifi_crypto::encrypt(r,chip,2,prepare(plain,wire,24),actual));
        Registers invalid=r;invalid[mask]=0;
        CHECK(!esp_wifi_crypto::encrypt(invalid,chip,1,prepare(plain,wire,24),actual));
        invalid=r;invalid[cfg+4]=0x30000;
        CHECK(!esp_wifi_crypto::encrypt(invalid,chip,1,prepare(plain,wire,24),actual));
        invalid=r;invalid[keys+9*40+4]^=1u<<30;
        CHECK(!esp_wifi_crypto::encrypt(invalid,chip,1,prepare(plain,wire,24),actual));
        invalid=r;invalid[keys+9*40]^=0x100;
        CHECK(!esp_wifi_crypto::encrypt(invalid,chip,1,prepare(plain,wire,24),actual));
        invalid=r;invalid[keys+9*40+4]^=1u<<18;
        CHECK(!esp_wifi_crypto::encrypt(invalid,chip,1,prepare(plain,wire,24),actual));
        // Incoming QoS data uses the transmitter's pairwise entry.
        plain=frame(ap,sta,true);plain[1]=1;
        CHECK(wpa2_ccmp::encrypt(tk,plain,9,0,wire));
        CHECK(esp_wifi_crypto::decrypt(r,chip,1,wire,dma,0,&failure) && failure==esp_wifi_crypto::NONE);
        CHECK(dma.size()==wire.size() && dma.substr(0,34)==wire.substr(0,34));
        CHECK(dma.substr(34,65)==plain.substr(26) && dma.substr(dma.size()-8)==wire.substr(wire.size()-8));
        CHECK((u8(dma[1])&0x40)!=0);
        CHECK(esp_wifi_crypto::decrypt(r,chip,1,wire,wire) && wire==dma);
        CHECK(wpa2_ccmp::encrypt(tk,plain,9,0,wire));
        const Registers unchanged=r;
        for(unsigned i=34;i<wire.size();++i) {
            Bytes corrupt=wire;corrupt[i]^=1;
            CHECK(!esp_wifi_crypto::decrypt(r,chip,1,corrupt,dma,0,&failure) && dma.empty() && failure==esp_wifi_crypto::AUTHENTICATION);
        }
        CHECK(r==unchanged);
        CHECK(!esp_wifi_crypto::decrypt(r,chip,0,wire,dma));
        CHECK(esp_wifi_crypto::decrypt(r,chip,1,wire,dma));
        CHECK(esp_wifi_crypto::decrypt(r,chip,1,wire,dma)); // Replay check is guest-owned.
        // Group entries use interface+key ID, independently of a pairwise key.
        key(r,chip,1,1,2,6,ap,tk);plain=frame(Bytes(6,char(0xff)),ap);
        CHECK(wpa2_ccmp::encrypt(tk,plain,22,2,wire));
        CHECK(esp_wifi_crypto::encrypt(r,chip,1,prepare(plain,wire,24),actual) && actual==wire);
        CHECK(esp_wifi_crypto::decrypt(r,chip,1,wire,dma) && dma.substr(32,65)==plain.substr(24));
        invalid=r;invalid[mask]&=~(1u<<1);
        CHECK(!esp_wifi_crypto::decrypt(invalid,chip,1,wire,dma,0,&failure) && failure==esp_wifi_crypto::NO_KEY);
        invalid=r;invalid[keys+40+4]^=1u<<30;
        CHECK(!esp_wifi_crypto::decrypt(invalid,chip,1,wire,dma));
        plain[0]=char(0xc0);plain[1]=0;
        CHECK(wpa2_ccmp::encrypt(tk,plain,23,2,wire));
        CHECK(!esp_wifi_crypto::decrypt(r,chip,1,wire,dma,0,&failure) && failure==esp_wifi_crypto::UNSUPPORTED);
        CHECK(!esp_wifi_crypto::encrypt(r,chip,1,prepare(plain,wire,24),actual));
        CHECK(!esp_wifi_crypto::decrypt(r,chip,1,Bytes(3,0),dma,0,&failure) && failure==esp_wifi_crypto::INVALID_HEADER);
        CHECK(!esp_wifi_crypto::encrypt(r,chip,1,Bytes(3,0),actual));

        // SDK key installation writes TK16,RX Michael8,TX Michael8.
        // Distinct keys prove both directions and the unfragmented hardware
        // MIC/ICV path; IV/TSC ownership remains with the guest.
        const Bytes rxmic("receive!",8),txmic("transmit",8);
        key(r,chip,9,1,0,c?2:3,sta,tk+rxmic+txmic,2);
        CHECK(esp_wifi_crypto::read_key(r,chip,9,decoded));
        CHECK(decoded.cipher==2 && decoded.temporal==tk &&
              decoded.receive_mic==rxmic && decoded.transmit_mic==txmic);
        plain=frame(sta,ap,true);
        CHECK(wpa2_tkip::encrypt(tk,txmic,plain,0x010203040500ull,0,wire));
        prepared=prepare(plain,wire,26,12);const Registers tkip_before=r;
        // TSC0=0 can look like CCMP's reserved byte. Key RAM decides cipher.
        CHECK(esp_wifi_crypto::valid_protected_frame(wire));
        CHECK(esp_wifi_crypto::encrypt(r,chip,1,prepared,actual) && actual==wire);
        CHECK(esp_wifi_crypto::encrypt(r,chip,1,prepared,prepared) && prepared==wire);
        CHECK(r==tkip_before);
        Bytes decoded_plain;
        CHECK(wpa2_tkip::decrypt(tk,txmic,actual,decoded_plain));
        CHECK(!wpa2_tkip::decrypt(tk,rxmic,actual,decoded_plain));
        plain=frame(ap,sta,true);plain[1]=1;
        CHECK(wpa2_tkip::encrypt(tk,rxmic,plain,0x010203040506ull,0,wire));
        CHECK(esp_wifi_crypto::decrypt(r,chip,1,wire,dma));
        wpa2_tkip::Header tkip_header;
        CHECK(wpa2_tkip::decrypt(tk,rxmic,wire,decoded_plain,&tkip_header,true));
        CHECK(dma==wire.substr(0,34)+decoded_plain.substr(26) && dma.size()==wire.size());
        CHECK(dma.substr(34,65)==plain.substr(26));
        CHECK(esp_wifi_crypto::decrypt(r,chip,1,wire,wire) && wire==dma);
        CHECK(wpa2_tkip::encrypt(tk,rxmic,plain,0x010203040506ull,0,wire));
        for(unsigned i=34;i<wire.size();++i) {
            Bytes corrupt=wire;corrupt[i]^=1;
            CHECK(!esp_wifi_crypto::decrypt(r,chip,1,corrupt,dma,0,&failure) && dma.empty() && failure==esp_wifi_crypto::BAD_ICV);
        }
        Bytes with_mic,invalid_mic;
        CHECK(wpa2_tkip::decrypt_mpdu(tk,wire,with_mic));
        with_mic[with_mic.size()-1]^=1;
        CHECK(wpa2_tkip::encrypt_mpdu(tk,with_mic,0x010203040506ull,0,invalid_mic));
        CHECK(wpa2_tkip::decrypt_mpdu(tk,invalid_mic,decoded_plain)); // ICV is valid.
        CHECK(!esp_wifi_crypto::decrypt(r,chip,1,invalid_mic,dma,0,&failure) && dma.empty() && failure==esp_wifi_crypto::BAD_MIC);
        CHECK(r==tkip_before);
        Bytes fragmented=prepare(plain,wire,26,12);fragmented[1]|=4;
        CHECK(!esp_wifi_crypto::encrypt(r,chip,1,fragmented,actual) && actual.empty());
        fragmented=wire;fragmented[22]|=1;
        CHECK(!esp_wifi_crypto::decrypt(r,chip,1,fragmented,dma,0,&failure) && dma.empty() && failure==esp_wifi_crypto::UNSUPPORTED);
        key(r,chip,1,1,2,6,ap,tk+rxmic+txmic,2);
        plain=frame(Bytes(6,char(0xff)),ap);
        CHECK(wpa2_tkip::encrypt(tk,txmic,plain,77,2,wire));
        CHECK(esp_wifi_crypto::encrypt(r,chip,1,prepare(plain,wire,24,12),actual) && actual==wire);
        CHECK(wpa2_tkip::encrypt(tk,rxmic,plain,78,2,wire));
        CHECK(esp_wifi_crypto::decrypt(r,chip,1,wire,dma) && dma.substr(32,65)==plain.substr(24));
        invalid=r;invalid[mask]&=~(1u<<1);
        CHECK(!esp_wifi_crypto::decrypt(invalid,chip,1,wire,dma));

        // Exercise descriptor-to-air and wire-to-descriptor integration.
        // Hardware retains the original wire FCS after decrypting in place.
        for(unsigned cipher=2;cipher<=3;++cipher) {
        const unsigned trailer=cipher==2?12:8;
        const u32 desc=0x3ffe8000,buffer=0x3fff0000,next=desc+16;
        CryptoBus bus;CryptoAir air;r.clear();key(r,chip,9,1,0,c?2:3,sta,tk+rxmic+txmic,cipher);
        put(r,mac+8,ap);r[mac_mask+8]=0xffffffffu;r[mac_mask+12]=0x1ffff;
        plain=frame(sta,ap);
        CHECK(cipher==2?wpa2_tkip::encrypt(tk,txmic,plain,41,0,wire):wpa2_ccmp::encrypt(tk,plain,41,0,wire));
        prepared=prepare(plain,wire,24,trailer);
        bus.store(buffer,prepared+Bytes(4,char(0xa5)));
        bus.desc(desc,0xc0000000u|(u32(wire.size()+4)<<12),buffer,0);
        const Bytes original=bus.load(buffer,unsigned(wire.size()+4));
        std::string error;
        if(c) {
            Esp8266WifiDma dma_engine(bus);dma_engine.set_air(&air);
            r[0x3ff20dc8]=u32(wire.size()+4)|(11u<<12);
            CHECK(dma_engine.write(r,0x3ff20dc4,0xc1000000u|(desc&0x3ffffu),0,&error)==Esp8266WifiDma::ACCEPTED);
            dma_engine.advance(r,1000000);
        } else {
            esp32_wifi_dma::Transmitter transmitter;r[0x3ff74258]=u32(wire.size()+4)|(11u<<12);
            CHECK(transmitter.write(bus,r,0x3ff73d20,0xc0000000u|(desc&0xfffffu),&air,0,&error));
            u64 deadline;while(transmitter.next_event(deadline))transmitter.advance(r,&air,deadline);
        }
        CHECK(air.count==1 && air.frame==wire && error.empty());
        CHECK(bus.load(buffer,unsigned(wire.size()+4))==original);
        plain=frame(ap,sta,true);plain[1]=1;plain.replace(16,6,ap);
        CHECK(cipher==2?wpa2_tkip::encrypt(tk,rxmic,plain,42,0,wire):wpa2_ccmp::encrypt(tk,plain,42,0,wire));
        bus.desc(desc,0x80000100u,buffer,next);bus.desc(next,0x80000100u,buffer+256,0);
        Esp8266WifiDma::RxInfo info;Esp8266WifiDma receiver(bus);
        if(c) {
            r[0x3ff20004]=0x80000000u;r[0x3ff20008]=desc;
            put(r,0x3ff20c30,ap);r[0x3ff20c40]=0xffffffffu;r[0x3ff20c44]=0x1ffff;
            CHECK(receiver.receive(r,wire,info,0,&error)==Esp8266WifiDma::RX_ACCEPTED);
            receiver.advance(r,1000000);
        } else {
            r[0x3ff73084]=0x80000000u;r[0x3ff7308c]=desc;
            CHECK(esp32_wifi_dma::receive(bus,r,wire,info,0,&error)==Esp8266WifiDma::RX_ACCEPTED);
        }
        const u32 data=buffer+(c?12:28);
        CHECK(bus.load(data,34)==wire.substr(0,34));
        CHECK(bus.load(data+34,65)==plain.substr(26));
        if(cipher==2) {
            CHECK(wpa2_tkip::decrypt(tk,rxmic,wire,decoded_plain,0,true));
            CHECK(bus.load(data+34,77)==decoded_plain.substr(26));
        } else CHECK(bus.load(data+unsigned(wire.size())-8,8)==wire.substr(wire.size()-8));
        u32 crc=0;CHECK(bus.read(data+unsigned(wire.size()),4,crc,false) && crc==esp_wifi_frame::fcs(wire));
        bus.desc(desc,0x80000100u,buffer,next);receiver.reset();
        if(c)r[0x3ff20008]=desc;else r[0x3ff7308c]=desc;
        const Bytes untouched=bus.load(buffer,256);wire[40]^=1;
        CHECK((c?receiver.receive(r,wire,info,0,&error):
            esp32_wifi_dma::receive(bus,r,wire,info,0,&error))==Esp8266WifiDma::RX_FILTERED);
        CHECK(!error.empty() && bus.load(buffer,256)==untouched);
        u32 flags=0;CHECK(bus.read(desc,4,flags,false) && flags==0x80000100u);
        wire[40]^=1; // Restore authentication before testing missing keys.
        const Registers installed=r;r[mask]=0;
        CHECK((c?receiver.receive(r,wire,info,0,&error):
            esp32_wifi_dma::receive(bus,r,wire,info,0,&error))==Esp8266WifiDma::RX_FILTERED);
        CHECK(bus.load(buffer,256)==untouched && bus.read(desc,4,flags,false) && flags==0x80000100u);
        r=installed;r[keys+9*40+4]=(r[keys+9*40+4]&~(7u<<18))|(5u<<18);
        CHECK((c?receiver.receive(r,wire,info,0,&error):
            esp32_wifi_dma::receive(bus,r,wire,info,0,&error))==Esp8266WifiDma::RX_INVALID);
        CHECK(!error.empty() && bus.load(buffer,256)==untouched);
        r=installed;
        if(cipher==2) {
            wire[22]|=1;
            CHECK((c?receiver.receive(r,wire,info,0,&error):
                esp32_wifi_dma::receive(bus,r,wire,info,0,&error))==Esp8266WifiDma::RX_INVALID);
            CHECK(!error.empty() && bus.load(buffer,256)==untouched);
        }
        }
    }
#undef CHECK
    return checks;
}
