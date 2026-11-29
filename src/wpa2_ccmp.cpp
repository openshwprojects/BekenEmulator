#include "wpa2_ccmp.h"
#include "crypto_prims.h"
#include "wifi_frame.h"
#include <string.h>

namespace wpa2_ccmp {
namespace {
/* AAD/nonce rules follow IEEE802.11 and Espressif's supplied hostap
 * components/wpa_supplicant/src/crypto/ccmp.c. CCM uses L=2 and an8-byte
 * authentication tag; AES key expansion is shared by all blocks of a frame. */
bool layout(const Bytes &frame,Header &header)
{
    header=Header();
    return wifi_frame::layout(frame,header.header_size,header.priority,header.management);
}
unsigned authenticated_header(const Bytes &frame,const Header &header,u8 aad[30])
{
    unsigned fc=u8(frame[0])|(unsigned(u8(frame[1]))<<8);
    const bool addr4=!header.management && (fc&0x300)==0x300;
    const bool qos=!header.management && (fc&0x80);
    if(!header.management)fc&=~0x70u;
    if(qos)fc&=~0x8000u;
    fc=(fc&~0x3800u)|0x4000u; // Retry, Power Management and More Data are mutable.
    aad[0]=u8(fc);aad[1]=u8(fc>>8);
    memcpy(aad+2,frame.data()+4,18);
    aad[20]=u8(frame[22])&15;aad[21]=0; // Preserve fragment number, mask sequence.
    unsigned length=22;
    if(addr4) {memcpy(aad+length,frame.data()+24,6);length+=6;}
    if(qos) {aad[length++]=u8(header.priority);aad[length++]=0;}
    return length;
}
void nonce_for(const Bytes &frame,const Header &header,u8 nonce[13])
{
    nonce[0]=u8(header.priority|(header.management?16:0));
    memcpy(nonce+1,frame.data()+10,6);
    for(unsigned i=0;i<6;++i)nonce[7+i]=u8(header.packet_number>>(8*(5-i)));
}
void authenticate(const Aes &aes,const u8 nonce[13],const u8 *aad,unsigned aad_size,
                  const u8 *body,unsigned body_size,u8 tag[8])
{
    u8 block[16]={0},state[16],auth[32]={0};
    block[0]=0x59; // Adata=1, M=8, L=2.
    memcpy(block+1,nonce,13);block[14]=u8(body_size>>8);block[15]=u8(body_size);
    aes.encrypt_block(block,state);
    auth[1]=u8(aad_size);memcpy(auth+2,aad,aad_size);
    for(unsigned offset=0;offset<aad_size+2;offset+=16) {
        for(unsigned i=0;i<16;++i)state[i]^=auth[offset+i];
        aes.encrypt_block(state,state);
    }
    for(unsigned offset=0;offset<body_size;offset+=16) {
        const unsigned count=body_size-offset<16?body_size-offset:16;
        for(unsigned i=0;i<count;++i)state[i]^=body[offset+i];
        aes.encrypt_block(state,state);
    }
    block[0]=1;block[14]=block[15]=0;
    aes.encrypt_block(block,block);
    for(unsigned i=0;i<8;++i)tag[i]=state[i]^block[i];
}
void counter_stream(const Aes &aes,const u8 nonce[13],const u8 *input,unsigned size,u8 *output)
{
    u8 counter[16]={0},stream[16];counter[0]=1;memcpy(counter+1,nonce,13);
    for(unsigned offset=0,number=1;offset<size;offset+=16,++number) {
        counter[14]=u8(number>>8);counter[15]=u8(number);
        aes.encrypt_block(counter,stream);
        const unsigned count=size-offset<16?size-offset:16;
        for(unsigned i=0;i<count;++i)output[offset+i]=input[offset+i]^stream[i];
    }
}
}
bool inspect(const Bytes &wire,Header &header)
{
    Header parsed;
    if(!layout(wire,parsed) || !(u8(wire[1])&0x40) ||
       wire.size()<parsed.header_size+16 || wire.size()-parsed.header_size-16>65535) {
        header=Header();return false;
    }
    const u8 *iv=(const u8 *)wire.data()+parsed.header_size;
    if(iv[2] || (iv[3]&0x3f)!=0x20) {header=Header();return false;}
    parsed.key_id=iv[3]>>6;parsed.packet_number=iv[0]|(u64(iv[1])<<8);
    for(unsigned i=2;i<6;++i)parsed.packet_number|=u64(iv[i+2])<<(8*i);
    header=parsed;return true;
}
bool encrypt(const Bytes &tk,const Bytes &plain,u64 pn,unsigned key_id,Bytes &wire)
{
    Header header;
    if(tk.size()!=16 || pn>0xffffffffffffull || key_id>3 ||
       !layout(plain,header) || plain.size()-header.header_size>65535) {
        wire.clear();return false;
    }
    header.packet_number=pn;header.key_id=key_id;
    Bytes result=plain.substr(0,header.header_size);result[1]=char(u8(result[1])|0x40);
    result+=char(pn);result+=char(pn>>8);result+=char(0);result+=char(0x20|(key_id<<6));
    for(unsigned i=2;i<6;++i)result+=char(pn>>(8*i));
    const unsigned size=(unsigned)(plain.size()-header.header_size),offset=(unsigned)result.size();
    result.resize(offset+size+8);
    u8 aad[30],nonce[13],tag[8];
    const unsigned aad_size=authenticated_header(plain,header,aad);
    nonce_for(plain,header,nonce);const Aes aes(tk);
    authenticate(aes,nonce,aad,aad_size,(const u8 *)plain.data()+header.header_size,size,tag);
    counter_stream(aes,nonce,(const u8 *)plain.data()+header.header_size,size,(u8 *)&result[offset]);
    memcpy(&result[offset+size],tag,8);wire.swap(result);return true;
}
bool decrypt(const Bytes &tk,const Bytes &wire,Bytes &plain,Header *header)
{
    Header parsed;
    if(tk.size()!=16 || !inspect(wire,parsed)) {plain.clear();if(header)*header=Header();return false;}
    const unsigned size=(unsigned)(wire.size()-parsed.header_size-16);
    Bytes result=wire.substr(0,parsed.header_size);result.resize(parsed.header_size+size);
    u8 aad[30],nonce[13],tag[8];
    const unsigned aad_size=authenticated_header(wire,parsed,aad);
    nonce_for(wire,parsed,nonce);const Aes aes(tk);
    if(size)counter_stream(aes,nonce,(const u8 *)wire.data()+parsed.header_size+8,size,(u8 *)&result[parsed.header_size]);
    authenticate(aes,nonce,aad,aad_size,(const u8 *)result.data()+parsed.header_size,size,tag);
    unsigned difference=0;
    for(unsigned i=0;i<8;++i)difference|=tag[i]^u8(wire[wire.size()-8+i]);
    if(difference) {plain.clear();if(header)*header=Header();return false;}
    plain.swap(result);if(header)*header=parsed;return true;
}
}
