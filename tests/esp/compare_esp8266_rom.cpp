/* Optional differential check against an externally supplied silicon ROM.
 * Build (from the repository root):
 * g++ -std=gnu++98 -O2 -Isrc tests/esp/compare_esp8266_rom.cpp \
 *     src/arch/xtensa/xtensa_cpu.cpp src/crypto_prims.cpp src/common.cpp \
 *     -o build/compare_esp8266_rom
 * Run: build/compare_esp8266_rom /path/to/bootrom.bin
 * No proprietary ROM bytes are stored in this test. The accepted image and
 * its provenance are identified in esp8266_rom_phy.h; reject other images
 * instead of assuming their entry points or data layout are compatible.
 * Host callbacks provide identical input/record every observable call;
 * the routines under comparison execute as LX106 instructions on both sides. */
#include "arch/xtensa/xtensa_cpu.h"
#include "esp8266/esp8266_rom_phy.h"
#include "crypto_prims.h"
#include <fstream>
#include <iterator>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {
Bytes supplied_rom;
struct Bus: XtensaBus {
    Bytes ram;
    const Bytes &rom,&bridge;
    u32 sample_i,sample_q;
    Bus():ram(0x18000,0),rom(supplied_rom),bridge(esp8266_rom_phy::bridge_code()),sample_i(0),sample_q(0) {
        esp8266_rom_phy::initialize(ram);
    }
    bool read(u32 a,unsigned n,u32 &v,bool) {
        if(n==4 && a==0x600005dc) {v=sample_i;return true;}
        if(n==4 && a==0x600005e0) {v=sample_q;return true;}
        const Bytes *b=0;u32 off=0;
        if(a>=0x3ffe8000 && a<0x40000000){b=&ram;off=a-0x3ffe8000;}
        else if(a>=0x40000000 && a<0x40010000){b=&rom;off=a-0x40000000;}
        else if(a>=0x40010000){b=&bridge;off=a-0x40010000;}
        if(!b || off>b->size() || n>b->size()-off)return false;
        v=0;for(unsigned i=0;i<n;++i)v|=u32(u8((*b)[off+i]))<<(8*i);return true;
    }
    bool write(u32 a,unsigned n,u32 v) {
        if(a<0x3ffe8000 || a>0x40000000 || n>0x40000000-a)return false;
        for(unsigned i=0;i<n;++i)ram[a-0x3ffe8000+i]=char(v>>(8*i));
        return true;
    }
    u32 get(u32 a,unsigned n=4){u32 v=0;if(!read(a,n,v,false))abort();return v;}
};
struct Outcome { std::vector<u32> events;u32 values[4],ret,sp; };
Outcome run(bool native,unsigned gain,unsigned fine,s32 sample_i,s32 sample_q,unsigned flags,unsigned scale,unsigned pattern)
{
    Bus b;XtensaCpu c(b);Outcome o;unsigned measurements=0;
    for(unsigned t=0;t<2;++t) {
        u32 p=0x3fff8000+t*0x200;
        b.write(p,4,0x400060c0);b.write(p+16,4,0x40101020);
        b.write(p+172,4,0x40101010+t*4);b.write(p+176,4,0x40101000);
    }
    b.write(0x3fffc730,4,0x3fff8000);
    if(scale)b.write(0x3fffc850+fine,1,scale);
    c.set_reg(0,0x40100000);c.set_reg(1,0x3ffff000);c.set_reg(2,4000);c.set_reg(3,0x3fffa000);
    c.set_reg(4,10);c.set_reg(5,flags&1);c.set_reg(6,(flags>>1)&1);
    for(unsigned i=12;i<16;++i)c.set_reg(i,0x12340000+i);
    c.set_pc(native?0x40007bf0:esp8266_rom_phy::PBUS_DCO_SA2);
    for(unsigned step=0;c.pc()!=0x40100000 && step<50000;++step) {
        u32 pc=c.pc(),result=0;bool intercepted=true;
        if(pc==0x40101000) {
            o.events.push_back(pc);o.events.push_back(c.reg(2));o.events.push_back(c.reg(3));
            result=c.reg(3)==1?gain:fine<<3;
        } else if(pc==0x40101010 || pc==0x40101014) {
            o.events.push_back(pc);for(unsigned j=2;j<5;++j)o.events.push_back(c.reg(j));
        } else if(pc==0x40101020) {
            o.events.push_back(pc);o.events.push_back(c.reg(2));o.events.push_back(c.reg(3));
            s32 i=sample_i,q=sample_q;
            if(pattern==1 && measurements%3==2)i=q=0;
            if(pattern==2 && measurements%2) {i=s32(0u-u32(i));q=s32(0u-u32(q));}
            b.write(c.reg(4),4,u32(i));b.write(c.reg(4)+4,4,u32(q));++measurements;
            b.write(0x3fffc730,4,0x3fff8200);
        } else if(pc==0x400060c0) {
            o.events.push_back(pc);o.events.push_back(c.reg(2));
            result=s32(c.reg(2))<0?0-c.reg(2):c.reg(2);
        } else if(pc==0x40002ecc) {
            o.events.push_back(pc);o.events.push_back(c.reg(2));
        } else if(pc==0x40001d14) {
            o.events.push_back(pc);o.events.push_back(c.reg(2));
            unsigned n=c.reg(2)==0x3fffd934?7:c.reg(2)==0x3fffd96c?0:2;
            for(unsigned j=0;j<n;++j)o.events.push_back(j<5?c.reg(j+3):b.get(c.reg(1)+(j-5)*4));
        } else intercepted=false;
        if(intercepted){c.set_reg(2,result);c.set_pc(c.reg(0));}
        else if(c.step()!=XTENSA_OK){printf("fault %08x at %08x\n",c.fault_address(),pc);exit(2);}
    }
    if(c.pc()!=0x40100000){printf("loop %08x\n",c.pc());exit(2);}
    for(unsigned j=0;j<4;++j)o.values[j]=b.get(0x3fffa000+j*2,2);
    for(unsigned j=12;j<16;++j)if(c.reg(j)!=0x12340000+j)abort();
    o.ret=c.reg(2);o.sp=c.reg(1);return o;
}
Outcome trim(bool native,u32 input,unsigned selector,unsigned mode,unsigned kind=0)
{
    Bus b;XtensaCpu c(b);Outcome o;
    b.write(0x3fffc730,4,0x3fff8000);
    b.write(0x3fff8000+156,4,0x40101000);b.write(0x3fff8200+156,4,0x40101004);
    c.set_reg(0,0x40100000);c.set_reg(1,0x3ffff000);
    c.set_reg(2,input);c.set_reg(3,selector);c.set_reg(4,mode);
    b.write(0x3fffa000,4,0xdeadbeef);
    if(kind==2) {c.set_reg(3,0x3fffa000);c.set_reg(4,selector);c.set_reg(5,mode);}
    for(unsigned j=12;j<16;++j)c.set_reg(j,0x12340000+j);
    c.set_pc(native?(kind==2?0x40008264:kind==1?0x4000678c:0x40008a70):
             (kind==2?esp8266_rom_phy::RFCAL_RXIQ_SET_REG:
              kind==1?esp8266_rom_phy::SET_ANA_INF_TX_SCALE:esp8266_rom_phy::RFCAL_TXIQ_SET_REG));
    for(unsigned step=0;c.pc()!=0x40100000 && step<1024;++step) {
        if(c.pc()==0x40101000 || c.pc()==0x40101004) {
            o.events.push_back(c.pc());for(unsigned j=2;j<8;++j)o.events.push_back(c.reg(j));
            b.write(0x3fffc730,4,0x3fff8200);c.set_reg(2,85);c.set_pc(c.reg(0));
        } else if(c.step()!=XTENSA_OK)abort();
    }
    if(c.pc()!=0x40100000)abort();
    for(unsigned j=12;j<16;++j)if(c.reg(j)!=0x12340000+j)abort();
    o.values[0]=b.get(0x3fffa000);o.ret=c.reg(2);o.sp=c.reg(1);return o;
}

