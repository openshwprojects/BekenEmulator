#include "esp8266/esp8266_rom_crypto.h"
#include "crypto_prims.h"

namespace esp8266_rom_crypto {
namespace {
const u32 MAX_BYTES=0x1000000u;
bool fail(std::string *error,const char *reason) {if(error)*error=reason;return false;}
bool inside(u32 address,u32 count,u32 first,u32 last)
{
    return address>=first && u64(address)+count<=last;
}
bool memory(u32 address,u32 count,bool writable)
{
    if(!count)return true;
    if(count>MAX_BYTES)return false;
    if(inside(address,count,0x3ffe8000u,0x40000000u) ||
       inside(address,count,0x40100000u,0x40110000u) ||
       inside(address,count,0x60001000u,0x60001400u))return true;
    return !writable && (inside(address,count,0x40000000u,0x40010000u) ||
                         inside(address,count,0x40200000u,0x40300000u));
}
bool read(XtensaBus &bus,u32 address,u32 count,Bytes &out)
{
    out.clear();if(!memory(address,count,false))return false;
    out.reserve(count);
    for(u32 i=0;i<count;) {
        const unsigned size=((address+i)&3) || count-i<4?1:4;u32 value=0;
        if(!bus.read(address+i,size,value,false))return false;
        for(unsigned j=0;j<size;++j)out+=char(value>>(8*j));
        i+=size;
    }
    return true;
}
bool write(XtensaBus &bus,u32 address,const Bytes &bytes)
{
    if(!memory(address,(u32)bytes.size(),true))return false;
    for(unsigned i=0;i<bytes.size();) {
        const unsigned size=((address+i)&3) || bytes.size()-i<4?1:4;u32 value=0;
        for(unsigned j=0;j<size;++j)value|=u32(u8(bytes[i+j]))<<(8*j);
        if(!bus.write(address+i,size,value))return false;
        i+=size;
    }
    return true;
}
bool string(XtensaBus &bus,u32 address,Bytes &out)
{
    out.clear();
    for(unsigned i=0;i<65536;++i) {
        u32 value=0;if(!memory(address+i,1,false) || !bus.read(address+i,1,value,false))return false;
        if(!value)return true;
        out+=char(value);
    }
    return false;
}
bool vector(XtensaBus &bus,u32 count,u32 pointers,u32 lengths,Bytes &data)
{
    data.clear();if(count>MAX_BYTES/4)return false;
    Bytes addresses,sizes;
    if(!read(bus,pointers,count*4,addresses) || !read(bus,lengths,count*4,sizes))return false;
    for(unsigned i=0;i<count;++i) {
        const u32 size=g32le(sizes,4*i);Bytes part;
        if(size>MAX_BYTES-data.size() || !read(bus,g32le(addresses,4*i),size,part))return false;
        data+=part;
    }
    return true;
}
void compress(Bytes &context,const u8 *block)
{
    u32 state[5];for(unsigned i=0;i<5;++i)state[i]=g32le(context,4*i);
    sha1_compress(state,block);
    for(unsigned i=0;i<5;++i)wr32le(&context[4*i],state[i]);
}
void update(Bytes &context,const Bytes &data)
{
    const u64 bits=u64(g32le(context,20))|(u64(g32le(context,24))<<32);
    const u64 next=bits+u64(data.size())*8;
    wr32le(&context[20],u32(next));wr32le(&context[24],u32(next>>32));
    unsigned buffered=unsigned(bits>>3)&63,offset=0;
    if(data.size()+buffered>=64) {
        const unsigned first=64-buffered;
        context.replace(28+buffered,first,data,0,first);
        compress(context,(const u8 *)context.data()+28);offset=first;
        while(data.size()-offset>=64) {compress(context,(const u8 *)data.data()+offset);offset+=64;}
        buffered=0;
    }
    context.replace(28+buffered,data.size()-offset,data,offset,data.size()-offset);
}
Bytes finalize(Bytes &context)
{
    const Bytes length=p32be(g32le(context,24))+p32be(g32le(context,20));
    const unsigned buffered=(g32le(context,20)>>3)&63;
    Bytes padding(1,char(0x80));padding.append((119-buffered)%64,0);padding+=length;
    update(context,padding);
    Bytes digest;for(unsigned i=0;i<5;++i)digest+=p32be(g32le(context,4*i));
    context.assign(92,0);return digest;
}
}
bool call(XtensaBus &bus,u32 entry,const u32 a[7],u32 &result,std::string *error)
{
    if(error)error->clear();
    result=0;Bytes context,data,key,output;
    switch(entry) {
    case 0x4000b584: // SHA1Init: buffer is deliberately untouched.
        if(!memory(a[0],28,true))break;
        output=p32le(0x67452301)+p32le(0xefcdab89)+p32le(0x98badcfe)+
            p32le(0x10325476)+p32le(0xc3d2e1f0)+Bytes(8,0);
        if(write(bus,a[0],output))return true;
        break;
    case 0x4000a364: // SHA1Transform(state[5],block[64])
        if(!memory(a[0],20,true) || !read(bus,a[0],20,context) || !read(bus,a[1],64,data))break;
        compress(context,(const u8 *)data.data());
        if(write(bus,a[0],context))return true;
        break;
    case 0x4000b5a8: // SHA1Update(context,data,length)
        if(!memory(a[0],92,true) || !read(bus,a[0],92,context) || !read(bus,a[1],a[2],data))break;
        update(context,data);if(write(bus,a[0],context))return true;
        break;
    case 0x4000b648: // SHA1Final(digest,context), including the ROM's wipe order.
        if(!memory(a[0],20,true) || !memory(a[1],92,true) || !read(bus,a[1],92,context))break;
        output=finalize(context);
        if(write(bus,a[0],output) && write(bus,a[1],context))return true;
        break;
    case 0x4000a2ec: // sha1_vector(count,pointers,lengths,digest)
        if(!memory(a[3],20,true) || !vector(bus,a[0],a[1],a[2],data))break;
        if(write(bus,a[3],sha1(data)))return true;
        break;
    case 0x4000b8b4: // hmac_sha1_vector(key,keylen,count,pointers,lengths,digest)
        if(a[2]>5) {result=~u32(0);return true;}
        if(!memory(a[5],20,true) || !read(bus,a[0],a[1],key) || !vector(bus,a[2],a[3],a[4],data))break;
        if(write(bus,a[5],hmac_sha1(key,data)))return true;
        break;
    case 0x4000ba28: // hmac_sha1(key,keylen,data,length,digest)
        if(!memory(a[4],20,true) || !read(bus,a[0],a[1],key) || !read(bus,a[2],a[3],data))break;
        if(write(bus,a[4],hmac_sha1(key,data)))return true;
        break;
    case 0x4000ba48: { // sha1_prf(key,keylen,label,data,length,out,outlen)
        Bytes label;
        if(!string(bus,a[2],label))break;
        if(!a[6])return true;
        if(!memory(a[5],a[6],true) || !read(bus,a[0],a[1],key) || !read(bus,a[3],a[4],data))break;
        const Bytes prefix=label+Bytes(1,0)+data;
        for(unsigned block=0;output.size()<a[6];++block)
            output+=hmac_sha1(key,prefix+Bytes(1,char(block)));
        output.resize(a[6]);if(write(bus,a[5],output))return true;
        break;
    }
    case 0x4000b840: { // pbkdf2_sha1(passphrase,ssid,ssidlen,iterations,out,outlen)
        if(!a[5])return true; // ROM does not dereference inputs for zero output.
        const unsigned iterations=s32(a[3])<2?1:a[3];
        if(!memory(a[4],a[5],true) || u64((a[5]+19)/20)*iterations>0x1000000u)
            return fail(error,"ESP8266 ROM PBKDF2 output or work limit exceeded");
        if(!string(bus,a[0],key) || !read(bus,a[1],a[2],data))break;
        if(write(bus,a[4],pbkdf2_hmac_sha1(key,data,(int)iterations,(int)a[5])))return true;
        break;
    }
    default:return fail(error,"unknown ESP8266 ROM crypto entry");
    }
    return fail(error,"ESP8266 ROM crypto memory range or bus access invalid");
}
}
