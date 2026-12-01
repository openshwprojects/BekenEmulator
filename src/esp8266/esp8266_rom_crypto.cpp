#include "esp8266/esp8266_rom_crypto.h"
#include "crypto_prims.h"
#include "wpa2.h"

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
Bytes hmac_md5(const Bytes &secret,const Bytes &data)
{
    Bytes key=secret.size()>64?md5(secret):secret;key.resize(64,0);
    Bytes inner,outer;
    for(unsigned i=0;i<64;++i){inner+=char(key[i]^0x36);outer+=char(key[i]^0x5c);}
    return md5(outer+md5(inner+data));
}
/* AES-128 as wpa_supplicant's rijndael-alg-fst.c keeps it, which the ROM's
 * functions share: 44 round keys, each a native u32 of four key bytes taken
 * big-endian, ten rounds. Te0/Td0 are the reference's first tables. */
const unsigned ROUNDS=10,WORDS=4*(ROUNDS+1);
u8 times(u8 a,u8 b)
{
    u8 p=0;
    for(unsigned i=0;i<8;++i){if(b&1)p^=a;a=u8((a<<1)^((a&0x80)?0x1b:0));b>>=1;}
    return p;
}
u8 inverse(u8 x)
{
    static u8 table[256];static bool ready=false;
    if(!ready){for(unsigned i=0;i<256;++i)table[aes_substitute(u8(i))]=u8(i);ready=true;}
    return table[x];
}
u32 te0(u8 x){const u8 s=aes_substitute(x);return u32(times(s,2))<<24|u32(s)<<16|u32(s)<<8|times(s,3);}
u32 td0(u8 x){const u8 i=inverse(x);return u32(times(i,14))<<24|u32(times(i,9))<<16|u32(times(i,13))<<8|times(i,11);}
u32 ror(u32 v,unsigned n){return n?(v>>n)|(v<<(32-n)):v;}
/* Td0..Td3 of the reference: Td0 turned right by 0, 8, 16 and 24 bits. */
u32 td(unsigned n,u32 word){return ror(td0(u8(word>>(24-n*8))),n*8);}
u32 sub_word(u32 w)
{
    return u32(aes_substitute(u8(w>>24)))<<24|u32(aes_substitute(u8(w>>16)))<<16|
        u32(aes_substitute(u8(w>>8)))<<8|aes_substitute(u8(w));
}
void setup_enc(u32 rk[WORDS],const Bytes &key)
{
    static const u8 rcon[ROUNDS]={1,2,4,8,0x10,0x20,0x40,0x80,0x1b,0x36};
    for(unsigned i=0;i<4;++i)rk[i]=g32be(key,4*i);
    for(unsigned i=0;i<ROUNDS;++i) {
        u32 *k=rk+4*i;
        k[4]=k[0]^sub_word(ror(k[3],24))^(u32(rcon[i])<<24);
        k[5]=k[1]^k[4];k[6]=k[2]^k[5];k[7]=k[3]^k[6];
    }
}
/* The encryption schedule in reverse round order, InvMixColumns applied
 * to all but the first and last round keys. */
