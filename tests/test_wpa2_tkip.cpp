#include "wpa2_tkip.h"
#include "wifi_frame.h"
#include <stdio.h>

namespace {
Bytes hex(const char *text) {
    Bytes out;
    for(unsigned i=0;text[i];i+=2) {
        const unsigned a=text[i]<='9'?text[i]-'0':text[i]-'a'+10;
        const unsigned b=text[i+1]<='9'?text[i+1]-'0':text[i+1]-'a'+10;
        out+=char((a<<4)|b);
    }
    return out;
}
Bytes protected_header(Bytes frame) {frame[1]=char(u8(frame[1])|0x40);return frame;}
}
int wpa2_tkip_tests()
{
    int checks=0;
#define CHECK(x) do {++checks;if(!(x)){printf("[FAIL] TKIP line%d: %s\n",__LINE__,#x);return -1;}} while(0)
    /* Independent IEEE802.11i-2004 Annex H known answers, including carry
     * between the two mixing phases. Source: inf.ufsc.br/~bosco.sobral/
     * ensino/ine5377/802.11i-2004.pdf, H.1.1/H.2.1.2. */
    static const char *keys[]={"000102030405060708090a0b0c0d0e0f","63893b250840b8ae0bd0fa7e61d2783e",
        "983a16ef4facb351aa9ecc271d7309e2","c8adc16a8b4dda3b4dd5b65438359b05"};
    static const char *addresses[]={"102233445566","64f2eaeddc25","509c4b1727d9","945e244e4d6e"};
    static const u64 numbers[]={0,1,0x20dcfd43ffffull,0x20dcfd440000ull,0xf0a410fc058cull,
        0xf0a410fc058dull,0x8b1573b730f8ull,0x8b1573b730f9ull};
    static const char *seeds[]={"00200033ea8d2f60ca6d1374234a660b","00200190ffdc314389a9d9d074fd20aa",
        "ff7fff93810fc6e58f5dd326251544ce","002000498ca471fcfbfaa16e3610f005",
        "05258cf4d85152f4d9af1a64f1d07021","05258d09f81543b76a596fc2c6738b30",
        "3030f8650da073ea614ea8f474ee0319","3030f93155ce293437cc76712716ab8f"};
    for(unsigned i=0;i<8;++i)CHECK(wpa2_tkip::key_mix(hex(keys[i/2]),hex(addresses[i/2]),numbers[i])==hex(seeds[i]));
    static const char *messages[]={"","M","Mi","Mic","Mich","Michael"};
    static const char *mics[]={"82925c1ca1d130b8","434721ca40639b3f","e8f9becae97e5d29",
        "90038fc6cf13c1db","d55e100510128986","0a942b124ecaa546"};
    Bytes mic_key(8,0);
    for(unsigned i=0;i<6;++i) {CHECK(wpa2_tkip::michael(mic_key,messages[i])==hex(mics[i]));mic_key=hex(mics[i]);}
    CHECK(wifi_frame::crc32("123456789")==0xcbf43926u);
    /* H.6.3 also independently checks complete encapsulation: address/MIC
     * input, RC4, IV/TSC byte order and ICV, not merely round-trip symmetry. */
    const Bytes ieee_key=hex("1234567890123456789012345678901234567890123456789012345678901234");
    const Bytes ieee_prepared=hex(
        "08422c00020304050608020304050607020304050607d0020020012000000000"
        "aaaa03000000080045000054000040004001a555c0a80a02c0a80a0108003ab0"
        "00000000cd4c05000000000008090a0b0c0d0e0f101112131415161718191a1b"
        "1c1d1e1f202122232425262728292a2b2c2d2e2f30313233343536376881a3f3d648d03c");
    const Bytes ieee_wire=hex(
        "08422c00020304050608020304050607020304050607d0020020012000000000"
        "c00e14fce7cfabc77547e666e57c0dac704a1e358a88c11c8e2e282e3801027a"
        "4656055ee93e9c254702e9735805ddb5769ba73f1ebb56e844ef912285d3dd6e"
        "541e823873558adba079068abd7f7f50959675acc4b4de9aa99c05f289a7c52fee5bfc14f6f8e5f8");
    const Bytes ieee_plain=ieee_prepared.substr(0,24)+ieee_prepared.substr(32,ieee_prepared.size()-40);
    Bytes ieee_encoded,ieee_decoded;
    CHECK(wpa2_tkip::encrypt(ieee_key.substr(0,16),ieee_key.substr(16,8),ieee_plain,1,0,ieee_encoded));
    CHECK(ieee_encoded==ieee_wire);
    CHECK(wpa2_tkip::decrypt(ieee_key.substr(0,16),ieee_key.substr(16,8),ieee_wire,ieee_decoded));
    CHECK(ieee_decoded==ieee_plain);
    const Bytes key=hex(keys[0]),base=hex("080100000200000000011022334455660200000000020000");
    static const unsigned lengths[]={0,1,3,4,5,15,16,17,255,256,1500,65527};
    for(unsigned mode=0;mode<8;++mode)for(unsigned n=0;n<sizeof(lengths)/sizeof(lengths[0]);++n) {
        Bytes frame=base;frame[1]=char(mode&3);
        if((mode&3)==3)frame+=hex("123456789abc");
        if(mode&4) {frame[0]=char(0x88);frame+=hex("0500");}
        const unsigned hlen=unsigned(frame.size());
        for(unsigned i=0;i<lengths[n];++i)frame+=char(i*43+17);
        Bytes wire,plain;wpa2_tkip::Header header;
        CHECK(wpa2_tkip::encrypt(key,mic_key,frame,0xffffffffffffull,3,wire));
        CHECK(wire.size()==frame.size()+20 && wpa2_tkip::inspect(wire,header));
        CHECK(header.header_size==hlen && header.packet_number==0xffffffffffffull && header.key_id==3);
        CHECK(header.priority==((mode&4)?5:0));
        CHECK(wpa2_tkip::decrypt(key,mic_key,wire,plain,&header) && plain==protected_header(frame));
        CHECK(wpa2_tkip::decrypt(key,mic_key,wire,plain,&header,true) && plain.size()==frame.size()+12);
        CHECK(plain.substr(0,frame.size())==protected_header(frame));
        CHECK(g32le(plain,plain.size()-4)==wifi_frame::crc32(plain.substr(hlen,plain.size()-hlen-4)));
        plain=frame;CHECK(wpa2_tkip::encrypt(key,mic_key,plain,1,0,plain));
        CHECK(wpa2_tkip::decrypt(key,mic_key,plain,plain) && plain==protected_header(frame));
        if(mode&4) {Bytes bad=wire;bad[hlen-2]^=1;CHECK(!wpa2_tkip::decrypt(key,mic_key,bad,plain));}
    }
    Bytes wire,plain;wpa2_tkip::Header header;
    CHECK(wpa2_tkip::encrypt(key,mic_key,base+"payload",0x10203040506ull,1,wire));
    for(unsigned i=24;i<wire.size();++i)for(unsigned bit=0;bit<8;++bit) {
        if(i==27 && bit>=6)continue; // key ID selects external key, not part of the MIC.
        Bytes bad=wire;bad[i]^=char(1u<<bit);plain="old";
        CHECK(!wpa2_tkip::decrypt(key,mic_key,bad,plain) && plain.empty());
    }
    for(unsigned n=0;n<wire.size();++n) {
        plain="old";CHECK(!wpa2_tkip::decrypt(key,mic_key,wire.substr(0,n),plain) && plain.empty());
    }
    // Correct RC4/ICV cannot bypass the independent Michael authenticator.
    Bytes complete=base+Bytes(16,'x'),forged;
    CHECK(wpa2_tkip::encrypt_mpdu(key,complete,1,0,forged));
    CHECK(wpa2_tkip::decrypt_mpdu(key,forged,plain) && plain==protected_header(complete));
    CHECK(!wpa2_tkip::decrypt(key,mic_key,forged,plain) && plain.empty());
    wpa2_tkip::Failure failure=wpa2_tkip::NO_FAILURE;
    CHECK(!wpa2_tkip::decrypt(key,mic_key,forged,plain,0,false,&failure) && failure==wpa2_tkip::BAD_MIC);
    CHECK(!wpa2_tkip::decrypt(Bytes(16,'x'),mic_key,wire,plain,0,false,&failure) && failure==wpa2_tkip::BAD_ICV);
    CHECK(!wpa2_tkip::decrypt(key,Bytes(7,'x'),wire,plain,0,false,&failure) && failure==wpa2_tkip::INVALID_KEY);
    CHECK(!wpa2_tkip::decrypt(key,mic_key,wire.substr(0,12),plain,0,false,&failure) && failure==wpa2_tkip::INVALID_FRAME);
    CHECK(wpa2_tkip::decrypt(key,mic_key,wire,plain,0,false,&failure) && failure==wpa2_tkip::NO_FAILURE);
    CHECK(!wpa2_tkip::decrypt(Bytes(16,'x'),mic_key,wire,plain));
    CHECK(!wpa2_tkip::decrypt(key,Bytes(8,'x'),wire,plain));
    for(unsigned i=10;i<22;++i) {Bytes bad=wire;bad[i]^=1;CHECK(!wpa2_tkip::decrypt(key,mic_key,bad,plain));}
    // For ToDS traffic, Michael authenticates addr3 DA + addr2 SA, not RA.
    Bytes bad=wire;bad[4]^=1;CHECK(wpa2_tkip::decrypt(key,mic_key,bad,plain));
    bad=wire;bad[2]^=127;bad[3]^=99;bad[22]^=char(0xf0);bad[23]^=127;bad[1]^=0x38;
    CHECK(wpa2_tkip::decrypt(key,mic_key,bad,plain)); // mutable MAC fields.
    bad=base;bad[1]|=4;CHECK(!wpa2_tkip::encrypt(key,mic_key,bad,1,0,plain));
    bad=wire;bad[1]|=4;CHECK(!wpa2_tkip::decrypt(key,mic_key,bad,plain));
    CHECK(!wpa2_tkip::decrypt(key,mic_key,bad,plain,0,false,&failure) && failure==wpa2_tkip::FRAGMENTED_FRAME);
    bad=wire;bad[22]|=1;CHECK(!wpa2_tkip::decrypt(key,mic_key,bad,plain));
    bad=base;bad[0]=char(0xd0);CHECK(!wpa2_tkip::encrypt(key,mic_key,bad,1,0,plain));
    bad=base;bad[0]=char(0x88);bad+=hex("8000");CHECK(!wpa2_tkip::encrypt(key,mic_key,bad,1,0,plain));
    bad[24]=0;bad[1]|=char(0x80);bad+=Bytes(4,0);CHECK(!wpa2_tkip::encrypt(key,mic_key,bad,1,0,plain));
    CHECK(!wpa2_tkip::encrypt(key,mic_key,base+Bytes(65528,'x'),1,0,plain));
    CHECK(!wpa2_tkip::encrypt(key,mic_key,base,0x1000000000000ull,0,plain));
    CHECK(!wpa2_tkip::encrypt(key,mic_key,base,1,4,plain));
    CHECK(wpa2_tkip::key_mix(Bytes(15,'x'),hex(addresses[0]),0).empty());
    CHECK(wpa2_tkip::key_mix(key,Bytes(5,'x'),0).empty());
    CHECK(wpa2_tkip::michael(Bytes(7,'x'),"hello").empty());
    printf("TKIP: %d checks passed\n",checks);
    return checks;
#undef CHECK
}
#ifdef WPA2_TKIP_TEST_MAIN
int main() {return wpa2_tkip_tests()<0?1:0;}
#endif
