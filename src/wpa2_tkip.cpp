#include "wpa2_tkip.h"
#include "crypto_prims.h"
#include "wifi_frame.h"
#include <algorithm>

namespace wpa2_tkip {
namespace {
struct Substitution {
    u16 words[256];
    Substitution() {
        for(unsigned i=0;i<256;++i) {
            const unsigned s=aes_substitute(u8(i));
            const unsigned twice=((s<<1)^((s&128)?0x11b:0))&255;
            words[i]=u16((twice<<8)|(twice^s));
        }
    }
    u16 operator()(u16 value) const {
        const u16 high=words[value>>8];
        return words[value&255]^u16((high<<8)|(high>>8));
    }
};
const Substitution substitute;
u16 rotate16(u16 value) {return u16((value>>1)|(value<<15));}
u32 rotate32(u32 value,unsigned count) {return (value<<count)|(value>>(32-count));}
void michael_block(u32 &left,u32 &right,u32 word)
{
    left^=word;
    right^=rotate32(left,17);left+=right;
    right^=((left&0xff00ff00u)>>8)|((left&0x00ff00ffu)<<8);left+=right;
    right^=rotate32(left,3);left+=right;
    right^=rotate32(left,30);left+=right;
}
Bytes crypt(const Bytes &key,const Bytes &input)
{
    u8 permutation[256];for(unsigned i=0;i<256;++i)permutation[i]=u8(i);
    unsigned j=0;
    for(unsigned i=0;i<256;++i) {
        j=(j+permutation[i]+u8(key[i%key.size()]))&255;
        std::swap(permutation[i],permutation[j]);
    }
    Bytes result=input;unsigned i=0;j=0;
    for(size_t offset=0;offset<result.size();++offset) {
        i=(i+1)&255;j=(j+permutation[i])&255;std::swap(permutation[i],permutation[j]);
        result[offset]^=permutation[(permutation[i]+permutation[j])&255];
    }
    return result;
}
bool layout(const Bytes &frame,Header &out)
{
    bool management=false;out=Header();
    if(!wifi_frame::layout(frame,out.header_size,out.priority,management) || management)return false;
    // TKIP has no protected-management or HT/aggregate data mode.
    const unsigned fc=g16le(frame,0);
    if((fc&0x80) && ((fc&0x8000) || (u8(frame[(fc&0x300)==0x300?30:24])&0x80)))return false;
    return true;
}
bool unfragmented(const Bytes &frame)
{
    return !(g16le(frame,0)&0x0400) && !(u8(frame[22])&15);
}
Bytes mic_input(const Bytes &frame,const Header &header)
{
    const unsigned ds=(u8(frame[1])&3);
    const unsigned da=(ds&1)?16:4,sa=ds==3?24:(ds==2?16:10);
    return frame.substr(da,6)+frame.substr(sa,6)+Bytes(1,char(header.priority))+
        Bytes(3,char(0))+frame.substr(header.header_size);
}
bool reject(Bytes &plain,Header *header,Failure *failure,Failure reason)
{
    plain.clear();if(header)*header=Header();if(failure)*failure=reason;return false;
}
}
Bytes key_mix(const Bytes &tk,const Bytes &transmitter,u64 tsc)
{
    if(tk.size()!=16 || transmitter.size()!=6 || tsc>0xffffffffffffull)return Bytes();
    u16 key[8];for(unsigned i=0;i<8;++i)key[i]=g16le(tk,i*2);
    u16 mixed[6]={u16(tsc>>16),u16(tsc>>32),u16(g16le(transmitter,0)),u16(g16le(transmitter,2)),u16(g16le(transmitter,4)),0};
    for(unsigned round=0;round<8;++round) {
        for(unsigned word=0;word<5;++word)
            mixed[word]=u16(mixed[word]+substitute(u16(mixed[(word+4)%5]^key[(word%4)*2+(round&1)])));
        mixed[4]=u16(mixed[4]+round);
    }
    mixed[5]=u16(mixed[4]+u16(tsc));
    for(unsigned word=0;word<6;++word)
        mixed[word]=u16(mixed[word]+substitute(u16(mixed[(word+5)%6]^key[word])));
    for(unsigned word=0;word<6;++word)
        mixed[word]=u16(mixed[word]+rotate16(u16(mixed[(word+5)%6]^(word<2?key[word+6]:0))));
    Bytes result;
    result+=char(tsc>>8);result+=char(((tsc>>8)|0x20)&0x7f);result+=char(tsc);
    result+=char((mixed[5]^key[0])>>1);
    for(unsigned word=0;word<6;++word)result+=p16le(mixed[word]);
    return result;
}
Bytes michael(const Bytes &key,const Bytes &message)
{
    if(key.size()!=8)return Bytes();
    u32 left=g32le(key,0),right=g32le(key,4);
    size_t offset=0;
    while(message.size()-offset>=4) {michael_block(left,right,g32le(message,offset));offset+=4;}
    u32 last=0x5au<<(8*(message.size()-offset));
    for(unsigned i=0;offset+i<message.size();++i)last|=u32(u8(message[offset+i]))<<(8*i);
    michael_block(left,right,last);michael_block(left,right,0);
    return p32le(left)+p32le(right);
}
bool inspect(const Bytes &wire,Header &header)
{
    Header parsed;
    if(!layout(wire,parsed) || !(u8(wire[1])&0x40) || wire.size()<parsed.header_size+12 ||
        wire.size()-parsed.header_size-12>65535) {header=Header();return false;}
    const unsigned offset=parsed.header_size;
    if(u8(wire[offset+1])!=((u8(wire[offset])|0x20)&0x7f) ||
       (u8(wire[offset+3])&0x3f)!=0x20) {header=Header();return false;}
    parsed.key_id=u8(wire[offset+3])>>6;
    parsed.packet_number=u8(wire[offset+2])|(u64(u8(wire[offset]))<<8);
    for(unsigned i=2;i<6;++i)parsed.packet_number|=u64(u8(wire[offset+i+2]))<<(8*i);
    header=parsed;return true;
}
bool encrypt_mpdu(const Bytes &tk,const Bytes &plain,u64 tsc,unsigned key_id,Bytes &wire)
{
    Header parsed;
    if(!layout(plain,parsed) || plain.size()-parsed.header_size>65535 || key_id>3) {wire.clear();return false;}
    const Bytes seed=key_mix(tk,plain.substr(10,6),tsc);
    if(seed.empty()) {wire.clear();return false;}
    const Bytes body=plain.substr(parsed.header_size);
    Bytes result=plain.substr(0,parsed.header_size);result[1]=char(u8(result[1])|0x40);
    result+=seed.substr(0,3)+Bytes(1,char(0x20|(key_id<<6)));
    for(unsigned i=2;i<6;++i)result+=char(tsc>>(8*i));
    result+=crypt(seed,body+p32le(wifi_frame::crc32(body)));
    wire.swap(result);return true;
}
static bool decrypt_body(const Bytes &tk,const Bytes &wire,Bytes &plain,Header *header,Bytes *icv,Failure *failure)
{
    if(failure)*failure=NO_FAILURE;
    Header parsed;
    if(!inspect(wire,parsed))return reject(plain,header,failure,INVALID_FRAME);
    const Bytes seed=key_mix(tk,wire.substr(10,6),parsed.packet_number);
    if(seed.empty())return reject(plain,header,failure,INVALID_KEY);
    Bytes body=crypt(seed,wire.substr(parsed.header_size+8));
    const Bytes received_icv=body.substr(body.size()-4);
    const u32 expected=g32le(received_icv,0);body.resize(body.size()-4);
    if(wifi_frame::crc32(body)!=expected)return reject(plain,header,failure,BAD_ICV);
    Bytes result=wire.substr(0,parsed.header_size)+body;
    plain.swap(result);if(header)*header=parsed;if(icv)*icv=received_icv;return true;
}
bool decrypt_mpdu(const Bytes &tk,const Bytes &wire,Bytes &plain,Header *header,Failure *failure)
{
    return decrypt_body(tk,wire,plain,header,0,failure);
}
bool encrypt(const Bytes &tk,const Bytes &mic_key,const Bytes &plain,u64 tsc,unsigned key_id,Bytes &wire)
{
    Header parsed;
    if(mic_key.size()!=8 || !layout(plain,parsed) || !unfragmented(plain)) {wire.clear();return false;}
    const Bytes complete=plain+michael(mic_key,mic_input(plain,parsed));
    return encrypt_mpdu(tk,complete,tsc,key_id,wire);
}
bool decrypt(const Bytes &tk,const Bytes &mic_key,const Bytes &wire,Bytes &plain,Header *header,bool keep_trailers,Failure *failure)
{
    if(failure)*failure=NO_FAILURE;
    Header parsed;Bytes complete,icv;
    if(mic_key.size()!=8)return reject(plain,header,failure,INVALID_KEY);
    if(!decrypt_body(tk,wire,complete,&parsed,&icv,failure)) {plain.clear();if(header)*header=Header();return false;}
    if(!unfragmented(complete))return reject(plain,header,failure,FRAGMENTED_FRAME);
    if(complete.size()<parsed.header_size+8)return reject(plain,header,failure,INVALID_FRAME);
    const Bytes received=complete.substr(complete.size()-8);complete.resize(complete.size()-8);
    if(!ct_equal(received,michael(mic_key,mic_input(complete,parsed)))) {
        return reject(plain,header,failure,BAD_MIC);
    }
    if(keep_trailers)complete+=received+icv;
    plain.swap(complete);if(header)*header=parsed;return true;
}
}
