#include "wpa2_ccmp.h"
#include "wpa2_ccmp_vectors.h"
#include <stdio.h>
#include <string.h>

namespace {
unsigned digit(char c) {return c>='0' && c<='9'?unsigned(c-'0'):unsigned(c-'a'+10);}
Bytes hex(const char *text)
{
    Bytes value;
    for(unsigned i=0;text[i];i+=2)value+=char((digit(text[i])<<4)|digit(text[i+1]));
    return value;
}
Bytes protected_header(Bytes frame) {frame[1]=char(u8(frame[1])|0x40);return frame;}
}
int wpa2_ccmp_tests()
{
    int checks=0;
#define CHECK(x) do {++checks;if(!(x)){printf("[FAIL] CCMP line%d: %s\n",__LINE__,#x);return -1;}} while(0)
    static const u64 numbers[]={199027030681356ull,54923164817386ull,52624639632814ull,
        270963670912995ull,184717420531255ull,118205765159305ull,104368786630435ull,227588596223197ull};
    static const unsigned key_ids[]={0,2,2,0,2,1,3,2};
    for(unsigned n=0;n<8;++n) {
        const Bytes key=hex(ccmp_vectors[n].key);
        Bytes original=hex(ccmp_vectors[n].plain),expected=hex(ccmp_vectors[n].wire),wire,plain;
        /* Four2003 vectors use the superseded QoS Order/AAD interpretation.
         * Modern QoS Order announces HT Control and is masked from AAD.
         * Accept the four vectors with unchanged modern semantics byte for
         * byte, and reject an obsolete layout rather than guessing its age. */
        if((u8(original[0])&0x80) && (u8(original[1])&0x80)) {
            CHECK(!wpa2_ccmp::decrypt(key,expected,plain));continue;
        }
        const bool encrypted=wpa2_ccmp::encrypt(key,original,numbers[n],key_ids[n],wire);
        if(!encrypted || wire!=expected) {
            printf("CCMP IEEE vector%u mismatch: got%u expected%u bytes\n",n+1,(unsigned)wire.size(),(unsigned)expected.size());
            for(unsigned i=0;i<wire.size() && i<expected.size();++i)if(wire[i]!=expected[i]) {
                printf("first differing byte%u: %02x expected%02x\n",i,u8(wire[i]),u8(expected[i]));break;
            }
        }
        CHECK(encrypted && wire==expected);
        wpa2_ccmp::Header header;
        CHECK(wpa2_ccmp::inspect(expected,header));
        CHECK(header.packet_number==numbers[n] && header.key_id==key_ids[n] && !header.management);
        CHECK(wpa2_ccmp::decrypt(key,expected,plain,&header) && plain==original);
        // Both public operations support an in-place buffer.
        plain=original;CHECK(wpa2_ccmp::encrypt(key,plain,numbers[n],key_ids[n],plain) && plain==expected);
        CHECK(wpa2_ccmp::decrypt(key,plain,plain) && plain==original);
        for(unsigned i=header.header_size+4;i<expected.size();++i) {
            Bytes bad=expected;bad[i]^=1;plain="previous sensitive value";
            CHECK(!wpa2_ccmp::decrypt(key,bad,plain) && plain.empty());
        }
        Bytes bad=expected;bad[10]^=1;
        CHECK(!wpa2_ccmp::decrypt(key,bad,plain) && plain.empty()); // TA nonce/AAD
        bad=expected;bad[4]^=1;CHECK(!wpa2_ccmp::decrypt(key,bad,plain)); // destination AAD
        bad=expected;bad[22]^=1;CHECK(!wpa2_ccmp::decrypt(key,bad,plain)); // fragment AAD
        bad=expected;bad[2]^=127;bad[3]^=99;bad[22]^=char(0xf0);bad[23]^=127;bad[1]^=0x38;
        CHECK(wpa2_ccmp::decrypt(key,bad,plain)); // duration, sequence, retry/power/more-data mutable
        bad=expected;bad[header.header_size+2]=1;CHECK(!wpa2_ccmp::inspect(bad,header));
        CHECK(!wpa2_ccmp::decrypt(key,bad,plain) && plain.empty());
        CHECK(!wpa2_ccmp::decrypt(Bytes(16,'!'),expected,plain) && plain.empty());
    }
    const Bytes key=hex(ccmp_vectors[0].key);
    const Bytes base=hex(ccmp_vectors[0].plain).substr(0,24);
    static const unsigned lengths[]={0,1,15,16,17,31,32,255,256,1500,65535};
    // Non-QoS, QoS,4-address QoS and robust management, with and without HT Control.
    for(unsigned mode=0;mode<6;++mode)for(unsigned length=0;length<sizeof(lengths)/sizeof(lengths[0]);++length) {
        Bytes frame=base;
        if(mode==1 || mode==2 || mode==4) {
            frame[0]=char(0x88);
            if(mode==2) {frame[1]=char(0x43);frame+=hex("010203040506");}
            frame+=hex("0300");
        }
        if(mode==3 || mode==5)frame[0]=char(0xd0); // Protected action management.
        if(mode==4 || mode==5) {frame[1]=char(u8(frame[1])|0x80);frame+=hex("12345678");}
        const unsigned header_size=(unsigned)frame.size();
        for(unsigned i=0;i<lengths[length];++i)frame+=char((i*43+17)&255);
        Bytes wire,plain;wpa2_ccmp::Header header;
        CHECK(wpa2_ccmp::encrypt(key,frame,0xffffffffffffull,3,wire));
        CHECK(wire.size()==frame.size()+16 && wpa2_ccmp::inspect(wire,header));
        CHECK(header.header_size==header_size && header.packet_number==0xffffffffffffull && header.key_id==3);
        CHECK(header.management==(mode==3 || mode==5));
        CHECK(wpa2_ccmp::decrypt(key,wire,plain) && plain==protected_header(frame));
        if(mode==1 || mode==2 || mode==4) {
            const unsigned qoffset=mode==2?30:24;
            CHECK(header.priority==3);
            Bytes bad=wire;bad[qoffset]^=1;CHECK(!wpa2_ccmp::decrypt(key,bad,plain));
            bad=wire;bad[qoffset]^=char(0xf0);bad[qoffset+1]^=char(0xff);
            CHECK(wpa2_ccmp::decrypt(key,bad,plain));
        }
        if(mode==2) {Bytes bad=wire;bad[25]^=1;CHECK(!wpa2_ccmp::decrypt(key,bad,plain));}
        if(mode==4 || mode==5) {Bytes changed=wire;changed[header_size-1]^=1;CHECK(wpa2_ccmp::decrypt(key,changed,plain));}
    }
    Bytes output="old",wire;wpa2_ccmp::Header header;
    CHECK(!wpa2_ccmp::encrypt(key,base,0x1000000000000ull,0,output) && output.empty());
    CHECK(!wpa2_ccmp::encrypt(key,base,1,4,output));
    CHECK(!wpa2_ccmp::encrypt(Bytes(15,'x'),base,1,0,output));
    CHECK(!wpa2_ccmp::encrypt(Bytes(32,'x'),base,1,0,output));
    CHECK(!wpa2_ccmp::encrypt(key,base+Bytes(65536,'x'),1,0,output));
    CHECK(wpa2_ccmp::encrypt(key,base,0,0,wire) && wpa2_ccmp::inspect(wire,header) && !header.packet_number);
    for(unsigned length=0;length<wire.size();++length) {
        output="old";CHECK(!wpa2_ccmp::decrypt(key,wire.substr(0,length),output) && output.empty());
    }
    for(unsigned type=0;type<4;++type) {
        Bytes malformed=base;malformed[0]=char((type<<2)|1);
        CHECK(!wpa2_ccmp::encrypt(key,malformed,1,0,output)); // unsupported protocol version
    }
    Bytes malformed=base;malformed[0]=4;CHECK(!wpa2_ccmp::encrypt(key,malformed,1,0,output));
    malformed=base;malformed[0]=12;CHECK(!wpa2_ccmp::encrypt(key,malformed,1,0,output));
    malformed=wire;malformed[1]=char(u8(malformed[1])&~0x40);CHECK(!wpa2_ccmp::decrypt(key,malformed,output));
    malformed=wire;malformed[27]=0;CHECK(!wpa2_ccmp::decrypt(key,malformed,output)); // ExtIV required
    malformed=wire;malformed[27]|=1;CHECK(!wpa2_ccmp::decrypt(key,malformed,output)); // reserved IV bits
#undef CHECK
    return checks;
}
