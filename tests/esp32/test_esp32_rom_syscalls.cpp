#include "esp/esp_machine.h"
#include "crypto_prims.h"
#include <stdio.h>
#include <stdlib.h>
#include <fstream>
#include <sstream>

int esp32_rom_syscall_tests()
{
    int checks=0;
#define CHECK(x) do {++checks;if(!(x)){printf("[FAIL] ESP32 syscall line%d: %s\n",__LINE__,#x);return -1;}} while(0)
    const char *rom_path=getenv("ESP32_ROM");Bytes native;
    if(rom_path && *rom_path) {
        std::ifstream input(rom_path,std::ios::binary);CHECK(input.good());
        std::ostringstream contents;contents<<input.rdbuf();native=contents.str();CHECK(!native.empty());
    }
    static const u32 functions[]={0x40001778,0x4000178c,0x400017dc,0x400017f4,0x40001808,0x4000181c};
    static const unsigned slots[]={19,20,23,15,8,21},arguments[]={1,3,3,1,1,3};
    /* Self-authored windowed callbacks. __getreent loads a mutable pointer,
     * increments its context counter, then the syscall records its arguments
     * into that context and returns context[3]. All execution is guest code. */
    const Bytes callbacks=H("0090fd3f36410021feff38421b3339421df0000036410039024912592228321df0");
    for(unsigned mode=0;mode<(native.empty()?1u:3u);++mode)for(unsigned n=0;n<6;++n) {
        EspMachine machine(esp::CHIP_ESP32);
        if(mode) {std::string error;CHECK(machine.load_rom(native,&error));machine.set_rom_hle(mode==2);}
        CHECK(machine.write(0x3ffae020,4,0x3ffd8000));
        CHECK(machine.write(0x3ffd8000,4,0x40080104));
        CHECK(machine.write(0x3ffd8000+4*slots[n],4,0x40080114));
        CHECK(machine.write(0x40080000,1,0xe0) && machine.write(0x40080001,1,0x08) && machine.write(0x40080002,1,0));
        for(unsigned i=0;i<callbacks.size();++i)CHECK(machine.write(0x40080100+i,1,u8(callbacks[i])));
        for(unsigned call=0;call<2;++call) {
            const u32 reent=0x3ffd9000+call*0x100,returned=call?0x12345678:0xfedcba98;
            CHECK(machine.write(0x40080100,4,reent));
            CHECK(machine.write(reent+12,4,returned));
            XtensaCpu &cpu=machine.cpu();cpu.reset(0x40080000);
            cpu.set_special(XT_SR_PS,0x40000);cpu.set_reg(1,0x3ffdd000);
            cpu.set_reg(8,functions[n]);cpu.set_reg(10,0x12345678);cpu.set_reg(11,0x200);cpu.set_reg(12,0x1b6);
            XtensaResult result=XTENSA_OK;
            for(unsigned step=0;step<2000 && result==XTENSA_OK && cpu.pc()!=0x40080003;++step)result=machine.step();
            if(result!=XTENSA_OK || cpu.pc()!=0x40080003)printf("mode%u fn%08x PC%08x: %s\n",mode,functions[n],cpu.pc(),machine.diagnostic().c_str());
            CHECK(result==XTENSA_OK && cpu.pc()==0x40080003);
            if(cpu.reg(10)!=returned || cpu.reg(1)!=0x3ffdd000)printf("mode%u fn%08x call%u ret=%08x expected=%08x sp=%08x a2=%08x\n",mode,functions[n],call,cpu.reg(10),returned,cpu.reg(1),cpu.reg(2));
            CHECK(cpu.reg(10)==returned && cpu.reg(1)==0x3ffdd000);
            u32 value=0;CHECK(machine.read(reent+16,4,value,false) && value==1);
            const u32 expected[]={0x12345678,0x200,0x1b6};
            for(unsigned a=0;a<arguments[n];++a)CHECK(machine.read(reent+4*a,4,value,false) && value==expected[a]);
        }
    }
    EspMachine absent(esp::CHIP_ESP32);absent.cpu().set_pc(0x4000178c);
    CHECK(absent.step()==XTENSA_MEMORY_FAULT); // never manufacture a successful file open.

    /* ROM qsort (0x40056424): descending 16-bit halfword comparator across 300
     * elements (> 256, elem_size == 2) in built-in, native and HLE modes. */
    const Bytes caller_stub=H("364100e00800"); /* entry a1,32; callx8 a8 */
    const Bytes desc_u16_cmp=H("3621004212005213004025c01df0");
    for(unsigned mode=0;mode<(native.empty()?1u:3u);++mode) {
        EspMachine machine(esp::CHIP_ESP32);
        if(mode) {std::string error;CHECK(machine.load_rom(native,&error));machine.set_rom_hle(mode==2);}
        for(unsigned i=0;i<caller_stub.size();++i)CHECK(machine.write(0x40080000+i,1,u8(caller_stub[i])));
        for(unsigned i=0;i<desc_u16_cmp.size();++i)CHECK(machine.write(0x40080100+i,1,u8(desc_u16_cmp[i])));
        const unsigned count=300;
        const u32 array_base=0x3ffd4000u;
        for(unsigned i=0;i<count;++i) {
            const u16 val=u16(((i*173u)+41u)%1009u);
            CHECK(machine.write(array_base+i*2,2,val));
        }
        XtensaCpu &cpu=machine.cpu();cpu.reset(0x40080000);
        cpu.set_special(XT_SR_PS,0x60020u);cpu.set_reg(1,0x3ffdd000);
        CHECK(machine.write(0x3ffdd000-12,4,0x3ffdd040u));
        CHECK(machine.step()==XTENSA_OK && cpu.pc()==0x40080003); /* execute entry a1,32 */
        cpu.set_reg(8,0x40056424u);
        cpu.set_reg(10,array_base);cpu.set_reg(11,count);cpu.set_reg(12,2);cpu.set_reg(13,0x40080100u);
        XtensaResult result=XTENSA_OK;
        for(unsigned step=0;step<400000 && result==XTENSA_OK && cpu.pc()!=0x40080006;++step)result=machine.step();
        CHECK(result==XTENSA_OK && cpu.pc()==0x40080006 && cpu.reg(1)==0x3ffdcfe0u);
        u32 prev=0xffffu;
        for(unsigned i=0;i<count;++i) {
            u32 cur=0;
            CHECK(machine.read(array_base+i*2,2,cur,false) && cur<=prev);
            prev=cur;
        }
    }
    {
        EspMachine null_cmp(esp::CHIP_ESP32);
        XtensaCpu &cpu=null_cmp.cpu();cpu.reset(0x40056424u);
        cpu.set_special(XT_SR_PS,0x60020u);cpu.set_reg(2,0x3ffd4000u);cpu.set_reg(3,4);cpu.set_reg(4,4);cpu.set_reg(5,0);
        CHECK(null_cmp.step()==XTENSA_MEMORY_FAULT);
    }
    /* ROM div() (0x40056348). INT_MIN / -1 does not fit a 32-bit quotient: the chip's own
     * divide gives (INT_MIN, 0) there, where the host's would trap and take the emulator
     * down with the guest. */
    {
        static const u32 divisions[][4]={ /* numerator, denominator, quotient, remainder */
            {7,2,3,1},{0xfffffff9u,2,0xfffffffdu,0xffffffffu},{5,0,0,0},
            {0x80000000u,0xffffffffu,0x80000000u,0},{0x80000000u,1,0x80000000u,0}};
        for(unsigned n=0;n<sizeof(divisions)/sizeof(divisions[0]);++n) {
            EspMachine machine(esp::CHIP_ESP32);
            XtensaCpu &cpu=machine.cpu();cpu.reset(0x40056348u);
            cpu.set_reg(0,0x40080000u);cpu.set_reg(2,divisions[n][0]);cpu.set_reg(3,divisions[n][1]);
            CHECK(machine.step()==XTENSA_OK && cpu.pc()==0x40080000u);
            CHECK(cpu.reg(2)==divisions[n][2] && cpu.reg(3)==divisions[n][3]);
        }
    }
    /* ROM MD5Init/MD5Update/MD5Final (0x4005da7c, 0x4005da9c, 0x4005db1c). The length is the
     * guest's: it is hashed piece by piece, so the digest is that of the whole, and a length
     * that runs off readable memory fails the call at its first missing byte instead of
     * being buffered on the host first. */
    {
        EspMachine machine(esp::CHIP_ESP32);
        const u32 context=0x3ffd9000u,data=0x3ffd4000u,digest=0x3ffd9100u,back=0x40080000u;
        Bytes text;
        for(unsigned i=0;i<1000;++i) {text+=(char)(i*7u+3u);CHECK(machine.write(data+i,1,u8(text[i])));}
        XtensaCpu &cpu=machine.cpu();
        cpu.reset(0x4005da7cu);cpu.set_reg(0,back);cpu.set_reg(2,context);
        CHECK(machine.step()==XTENSA_OK && cpu.pc()==back);
        cpu.reset(0x4005da9cu);cpu.set_reg(0,back);cpu.set_reg(2,context);cpu.set_reg(3,data);cpu.set_reg(4,1000);
        CHECK(machine.step()==XTENSA_OK && cpu.pc()==back);
        cpu.reset(0x4005db1cu);cpu.set_reg(0,back);cpu.set_reg(2,digest);cpu.set_reg(3,context);
        CHECK(machine.step()==XTENSA_OK && cpu.pc()==back);
        const Bytes expected=md5(text);
        for(unsigned i=0;i<16;++i) {u32 value=0;CHECK(machine.read(digest+i,1,value,false) && value==u8(expected[i]));}
        cpu.reset(0x4005da9cu);cpu.set_reg(0,back);cpu.set_reg(2,context);cpu.set_reg(3,0x20000000u);cpu.set_reg(4,0xffffffffu);
        CHECK(machine.step()==XTENSA_MEMORY_FAULT && !machine.diagnostic().empty());
    }
    printf("ESP32 ROM syscalls: %d checks passed%s\n",checks,native.empty()?"":" (including supplied-ROM parity)");
    return checks;
#undef CHECK
}
#ifdef ESP32_ROM_SYSCALL_TEST_MAIN
int main() {return esp32_rom_syscall_tests()<0?1:0;}
#endif