Outcome callbacks(bool native,bool measurement,const u32 input[4],u32 sample_i,u32 sample_q)
{
    Bus b;XtensaCpu c(b);Outcome o;b.sample_i=sample_i;b.sample_q=sample_q;
    b.write(esp8266_rom_phy::POINTER,4,0x3fff8000);
    if(measurement) {
        b.write(0x3fff8000+52,4,0x40101000);
        b.write(0x3fff8200+48,4,0x40101004);
    } else {
        b.write(0x3fff8000+172,4,0x40101000);
        b.write(0x3fff8200+172,4,0x40101004);
    }
    c.set_reg(0,0x40100000);c.set_reg(1,0x3ffff000);
    for(unsigned j=0;j<4;++j)c.set_reg(2+j,input[j]);
    if(measurement)c.set_reg(4,0x3fffa000);
    for(unsigned j=12;j<16;++j)c.set_reg(j,0x12340000+j);
    c.set_pc(native?(measurement?0x4000615c:0x400067c8):
             (measurement?esp8266_rom_phy::DC_IQ_EST:esp8266_rom_phy::SET_LOOPBACK_GAIN));
    for(unsigned step=0;c.pc()!=0x40100000 && step<2048;++step) {
        if(c.pc()==0x40101000 || c.pc()==0x40101004) {
            o.events.push_back(c.pc());
            const unsigned count=measurement?(c.pc()==0x40101000?2:0):3;
            for(unsigned j=0;j<count;++j)o.events.push_back(c.reg(2+j));
            b.write(esp8266_rom_phy::POINTER,4,0x3fff8200);
            c.set_reg(2,85);c.set_pc(c.reg(0));
        } else if(c.step()!=XTENSA_OK) {
            fprintf(stderr,"Callback wrapper fault at %08x, address %08x\n",c.pc(),c.fault_address());exit(2);
        }
    }
    if(c.pc()!=0x40100000) {fprintf(stderr,"Callback wrapper did not return\n");exit(2);}
    for(unsigned j=0;j<4;++j)o.values[j]=b.get(0x3fffa000+j*4);
    for(unsigned j=12;j<16;++j)if(c.reg(j)!=0x12340000+j)abort();
    o.ret=c.reg(2);o.sp=c.reg(1);return o;
}

