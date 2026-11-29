#include "esp8266/esp8266_rom_crypto.h"
#include "esp/esp_machine.h"
#include "crypto_prims.h"
#include <stdio.h>
#include <stdlib.h>
#include <fstream>
#include <iterator>

namespace {
class CryptoMemory:public XtensaBus {
public:
    std::map<u32,u8> bytes;unsigned reads,writes;
    CryptoMemory():reads(0),writes(0) {}
    bool read(u32 a,unsigned n,u32 &v,bool) {
        ++reads;v=0;for(unsigned i=0;i<n;++i)v|=u32(bytes[a+i])<<(8*i);return true;
    }
    bool write(u32 a,unsigned n,u32 v) {
        ++writes;for(unsigned i=0;i<n;++i)bytes[a+i]=u8(v>>(8*i));return true;
    }
    void put(u32 a,const Bytes &v) {for(unsigned i=0;i<v.size();++i)bytes[a+i]=u8(v[i]);}
    Bytes get(u32 a,unsigned n) {Bytes v;for(unsigned i=0;i<n;++i)v+=char(bytes[a+i]);return v;}
};
const u32 CTX=0x3fff8000,DATA=0x3fff8200,OUT=0x3fff9000,KEY=0x3fff9200;
const u32 PTR=0x3fff9400,LEN=0x3fff9500,LABEL=0x3fff9600;
bool invoke(CryptoMemory &m,u32 pc,u32 a=0,u32 b=0,u32 c=0,u32 d=0,u32 e=0,u32 f=0,u32 g=0)
{
    const u32 args[7]={a,b,c,d,e,f,g};u32 result;return esp8266_rom_crypto::call(m,pc,args,result);
}
bool put(EspMachine &m,u32 a,const Bytes &v)
{
    for(unsigned i=0;i<v.size();++i)if(!m.write(a+i,1,u8(v[i])))return false;
    return true;
}
Bytes get(EspMachine &m,u32 a,unsigned n)
{
    Bytes v;for(unsigned i=0;i<n;++i) {u32 b=0;if(!m.read(a+i,1,b,false))return Bytes();v+=char(b);}return v;
}
bool native_call(EspMachine &m,u32 pc,const u32 args[7],u32 &result)
{
    m.cpu().set_reg(0,0x40100000);m.cpu().set_reg(1,0x3fffb000);
    for(unsigned i=0;i<6;++i)m.cpu().set_reg(2+i,args[i]);
    if(!m.write(0x3fffb000,4,args[6]))return false;
    m.cpu().set_pc(pc);
    for(unsigned n=0;n<2000000;++n) {
        if(m.step()!=XTENSA_OK) {printf("ROM crypto native fault: %s\n",m.diagnostic().c_str());return false;}
        if(m.cpu().pc()==0x40100000) {result=m.cpu().reg(2);return true;}
    }
    printf("ROM crypto native timeout at%08x\n",m.cpu().pc());return false;
}
esp::FlashImage image()
{
    esp::FlashImage layout;layout.chip=esp::CHIP_ESP8266;layout.boot_index=layout.app_index=0;
    esp::Image app;app.chip=layout.chip;app.checksum_valid=true;app.entry_point=0x40100000;
    esp::Segment code;code.address=app.entry_point;code.data=Bytes("\xf0\x20\x00",3);
    app.segments.push_back(code);layout.images.push_back(app);return layout;
}
}
int esp8266_rom_crypto_tests()
{
    int checks=0;
#define CHECK(x) do {++checks;if(!(x)){printf("[FAIL] ESP8266 ROM crypto line%d: %s\n",__LINE__,#x);return -1;}} while(0)
    CryptoMemory m;
    const unsigned lengths[]={0,1,55,56,63,64,65,127,128,129,511};
    for(unsigned n=0;n<sizeof(lengths)/sizeof(lengths[0]);++n) {
        Bytes data;for(unsigned i=0;i<lengths[n];++i)data+=char(i*79+3);
        m.put(CTX,Bytes(92,char(0xa5)));m.put(DATA,data);
        CHECK(invoke(m,0x4000b584,CTX));
        CHECK(m.get(CTX+28,64)==Bytes(64,char(0xa5)));
        for(unsigned offset=0;offset<data.size();) {
            const unsigned chunk=std::min<unsigned>((offset%31)+1,data.size()-offset);
            CHECK(invoke(m,0x4000b5a8,CTX,DATA+offset,chunk));offset+=chunk;
        }
        CHECK(g32le(m.get(CTX,92),20)==data.size()*8);
        CHECK(invoke(m,0x4000b648,OUT,CTX));
        CHECK(m.get(OUT,20)==sha1(data));CHECK(m.get(CTX,92)==Bytes(92,0));
    }
    /* Published SHA1 and RFC2202/RFC6070 vectors are independent of the
     * streaming wrapper, including HMAC's key hashing and PBKDF2 block2. */
    m.put(DATA,"abc");m.put(PTR,p32le(DATA));m.put(LEN,p32le(3));
    CHECK(invoke(m,0x4000a2ec,1,PTR,LEN,OUT));
    CHECK(m.get(OUT,20)==Bytes("\xa9\x99\x3e\x36\x47\x06\x81\x6a\xba\x3e\x25\x71\x78\x50\xc2\x6c\x9c\xd0\xd8\x9d",20));
    CHECK(invoke(m,0x4000a2ec,0,~u32(0),~u32(0),OUT));CHECK(m.get(OUT,20)==sha1(""));
    m.put(KEY,Bytes(20,char(0x0b)));m.put(DATA,"Hi There");
    CHECK(invoke(m,0x4000ba28,KEY,20,DATA,8,OUT));
    CHECK(m.get(OUT,20)==Bytes("\xb6\x17\x31\x86\x55\x05\x72\x64\xe2\x8b\xc0\xb6\xfb\x37\x8c\x8e\xf1\x46\xbe\x00",20));
    const Bytes long_text="Test Using Larger Than Block-Size Key - Hash Key First";
    m.put(KEY,Bytes(80,char(0xaa)));m.put(DATA,long_text);
    CHECK(invoke(m,0x4000ba28,KEY,80,DATA,long_text.size(),OUT));
    CHECK(m.get(OUT,20)==Bytes("\xaa\x4a\xe5\xe1\x52\x72\xd0\x0e\x95\x70\x56\x37\xce\x8a\x3b\x55\xed\x40\x21\x12",20));
    m.put(KEY,Bytes("password\0",9));m.put(DATA,"salt");
    CHECK(invoke(m,0x4000b840,KEY,DATA,4,4096,OUT,20));
    CHECK(m.get(OUT,20)==Bytes("\x4b\x00\x79\x01\xb7\x65\x48\x9a\xbe\xad\x49\xd9\x26\xf7\x21\xd0\x65\xa4\x29\xc1",20));
    m.put(KEY,Bytes("passwordPASSWORDpassword\0",25));m.put(DATA,"saltSALTsaltSALTsaltSALTsaltSALTsalt");
    CHECK(invoke(m,0x4000b840,KEY,DATA,36,4096,OUT,25));
    CHECK(m.get(OUT,25)==Bytes("\x3d\x2e\xec\x4f\xe4\x1c\x84\x9b\x80\xc8\xd8\x36\x62\xc0\xe4\x4a\x8b\x29\x1a\x96\x4c\xf2\xf0\x70\x38",25));
    m.put(KEY,Bytes("key\0",4));m.put(DATA,Bytes("a\0b",3));m.put(LABEL,Bytes("label\0",6));
    CHECK(invoke(m,0x4000ba48,KEY,3,LABEL,DATA,3,OUT,45));
    const Bytes prefix=Bytes("label\0a\0b",9);
    CHECK(m.get(OUT,45)==(hmac_sha1("key",prefix+Bytes(1,0))+hmac_sha1("key",prefix+Bytes(1,1))+hmac_sha1("key",prefix+Bytes(1,2))).substr(0,45));
    for(unsigned count=0;count<=5;++count) {
        Bytes pointers,lengths,data;
        for(unsigned i=0;i<count;++i) {pointers+=p32le(DATA+i);lengths+=p32le(1);data+=m.get(DATA+i,1);}
        m.put(PTR,pointers);m.put(LEN,lengths);
        CHECK(invoke(m,0x4000b8b4,KEY,3,count,PTR,LEN,OUT));CHECK(m.get(OUT,20)==hmac_sha1("key",data));
    }
    {u32 args[7]={~u32(0),~u32(0),6,~u32(0),~u32(0),~u32(0),0},result=0;
     unsigned reads=m.reads,writes=m.writes;CHECK(esp8266_rom_crypto::call(m,0x4000b8b4,args,result));
     CHECK(result==~u32(0) && m.reads==reads && m.writes==writes);}
    CHECK(invoke(m,0x4000b840,~u32(0),~u32(0),~u32(0),~u32(0),~u32(0),0));
    CHECK(invoke(m,0x4000ba48,~u32(0),~u32(0),LABEL,~u32(0),~u32(0),~u32(0),0));
    m.put(OUT,Bytes(32,char(0xa5)));unsigned writes=m.writes;
    CHECK(!invoke(m,0x4000ba28,0x60000000,1,DATA,3,OUT));
    CHECK(!invoke(m,0x4000a2ec,0x40000001,PTR,LEN,OUT));
    CHECK(!invoke(m,0x4000b5a8,0x3ffffff0,DATA,3));
    CHECK(!invoke(m,0x4000b648,0x40000000,CTX));
    CHECK(!invoke(m,0x4000b840,KEY,DATA,3,0x7fffffff,OUT,32));
    CHECK(m.writes==writes && m.get(OUT,32)==Bytes(32,char(0xa5)));
    /* Genuine CALL0 dispatch must fetch sha1_prf's seventh argument atSP. */
    EspMachine dispatched(esp::CHIP_ESP8266);CHECK(dispatched.load(Bytes(0x100000,char(0xff)),image(),false));
    CHECK(put(dispatched,KEY,"key") && put(dispatched,DATA,Bytes("a\0b",3)) && put(dispatched,LABEL,Bytes("label\0",6)));
    u32 args[7]={KEY,3,LABEL,DATA,3,OUT,45},returned=0;
    CHECK(native_call(dispatched,0x4000ba48,args,returned));
    CHECK(get(dispatched,OUT,45)==(hmac_sha1("key",prefix+Bytes(1,0))+hmac_sha1("key",prefix+Bytes(1,1))+hmac_sha1("key",prefix+Bytes(1,2))).substr(0,45));
    /* Optional differential checks use a caller-supplied copyrighted ROM;
     * only defined context/output bytes and integer returns are compared. */
    const char *path=getenv("ESP8266_ROM");
    if(path && *path) {
        std::ifstream file(path,std::ios::binary);CHECK(file.good());
        Bytes rom((std::istreambuf_iterator<char>(file)),std::istreambuf_iterator<char>());
        EspMachine native(esp::CHIP_ESP8266);CHECK(native.load(Bytes(0x100000,char(0xff)),image(),false));
        CHECK(native.load_rom(rom));native.set_rom_hle(false);
        /* Standalone compression, full input blocks beyond the first
         * buffered block, and low-word bit-count overflow retain native
         * context bytes exactly, including stale buffer contents. */
        Bytes block;for(unsigned i=0;i<512;++i)block+=char(i*13+7);
        m.put(DATA,block);CHECK(put(native,DATA,block));
        const u32 iv[]={0x67452301,0xefcdab89,0x98badcfe,0x10325476,0xc3d2e1f0};
        Bytes initial;for(unsigned i=0;i<5;++i)initial+=p32le(iv[i]);
        initial+=p32le(0xfffffff8u)+p32le(0x12345678u)+Bytes(64,char(0xa5));
        m.put(CTX,initial);CHECK(put(native,CTX,initial));
        u32 transform[7]={CTX,DATA,0,0,0,0,0};
        CHECK(native_call(native,0x4000a364,transform,returned));
        CHECK(invoke(m,0x4000a364,CTX,DATA) && get(native,CTX,92)==m.get(CTX,92));
        u32 carry[7]={CTX,DATA,512,0,0,0,0};
        CHECK(native_call(native,0x4000b5a8,carry,returned));
        CHECK(invoke(m,0x4000b5a8,CTX,DATA,512) && get(native,CTX,92)==m.get(CTX,92));
        CHECK(g32le(m.get(CTX,92),20)==0xff8 && g32le(m.get(CTX,92),24)==0x12345679);
        for(unsigned n=0;n<sizeof(lengths)/sizeof(lengths[0]);++n) {
            Bytes data;for(unsigned i=0;i<lengths[n];++i)data+=char(i*79+3);
            const Bytes sentinel(92,char(0xa5));m.put(CTX,sentinel);m.put(DATA,data);
            CHECK(put(native,CTX,sentinel) && put(native,DATA,data));
            u32 init[7]={CTX,0,0,0,0,0,0};CHECK(native_call(native,0x4000b584,init,returned));
            CHECK(invoke(m,0x4000b584,CTX) && get(native,CTX,92)==m.get(CTX,92));
            for(unsigned offset=0;offset<data.size();) {
                const unsigned chunk=std::min<unsigned>((offset%73)+1,data.size()-offset);
                u32 up[7]={CTX,DATA+offset,chunk,0,0,0,0};CHECK(native_call(native,0x4000b5a8,up,returned));
                CHECK(invoke(m,0x4000b5a8,CTX,DATA+offset,chunk) && get(native,CTX,92)==m.get(CTX,92));offset+=chunk;
            }
            u32 fin[7]={OUT,CTX,0,0,0,0,0};CHECK(native_call(native,0x4000b648,fin,returned));
            CHECK(invoke(m,0x4000b648,OUT,CTX));CHECK(get(native,OUT,20)==m.get(OUT,20));CHECK(get(native,CTX,92)==m.get(CTX,92));
        }
        const Bytes secret(80,char(0x8a)),binary("a\0b\xff",4),label("test label\0",11);
        m.put(KEY,secret+Bytes(1,0));m.put(DATA,binary);m.put(LABEL,label);
        CHECK(put(native,KEY,secret+Bytes(1,0)) && put(native,DATA,binary) && put(native,LABEL,label));
        const u32 entries[]={0x4000ba28,0x4000ba48,0x4000b840,0x4000b840,0x4000b840,0x4000b840};
        u32 calls[][7]={{KEY,80,DATA,4,OUT,0,0},{KEY,80,LABEL,DATA,4,OUT,45},
            {KEY,DATA,4,0,OUT,32,0},{KEY,DATA,4,~u32(0),OUT,32,0},
            {KEY,DATA,4,1,OUT,32,0},{KEY,DATA,4,17,OUT,32,0}};
        for(unsigned i=0;i<6;++i) {
            m.put(OUT,Bytes(64,char(0xa5)));CHECK(put(native,OUT,Bytes(64,char(0xa5))));
            u32 result=0;CHECK(esp8266_rom_crypto::call(m,entries[i],calls[i],result));
            CHECK(native_call(native,entries[i],calls[i],returned));CHECK(get(native,OUT,64)==m.get(OUT,64));
        }
        for(unsigned count=0;count<=6;++count) {
            Bytes pointers,lengths;
            for(unsigned j=0;j<count;++j) {pointers+=p32le(DATA+j%4);lengths+=p32le(j%3);}
            m.put(PTR,pointers);m.put(LEN,lengths);m.put(OUT,Bytes(64,char(0xa5)));
            CHECK(put(native,PTR,pointers) && put(native,LEN,lengths) && put(native,OUT,Bytes(64,char(0xa5))));
            u32 vect[7]={KEY,80,count,PTR,LEN,OUT,0},result=0;
            CHECK(esp8266_rom_crypto::call(m,0x4000b8b4,vect,result));
            CHECK(native_call(native,0x4000b8b4,vect,returned));
            CHECK(returned==result && get(native,OUT,64)==m.get(OUT,64));
            u32 sha[7]={count,PTR,LEN,OUT,0,0,0};
            CHECK(esp8266_rom_crypto::call(m,0x4000a2ec,sha,result));
            CHECK(native_call(native,0x4000a2ec,sha,returned));
            CHECK(returned==result && get(native,OUT,64)==m.get(OUT,64));
        }
        printf("[PASS] ESP8266 ROM crypto native differential checks\n");
    }
#undef CHECK
    printf("[PASS] ESP8266 ROM crypto %d checks\n",checks);return checks;
}