void setup_dec(u32 rk[WORDS],const Bytes &key)
{
    setup_enc(rk,key);
    for(unsigned i=0,j=4*ROUNDS;i<j;i+=4,j-=4)
        for(unsigned n=0;n<4;++n){const u32 t=rk[i+n];rk[i+n]=rk[j+n];rk[j+n]=t;}
    for(unsigned i=4;i<4*ROUNDS;++i) {
        const u32 w=sub_word(rk[i]);rk[i]=td(0,w)^td(1,w)^td(2,w)^td(3,w);
    }
}
Bytes decrypt_block(const u32 rk[WORDS],const Bytes &in)
{
    u32 s[4],t[4];
    for(unsigned i=0;i<4;++i)s[i]=g32be(in,4*i)^rk[i];
    for(unsigned r=1;r<ROUNDS;++r) {
        for(unsigned i=0;i<4;++i)
            t[i]=td(0,s[i])^td(1,s[(i+3)&3])^td(2,s[(i+2)&3])^td(3,s[(i+1)&3])^rk[4*r+i];
        for(unsigned i=0;i<4;++i)s[i]=t[i];
    }
    Bytes out;
    for(unsigned i=0;i<4;++i)
        out+=p32be((u32(inverse(u8(s[i]>>24)))<<24|u32(inverse(u8(s[(i+3)&3]>>16)))<<16|
            u32(inverse(u8(s[(i+2)&3]>>8)))<<8|inverse(u8(s[(i+1)&3])))^rk[4*ROUNDS+i]);
    return out;
}
bool load_keys(XtensaBus &bus,u32 address,u32 rk[WORDS])
{
    Bytes raw;if(!read(bus,address,4*WORDS,raw))return false;
    for(unsigned i=0;i<WORDS;++i)rk[i]=g32le(raw,4*i);
    return true;
}
bool store_keys(XtensaBus &bus,u32 address,const u32 rk[WORDS])
{
    Bytes raw;for(unsigned i=0;i<WORDS;++i)raw+=p32le(rk[i]);
    return write(bus,address,raw);
}
/* RC4's key stream with its first `skip` bytes dropped, XORed into data. */
void rc4_skip(const Bytes &key,u32 skip,Bytes &data)
{
    u8 S[256];for(unsigned i=0;i<256;++i)S[i]=u8(i);
    for(unsigned i=0,j=0;i<256 && !key.empty();++i) {
        j=(j+S[i]+u8(key[i%key.size()]))&255;const u8 t=S[i];S[i]=S[j];S[j]=t;
    }
    unsigned i=0,j=0;
    for(u32 n=0;n<skip+data.size();++n) {
        i=(i+1)&255;j=(j+S[i])&255;const u8 t=S[i];S[i]=S[j];S[j]=t;
        if(n>=skip)data[n-skip]=char(data[n-skip]^S[(S[i]+S[j])&255]);
    }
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
    case 0x400097ac: // md5_vector(count,pointers,lengths,digest)
        if(!memory(a[3],16,true) || !vector(bus,a[0],a[1],a[2],data))break;
        if(write(bus,a[3],md5(data)))return true;
        break;
    case 0x4000a160: // hmac_md5_vector(key,keylen,count,pointers,lengths,digest)
        if(a[2]>5) {result=~u32(0);return true;}
        if(!memory(a[5],16,true) || !read(bus,a[0],a[1],key) || !vector(bus,a[2],a[3],a[4],data))break;
        if(write(bus,a[5],hmac_md5(key,data)))return true;
        break;
    case 0x4000a2cc: // hmac_md5(key,keylen,data,length,digest)
        if(!memory(a[4],16,true) || !read(bus,a[0],a[1],key) || !read(bus,a[2],a[3],data))break;
        if(write(bus,a[4],hmac_md5(key,data)))return true;
        break;
    case 0x40009410: { // aes_unwrap(kek,n,cipher,plain): 0, or -1 when the check fails
        if(!a[1] || a[1]>MAX_BYTES/8-1 || !read(bus,a[0],16,key) || !read(bus,a[2],(a[1]+1)*8,data))break;
        bool unwrapped=false;output=wpa2::aes_key_unwrap(key,data,unwrapped);
        if(!unwrapped){result=~u32(0);return true;}
        if(write(bus,a[3],output))return true;
        break;
    }
    case 0x40009300: case 0x40008dd0: { // rijndaelKeySetupEnc/Dec(rk,key), AES-128
        u32 rk[WORDS];
        if(!memory(a[0],4*WORDS,true) || !read(bus,a[1],16,key))break;
        if(entry==0x40009300)setup_enc(rk,key);else setup_dec(rk,key);
        if(store_keys(bus,a[0],rk))return true;
        break;
    }
    case 0x40008ea4: { // aes_decrypt_init(key,len): the ROM's own buffer, NULL unless 16 bytes
        if(a[1]!=16)return true;
        u32 rk[WORDS];if(!read(bus,a[0],16,key))break;
        setup_dec(rk,key);
        if(store_keys(bus,AES_DECRYPT_BUFFER,rk)){result=AES_DECRYPT_BUFFER;return true;}
        break;
    }
    case 0x400092d4: { // aes_decrypt(ctx,crypt,plain): one block
        u32 rk[WORDS];
        if(!memory(a[2],16,true) || !load_keys(bus,a[0],rk) || !read(bus,a[1],16,data))break;
        if(write(bus,a[2],decrypt_block(rk,data)))return true;
        break;
    }
    case 0x400092e4: // aes_decrypt_deinit(ctx): its round keys cleared
        if(write(bus,a[0],Bytes(4*WORDS,0)))return true;
        break;
    case 0x4000dd68: // rc4_skip(key,keylen,skip,data,length)
        if(!memory(a[3],a[4],true) || !read(bus,a[0],a[1],key) || !read(bus,a[3],a[4],data))break;
        rc4_skip(key,a[2],data);
        if(write(bus,a[3],data))return true;
        break;
    default:return fail(error,"unknown ESP8266 ROM crypto entry");
    }
    return fail(error,"ESP8266 ROM crypto memory range or bus access invalid");
}
void initialize(Bytes &dram)
{
    const u32 base=0x3ffe8000u;
    for(unsigned x=0;x<256;++x) {
        const u32 e=te0(u8(x)),d=td0(u8(x));
        for(unsigned byte=0;byte<4;++byte) {
            dram[TE0-base+4*x+byte]=char(e>>(8*byte));
            dram[TD0-base+4*x+byte]=char(d>>(8*byte));
        }
        dram[TD4S-base+x]=char(inverse(u8(x)));
    }
    static const u8 rcons[ROUNDS]={1,2,4,8,0x10,0x20,0x40,0x80,0x1b,0x36};
    for(unsigned n=0;n<ROUNDS;++n)dram[RCONS-base+n]=char(rcons[n]);
}
}