Outcome channel(bool native,u32 frequency,u32 flags)
{
    Bus b;XtensaCpu c(b);Outcome o;
    c.set_reg(0,0x40100000);c.set_reg(1,0x3ffff000);
    c.set_reg(2,frequency);c.set_reg(3,flags);
    for(unsigned j=12;j<16;++j)c.set_reg(j,0x12340000+j);
    c.set_pc(native?0x400065a4:esp8266_rom_phy::MHZ2IEEE);
    for(unsigned step=0;c.pc()!=0x40100000 && step<2048;++step)
        if(c.step()!=XTENSA_OK) {fprintf(stderr,"Channel conversion fault at %08x\n",c.pc());exit(2);}
    if(c.pc()!=0x40100000) {fprintf(stderr,"Channel conversion did not return\n");exit(2);}
    for(unsigned j=12;j<16;++j)if(c.reg(j)!=0x12340000+j)abort();
    o.ret=c.reg(2);o.sp=c.reg(1);return o;
}
} // namespace

int main(int argc,char **argv) {
    if(argc!=2) {fprintf(stderr,"Usage: %s /path/to/esp8266-bootrom.bin\n",argv[0]);return 2;}
    std::ifstream input(argv[1],std::ios::binary);
    supplied_rom.assign(std::istreambuf_iterator<char>(input),std::istreambuf_iterator<char>());
    const unsigned char expected[]={0x32,0xf1,0x99,0xbf,0x10,0xda,0x9a,0x08,
        0xc6,0xc4,0xe1,0xb5,0x56,0xb2,0x9c,0x76,0x06,0x65,0x6b,0x8a,0x6d,0x04,0xe4,0xf1,
        0x7d,0x5a,0xfa,0x74,0xe5,0xd9,0x8c,0x68};
    if(supplied_rom.size()!=65536 || sha256(supplied_rom)!=Bytes((const char *)expected,sizeof(expected))) {
        fprintf(stderr,"ROM must be the 65536-byte image identified by esp8266_rom_phy.h (SHA256 mismatch).\n");return 2;
    }
    const s32 samples[][2]={{0,0},{10,-10},{0,2},{3,-3},{10000,-10000},{-32768,32767},
        {2147483647,(-2147483647-1)},{123456,-654321},{-1,11}};
    const unsigned gains[]={0,4,0x1c,0x3c,0x7c};unsigned cases=0;
    for(unsigned g=0;g<5;++g)for(unsigned f=0;f<7;++f)for(unsigned s=0;s<9;++s)
    for(unsigned flags=0;flags<4;++flags)for(unsigned p=0;p<3;++p) {
        Outcome a=run(false,gains[g],f,samples[s][0],samples[s][1],flags,p?0:64,p);
        Outcome b=run(true,gains[g],f,samples[s][0],samples[s][1],flags,p?0:64,p);
        if(a.events!=b.events || a.ret!=b.ret || a.sp!=b.sp || memcmp(a.values,b.values,sizeof(a.values))) {
            printf("mismatch gain%u fine%u sample%u flags%u pattern%u events%u/%u\n",g,f,s,flags,p,unsigned(a.events.size()),unsigned(b.events.size()));
            for(unsigned k=0;k<a.events.size() && k<b.events.size();++k)if(a.events[k]!=b.events[k]){printf("event%u: %08x vs%08x\n",k,a.events[k],b.events[k]);break;}
            return 1;
        }
        ++cases;
    }
    printf("Native ROM/guest DCO differential: %u scenarios match values, callback sequence, output, SP and return\n",cases);
    cases=0;const u32 selectors[]={0,1,7},modes[]={0,1,2,255};
    for(unsigned s=0;s<3;++s)for(unsigned m=0;m<4;++m)for(int i=-1026;i<=1026;++i) {
        u32 input=i<-1024?u32(i+1026?0x80000000u:0x7fffffffu):u32(i);
        Outcome a=trim(false,input,selectors[s],modes[m]),b=trim(true,input,selectors[s],modes[m]);
        if(a.events!=b.events || a.ret!=b.ret || a.sp!=b.sp) {
            printf("trim mismatch input%08x selector%u mode%u return%08x/%08x\n",input,selectors[s],modes[m],a.ret,b.ret);return 1;
        }
        ++cases;
    }
    printf("Native ROM/guest I/Q trim differential: %u scenarios match callbacks, SP and return\n",cases);
    const u32 counts[]={0,1,19,4000,0x7fffffff,0xfffffffe};
    const u32 sums[]={0,1,63,64,16000,u32(-8000),0x7fffffff,0x80000000,0xffffffff};
    cases=0;
    for(unsigned n=0;n<sizeof(counts)/sizeof(counts[0]);++n)
    for(unsigned i=0;i<sizeof(sums)/sizeof(sums[0]);++i)
    for(unsigned q=0;q<sizeof(sums)/sizeof(sums[0]);++q) {
        const u32 args[]={1,counts[n],0,0};
        Outcome a=callbacks(false,true,args,sums[i],sums[q]),b=callbacks(true,true,args,sums[i],sums[q]);
        if(a.events!=b.events || a.ret!=b.ret || a.sp!=b.sp || memcmp(a.values,b.values,sizeof(a.values))) {
            fprintf(stderr,"DC measurement mismatch count%08x I%08x Q%08x\n",counts[n],sums[i],sums[q]);return 1;
        }
        ++cases;
    }
    printf("Native ROM/guest DC measurement differential: %u scenarios match outputs, callbacks, SP and return\n",cases);
    cases=0;u32 random=0x12345678;
    for(unsigned n=0;n<256;++n) {
        u32 args[4];for(unsigned j=0;j<4;++j) {random=random*1664525u+1013904223u;args[j]=random;}
        Outcome a=callbacks(false,false,args,0,0),b=callbacks(true,false,args,0,0);
        if(a.events!=b.events || a.ret!=b.ret || a.sp!=b.sp) {
            fprintf(stderr,"Loopback gain mismatch case%u\n",n);return 1;
        }
        ++cases;
    }
    printf("Native ROM/guest loopback differential: %u scenarios match callbacks, SP and return\n",cases);
    cases=0;
    for(unsigned n=0;n<1028;++n) {
        const u32 scale=n==1024?0x7fffffffu:n==1025?0x80000000u:n==1026?0xfffffffeu:n==1027?0xffffffffu:n;
        Outcome a=trim(false,scale,0,0,true),b=trim(true,scale,0,0,true);
        if(a.events!=b.events || a.ret!=b.ret || a.sp!=b.sp) {
            fprintf(stderr,"Analog TX scale mismatch input%08x\n",scale);return 1;
        }
        ++cases;
    }
    printf("Native ROM/guest analog TX scale differential: %u scenarios match callbacks, SP and return\n",cases);
    cases=0;
    for(unsigned s=0;s<3;++s)for(unsigned m=0;m<4;++m)for(int i=-1026;i<=1026;++i) {
        u32 input=i<-1024?u32(i+1026?0x80000000u:0x7fffffffu):u32(i);
        Outcome a=trim(false,input,selectors[s],modes[m],2),b=trim(true,input,selectors[s],modes[m],2);
        if(a.events!=b.events || a.ret!=b.ret || a.sp!=b.sp || a.values[0]!=b.values[0]) {
            fprintf(stderr,"RX trim mismatch input%08x selector%u mode%u return%08x/%08x sign%08x/%08x\n",
                    input,selectors[s],modes[m],a.ret,b.ret,a.values[0],b.values[0]);return 1;
        }
        ++cases;
    }
    printf("Native ROM/guest RX I/Q trim differential: %u scenarios match sign byte, callbacks, SP and return\n",cases);
    const u32 channel_flags[]={0,0x7f,0x80,0xffffffff};cases=0;
    for(unsigned f=0;f<4;++f)for(unsigned n=0;n<6005;++n) {
        const u32 frequency=n==6001?0x7fffffffu:n==6002?0x80000000u:n==6003?0xfffffffeu:n==6004?0xffffffffu:n;
        Outcome a=channel(false,frequency,channel_flags[f]),b=channel(true,frequency,channel_flags[f]);
        if(a.ret!=b.ret || a.sp!=b.sp) {
            fprintf(stderr,"MHz conversion mismatch input%08x flags%08x return%08x/%08x\n",
                    frequency,channel_flags[f],a.ret,b.ret);return 1;
        }
        ++cases;
    }
    printf("Native ROM/guest MHz conversion differential: %u scenarios match SP and return\n",cases);
    return 0;
}
