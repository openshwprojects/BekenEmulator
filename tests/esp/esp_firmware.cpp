/* Real firmware acceptance tests. Unlike image-loader tests, these require
 * guest-executed UART milestones and continued execution after initialization.
 * Missing fixtures and unimplemented hardware are failures, never passes. */
#include "esp/esp_machine.h"
#include "esp/esp_fixtures.h"
#include "esp/esp_acceptance.h"
#include "esp/esp_network_acceptance.h"
#include "esp/esp_ble_acceptance.h"
#include "esp/esp_ble_scan_acceptance.h"
#include "esp/esp_gpio.h"
#include "esp8266/esp_wifi_acceptance.h"
#include "crypto_prims.h"
#include "platform.h"
#include <stdio.h>
#include <stdlib.h>
#include <memory>

namespace {
struct TraceSample {
    u32 pc,a0,a1,a4,ps,windowbase,windowstart;
};

/* Optional firmware-debug observation. It sees actual guest GPIO register
 * reads, including ROM calls, without modifying device state or instructions. */
class FirmwareMachine:public EspMachine {
    struct ReadSite {
        u32 pc,caller,a12;
        u64 total,pressed,low,first_us,last_us;
    } sites_[32];
    struct ReadSample {
        u64 us;
        u32 pc,caller,sp,a12,a13,input,stack[4],referent[12];
        bool pressed,stack_valid,referent_valid;
    } samples_[128];
    bool enabled_,pressed_;
    u32 address_,mask_;
    unsigned count_;
    u64 overflow_,sample_count_;
    bool ram_span(u32 address,unsigned words) const {
        if(address&3)return false;
        const u64 end=u64(address)+u64(words)*4;
        if(chip()==esp::CHIP_ESP32S3)
            return address>=0x3fc88000u && end<=0x3fd00000ull;
        const u32 lower=chip()==esp::CHIP_ESP32?0x3ffae000u:0x3ffe8000u;
        if(address>=lower && end<=0x40000000ull)return true;
        /* The ESP8266 SDK may use the unused IRAM tail as an internal heap. */
        return chip()==esp::CHIP_ESP8266 && address>=0x40100000u && end<=0x40110000ull;
    }
    bool read_ram(u32 address,u32 *words,unsigned count) {
        /* Only mapped internal RAM: diagnostics cannot touch MMIO, caches,
         * or unmapped addresses and therefore cannot create a guest fault. */
        if(!ram_span(address,count))return false;
        for(unsigned i=0;i<count;++i)
            if(!EspMachine::read(address+i*4,4,words[i],false))return false;
        return true;
    }
public:
    FirmwareMachine(esp::Chip chip,bool observe,int pin):EspMachine(chip),enabled_(observe && pin>=0),
        pressed_(false),
        address_(chip==esp::CHIP_ESP32S3?(pin>=32?0x60004040u:0x6000403cu):
                 (chip==esp::CHIP_ESP32?(pin>=32?0x3ff44040u:0x3ff4403cu):0x60000318u)),
        mask_(pin>=0?1u<<(pin&31):0),count_(0),overflow_(0),sample_count_(0) {}
    virtual bool read(u32 address,unsigned size,u32 &value,bool instruction) {
        const bool result=EspMachine::read(address,size,value,instruction);
        if(enabled_ && result && !instruction && address==address_) {
            const XtensaCpu &core=cpu(active_core());
            ReadSample &sample=samples_[sample_count_++%128];
            sample.us=elapsed_us();sample.pc=core.pc();sample.caller=core.reg(0);
            sample.sp=core.reg(1);sample.a12=core.reg(12);sample.a13=core.reg(13);
            sample.input=value;sample.pressed=pressed_;
            sample.stack_valid=read_ram(sample.sp,sample.stack,4);
            sample.referent_valid=sample.stack_valid && read_ram(sample.stack[2],sample.referent,12);
            unsigned i=0;
            while(i<count_ && (sites_[i].pc!=core.pc() || sites_[i].caller!=core.reg(0) || sites_[i].a12!=core.reg(12)))++i;
            if(i==count_) {
                if(count_==32){++overflow_;return result;}
                ReadSite site={core.pc(),core.reg(0),core.reg(12),0,0,0,elapsed_us(),0};sites_[count_++]=site;
            }
            ReadSite &site=sites_[i];++site.total;site.last_us=elapsed_us();
            if(pressed_){++site.pressed;if(!(value&mask_))++site.low;}
        }
        return result;
    }
    void observe_press(bool pressed){pressed_=pressed;}
    void print_reads() const {
        if(!enabled_)return;
        printf("[gpio-reads] sites=%u overflow=%llu\n",count_,(unsigned long long)overflow_);
        for(unsigned i=0;i<count_;++i) {
            const ReadSite &s=sites_[i];
            printf("  PC=%08x caller=%08x a12=%08x reads=%llu during_press=%llu low=%llu first_us=%llu last_us=%llu\n",
                s.pc,s.caller,s.a12,(unsigned long long)s.total,(unsigned long long)s.pressed,
                (unsigned long long)s.low,(unsigned long long)s.first_us,(unsigned long long)s.last_us);
        }
        const unsigned kept=sample_count_<128?(unsigned)sample_count_:128;
        printf("[gpio-read-samples] retained=%u total=%llu; stack[2] referents are raw RAM, not decoded firmware state\n",
            kept,(unsigned long long)sample_count_);
        for(unsigned i=0;i<kept;++i) {
            const ReadSample &s=samples_[(sample_count_-kept+i)%128];
            printf("  us=%llu press=%u PC=%08x caller=%08x SP=%08x a12=%08x a13=%08x input=%08x",
                (unsigned long long)s.us,s.pressed?1:0,s.pc,s.caller,s.sp,s.a12,s.a13,s.input);
            if(s.stack_valid) {
                printf(" stack=");for(unsigned j=0;j<4;++j)printf("%s%08x",j?",":"",s.stack[j]);
            }
            if(s.referent_valid) {
                printf(" referent=");for(unsigned j=0;j<12;++j)printf("%s%08x",j?",":"",s.referent[j]);
            }
            printf("\n");
        }
    }
};

void print_core_state(const EspMachine &machine,unsigned core)
{
    const XtensaCpu &cpu=machine.cpu(core);
    printf("  core%u PC=%08x PS=%08x WINDOWBASE=%u WINDOWSTART=%08x EPC1=%08x EXCCAUSE=%u EXCVADDR=%08x\n",
        core,cpu.pc(),cpu.special(XT_SR_PS),cpu.special(XT_SR_WINDOWBASE),cpu.special(XT_SR_WINDOWSTART),
        cpu.special(XT_SR_EPC1),cpu.special(XT_SR_EXCCAUSE),cpu.special(XT_SR_EXCVADDR));
    for(unsigned reg=0;reg<16;++reg) {
        if(!(reg&7))printf("    ");
        printf("a%u=%08x%s",reg,cpu.reg(reg),(reg&7)==7?"\n":" ");
    }
}

void print_gpio_state(EspMachine &machine,const EspFixture &fixture,const char *event)
{
    const bool s3=machine.chip()==esp::CHIP_ESP32S3;
    const bool esp32=machine.chip()==esp::CHIP_ESP32;
    const u32 base=s3?0x60004000u:(esp32?0x3ff44000u:0x60000300u);
    u32 input=0,status=0,config=0,mux=0;
    machine.EspMachine::read(base+((esp32 || s3)?0x3c:0x18),4,input,false);
    machine.EspMachine::read(base+((esp32 || s3)?0x44:0x1c),4,status,false);
    machine.EspMachine::read(base+(s3?0x74:(esp32?0x88:0x28))+fixture.button_pin*4,4,config,false);
    machine.EspMachine::read(esp_gpio::mux_address(machine.chip(),fixture.button_pin),4,mux,false);
    bool bin=false,bout=false,ben=false,rin=false,rout=false,ren=false;
    machine.gpio_state(fixture.button_pin,bin,bout,ben);
    machine.gpio_state(fixture.relay_pin,rin,rout,ren);
    printf("[gpio] %s: %s us=%llu button%d(in=%u en=%u mux=%08x config=%08x) relay%d(out=%u en=%u) input=%08x status=%08x",
        fixture.label,event,(unsigned long long)machine.elapsed_us(),fixture.button_pin,
        bin?1:0,ben?1:0,mux,config,fixture.relay_pin,rout?1:0,ren?1:0,input,status);
    for(unsigned core=0;core<machine.core_count();++core)
        printf(" core%u(PC=%08x PS=%08x INTENABLE=%08x INTERRUPT=%08x)",core,machine.cpu(core).pc(),
            machine.cpu(core).special(XT_SR_PS),machine.cpu(core).special(XT_SR_INTENABLE),
            machine.cpu(core).special(XT_SR_INTERRUPT));
    printf("\n");fflush(stdout);
}

bool run_fixture(const std::string &root, const EspFixture &fixture,
                 u64 budget, double timeout, bool bootloader, bool trace,bool progress,bool wifi_rx,bool wifi_probe_reply,bool wifi_network,bool ble_advertising,bool ble_scanning,bool ble_active_scanning,u64 button_delay_us,bool gpio_reads,bool rom_hle,
                 const StrList &adc_inputs,const std::string &wifi_passphrase)
{
    Bytes flash;
    if(button_delay_us==~u64(0))button_delay_us=u64(fixture.button_ready_ms)*1000;
    std::string error;
    const std::string path=root.empty()?fixture.relative_path:path_join(root,fixture.relative_path);
    if (!read_file(path, flash)) {
        printf("[FAIL] %s: fixture missing under %s\n", fixture.label, root.c_str());
        return false;
    }
    const std::string digest=hexstr(sha256(flash));
    if (fixture.sha256[0] && digest != fixture.sha256) {
        printf("[FAIL] %s: fixture SHA-256 mismatch\n", fixture.label);
        return false;
    }
    if(!fixture.sha256[0])printf("[image] %s: bytes=%u SHA256=%s\n",fixture.label,(unsigned)flash.size(),digest.c_str());
    esp::FlashImage layout;
    if (!esp::parse_flash(flash, fixture.chip, layout, &error)) {
        printf("[FAIL] %s: %s\n", fixture.label, error.c_str());
        return false;
    }
    FirmwareMachine *observer=gpio_reads && fixture.button_pin>=0?
        new FirmwareMachine(fixture.chip,true,fixture.button_pin):0;
    std::auto_ptr<EspMachine> storage(observer?observer:new EspMachine(fixture.chip));
    EspMachine &machine=*storage;
    if(!machine.set_psram_size(fixture.psram_mb*0x100000)) {
        printf("[FAIL] %s: unsupported board PSRAM capacity\n",fixture.label);return false;
    }
    if (!machine.load(flash, layout, bootloader, &error)) {
        printf("[FAIL] %s: %s\n", fixture.label, error.c_str());
        return false;
    }
    std::map<int,int> adc_raw,adc_millivolts;
    StrList board_adc_inputs;
    if(fixture.adc_input[0])board_adc_inputs.push_back(fixture.adc_input);
    board_adc_inputs.insert(board_adc_inputs.end(),adc_inputs.begin(),adc_inputs.end());
    if(!esp::parse_adc_inputs(board_adc_inputs,fixture.chip,adc_raw,adc_millivolts,&error)) {
        printf("[FAIL] %s: invalid --adc input: %s\n",fixture.label,error.c_str());return false;
    }
    for(std::map<int,int>::const_iterator i=adc_raw.begin();i!=adc_raw.end();++i)
        if(!machine.set_adc_input((unsigned)(i->first/16)+1,i->first%16,i->second)) {
            printf("[FAIL] %s: could not set raw ADC channel %d\n",fixture.label,i->first);return false;
        }
    for(std::map<int,int>::const_iterator i=adc_millivolts.begin();i!=adc_millivolts.end();++i)
        if(!machine.set_adc_voltage((unsigned)(i->first/16)+1,i->first%16,i->second)) {
            printf("[FAIL] %s: could not set ADC voltage channel %d\n",fixture.label,i->first);return false;
        }
    std::string rom_path = env_get(fixture.chip == esp::CHIP_ESP32S3 ? "ESP32S3_ROM" :
                                   (fixture.chip == esp::CHIP_ESP32 ? "ESP32_ROM" : "ESP8266_ROM"));
    if(rom_hle && rom_path.empty()) {
        printf("[FAIL] %s: --rom-hle requires a supplied ESP32S3_ROM, ESP32_ROM or ESP8266_ROM image\n",fixture.label);
        return false;
    }
    if (!rom_path.empty()) {
        Bytes rom;
        if (!read_file(rom_path, rom) || !machine.load_rom(rom, &error)) {
            printf("[FAIL] %s: supplied ROM could not be loaded: %s\n", fixture.label, error.c_str());
            return false;
        }
        machine.set_rom_hle(rom_hle);
        printf("[rom] %s: mode=%s SHA256=%s path=%s\n",fixture.label,rom_hle?"hybrid":"native",
            hexstr(sha256(rom)).c_str(),rom_path.c_str());
    }
    TraceSample history[2][256] = {};
    u64 steps = 0;
    EspAcceptance acceptance(fixture.boot_marker,fixture.app_marker,bootloader,fixture.uart_command[0]!=0);
    EspUartProtocol protocol(fixture.factory_protocol);
    EspButtonAcceptance button;
    u64 last_gpio_us=0,next_gpio_us=0;
    unsigned gpio_resets=0;
    EspWifiRxAcceptance wifi(machine,wifi_probe_reply);
    if(wifi_rx && !machine.set_wifi_air(&wifi)) {
        printf("[FAIL] %s: could not attach Wi-Fi RX acceptance peer\n",fixture.label);
        return false;
    }
    std::auto_ptr<EspNetworkAcceptance> network(wifi_network?new EspNetworkAcceptance(machine,wifi_passphrase):0);
    EspBleAdvertisingAcceptance ble;
    if(ble_advertising && !machine.set_ble_air(&ble)) {
        printf("[FAIL] %s: BLE advertising requires classic ESP32\n",fixture.label);return false;
    }
    std::auto_ptr<EspBleScanAcceptance> ble_scan(ble_scanning?new EspBleScanAcceptance(machine,ble_active_scanning):0);
    if(ble_scan.get() && ble_scan->failed()) {
        printf("[FAIL] %s: %s\n",fixture.label,ble_scan->diagnostic().c_str());return false;
    }
    XtensaResult result = XTENSA_OK;
    double started = mono_time();
    for (; steps < budget; ++steps) {
        if((trace || progress) && steps && steps%10000000==0) {
            bool bin=false,bout=false,ben=false,rin=false,rout=false,ren=false;
            if(fixture.button_pin>=0) {
                machine.gpio_state(fixture.button_pin,bin,bout,ben);
                machine.gpio_state(fixture.relay_pin,rin,rout,ren);
            }
            printf("[progress] %s: instructions=%llu us=%llu core=%u PC=%08x boot=%s app=%s btn(in=%d en=%d) rly(out=%d en=%d) btn_done=%s\n",
                fixture.label,(unsigned long long)machine.instructions(),
                (unsigned long long)machine.elapsed_us(),machine.active_core(),
                machine.cpu(machine.active_core()).pc(),acceptance.boot_seen()?"yes":"no",
                acceptance.app_seen()?"yes":"no",bin?1:0,ben?1:0,rout?1:0,ren?1:0,button.complete()?"yes":"no");
            fflush(stdout);
        }
        if(trace)for(unsigned core=0;core<machine.core_count();++core) {
            const XtensaCpu &cpu=machine.cpu(core);
            TraceSample &sample=history[core][steps%256];
            sample.pc=cpu.pc();sample.a0=cpu.reg(0);sample.a1=cpu.reg(1);sample.a4=cpu.reg(4);
            sample.ps=cpu.special(XT_SR_PS);sample.windowbase=cpu.special(XT_SR_WINDOWBASE);
            sample.windowstart=cpu.special(XT_SR_WINDOWSTART);
        }
        result = machine.step();
        if (result != XTENSA_OK) break;
        /* Host-side observers do not execute guest instructions. Reuse this
         * step's counters instead of repeating the elapsed-time division in
         * each acceptance and GPIO check. */
        const u64 now_us=machine.elapsed_us(),instructions=machine.instructions();
        const unsigned resets=machine.reset_count();
        acceptance.observe(machine.uart(),instructions,now_us,resets);
        if(ble_advertising && ble.failed()) {error=ble.diagnostic();break;}
        if(ble_scan.get() && !(steps&1023)) {
            ble_scan->observe(machine.uart(),now_us);
            if(ble_scan->failed()) {error=ble_scan->diagnostic();break;}
        }
        if(fixture.uart_command[0])protocol.observe(machine.uart(),resets);
        if(wifi_rx) {
            wifi.observe();
            if(wifi.failed()) {error=wifi.error();break;}
        }
        if(network.get() && !(steps&1023)) {
            network->observe();
            if(network->failed()) {error=network->error();break;}
        }
        /* Query-capable firmware must actually schedule its UART task before
         * it can produce the required reply. Retry after each million steps
         * while firmware initializes its UART task. For factory-protocol
         * fixtures like Sonoff NSPanel, complete the factory handshake first. */
        if (fixture.uart_command[0] && steps > 0 && steps % 1000000 == 0) {
            const EspUartProtocol::Action action=protocol.next(machine.uart());
            if (action==EspUartProtocol::HANDSHAKE) {
                if (trace) printf("[handshake] %s: sending factory! at step %llu\n", fixture.label, (unsigned long long)steps);
                machine.receive_uart(0, "factory!\r\n");
            } else if (action==EspUartProtocol::QUERY) {
                if (trace && steps % 10000000 == 0) printf("[query] %s: sending %s at step %llu\n", fixture.label, fixture.uart_command, (unsigned long long)steps);
                machine.receive_uart(0, fixture.uart_command);
                acceptance.query_sent(machine.uart().size());
            }
        }
        /* Board switches are debounced on millisecond scales. Sampling their
         * stable state at 1 kHz avoids repeated map lookups on every instruction,
         * while preserving reset and clock-rollback detection immediately. */
        if(fixture.button_pin>=0 && (now_us>=next_gpio_us || now_us<last_gpio_us ||
                                   resets!=gpio_resets)) {
            last_gpio_us=now_us;next_gpio_us=now_us+1000;gpio_resets=resets;
            bool input=false,output=false,enabled=false;
            bool relay_input=false,relay_output=false,relay_enabled=false;
            if(!machine.gpio_state(fixture.button_pin,input,output,enabled) ||
               !machine.gpio_state(fixture.relay_pin,relay_input,relay_output,relay_enabled)) {
                error="board fixture refers to an unavailable GPIO";break;
            }
            EspButtonAcceptance::Action action=button.observe(acceptance.app_seen() && now_us>=button_delay_us,input&&!enabled,
                relay_enabled,relay_output,now_us,gpio_resets);
            if(action!=EspButtonAcceptance::NONE)
                print_gpio_state(machine,fixture,action==EspButtonAcceptance::PRESS?"before press":"before release");
            if(action!=EspButtonAcceptance::NONE &&
               !machine.set_gpio_input(fixture.button_pin,action==EspButtonAcceptance::PRESS?0:-1)) {
                error="could not drive the board button";break;
            }
            if(action!=EspButtonAcceptance::NONE)
                print_gpio_state(machine,fixture,action==EspButtonAcceptance::PRESS?"after press":"after release");
            if(observer && action!=EspButtonAcceptance::NONE)observer->observe_press(action==EspButtonAcceptance::PRESS);
            if(button.failed()) {error="short button press produced no relay response";break;}
        }
        if (acceptance.complete(instructions,now_us) &&
            (fixture.button_pin<0 || button.complete()) && (!wifi_rx || wifi.complete()) &&
            (!network.get() || network->complete()) && (!ble_advertising || ble.passed()) &&
            (!ble_scan.get() || ble_scan->passed())) break;
        if (!(steps&1023) && mono_time() - started > timeout) {
            error = "wall-clock deadline exceeded";
            break;
        }
    }
    const std::string failure_diagnostic=machine.diagnostic();
    bool passed = error.empty() && result == XTENSA_OK &&
        acceptance.complete(machine.instructions(),machine.elapsed_us()) &&
        (fixture.button_pin<0 || button.complete()) && (!wifi_rx || wifi.complete()) &&
        (!network.get() || network->complete()) && (!ble_advertising || ble.passed()) &&
        (!ble_scan.get() || ble_scan->passed());
    if(ble_advertising) {
        machine.set_ble_air(0);
        printf("[ble-air] %s: packets=%u events=%u validated=%s\n",fixture.label,ble.packets(),ble.events(),ble.passed()?"yes":"no");
    }
    if(ble_scan.get())printf("[ble-scan] %s: attempted=%u queued=%u received=%u channels=%u windows=%llu requests=%u responses=%u HCI_report=%s validated=%s\n",
        fixture.label,ble_scan->attempts(),ble_scan->queued(),ble_scan->received(),ble_scan->channels(),
        (unsigned long long)machine.ble_scan_events(),ble_scan->requests(),ble_scan->responses(),
        ble_scan->reported()?"yes":"no",ble_scan->passed()?"yes":"no");
    if(network.get())network->report(fixture.label);
    if(wifi_rx) {
        machine.set_wifi_air(0);
        printf("[wifi-rx] %s: tx=%llu rx=%llu selected=%s tx_baseline=%llu after_us=%llu injected=%s received=%s recycled=%s continued=%s probe_response=%s\n",
            fixture.label,(unsigned long long)machine.wifi_transmissions(),(unsigned long long)machine.wifi_receptions(),
            wifi.selected()?"yes":"no",(unsigned long long)wifi.tx_baseline(),(unsigned long long)wifi.after_us(),
            wifi.injected()?"yes":"no",wifi.received()?"yes":"no",wifi.recycled()?"yes":"no",wifi.continued()?"yes":"no",
            wifi.probe_expected()?(wifi.probe_replied()?"yes":"no"):"n/a");
    }
    const double seconds=mono_time()-started;
    if(observer)observer->print_reads();
    printf("[%s] %s (%s): boot=%s app=%s button=%s instructions=%llu ROM=%llu resets=%u core=%u PC=%08x us=%llu uart=%u wall=%.3fs MIPS=%.3f\n",
        passed ? "PASS" : "FAIL", fixture.label, bootloader ? "bootloader" : "application",
        acceptance.boot_seen() ? "yes" : "no", acceptance.app_seen() ? "yes" : "no",
        fixture.button_pin<0 ? "n/a" : (button.complete()?"yes":"no"),
        (unsigned long long)machine.instructions(), (unsigned long long)machine.rom_calls(),
        machine.reset_count(),machine.active_core(),machine.cpu(machine.active_core()).pc(),
        (unsigned long long)machine.elapsed_us(),(unsigned)machine.uart().size(),seconds,
        seconds>0?machine.instructions()/seconds/1000000.0:0);
    if (!passed) {
        if(wifi_rx && !wifi.first_frame().empty())
            printf("  Wi-Fi first TX (%u bytes): %s\n",(unsigned)wifi.first_frame().size(),
                hexstr(wifi.first_frame()).c_str());
        if(wifi_rx && !wifi.first_probe_frame().empty() && wifi.first_probe_frame()!=wifi.first_frame())
            printf("  Wi-Fi first probe/beacon (%u bytes): %s\n",(unsigned)wifi.first_probe_frame().size(),
                hexstr(wifi.first_probe_frame()).c_str());
        if(wifi_rx && wifi.injected()) {
            printf("  Wi-Fi RX timeline: injected_us=%llu received_us=%llu recycled_us=%llu\n",
                (unsigned long long)wifi.injected_us(),(unsigned long long)wifi.received_us(),
                (unsigned long long)wifi.recycled_us());
            printf("  Wi-Fi injected frame (%u bytes): %s\n",(unsigned)wifi.injected_frame().size(),
                hexstr(wifi.injected_frame()).c_str());
            const std::vector<EspWifiRxAcceptance::TxObservation> &frames=wifi.post_injection_tx();
            for(unsigned i=0;i<frames.size();++i) {
                const EspWifiRxAcceptance::TxObservation &frame=frames[i];
                printf("  Wi-Fi TX after injection #%u: us=%llu queue=%u rate=%u bytes=%u%s %s\n",
                    i+1,(unsigned long long)frame.microseconds,frame.queue,frame.rate,frame.length,
                    frame.length>frame.bytes.size()?" (first256)":"",hexstr(frame.bytes).c_str());
            }
        }
        if(fixture.button_pin>=0)print_gpio_state(machine,fixture,"failure");
        for(unsigned core=0;core<machine.core_count();++core)print_core_state(machine,core);
        if(fixture.chip==esp::CHIP_ESP32) {
            const u32 addresses[]={0x3ff71030,0x3ff71034,0x3ff71038,0x3ff7100c,
                0x3ff71010,0x3ff710b4,0x3ff710b8};
            const char *names[]={"sleep","duration","elapsed","mask","pending","timer1","timer2"};
            printf("  Bluetooth:");
            for(unsigned i=0;i<sizeof(addresses)/sizeof(addresses[0]);++i) {
                u32 value=0;
                if(machine.read(addresses[i],4,value,false))printf(" %s=%08x",names[i],value);
            }
            printf("\n");
        }
        if (!machine.uart().empty()) printf("  UART output: %s\n", machine.uart().c_str());
        if (!failure_diagnostic.empty()) printf("  %s\n", failure_diagnostic.c_str());
        else printf("  %s (result=%d, opcode=%06x)\n",
            error.empty() ? "Required runtime milestone was not reached" : error.c_str(),
            (int)result, machine.cpu(machine.active_core()).last_instruction());
        if (trace) {
            const u64 last=steps<budget?steps:budget-1;
            u64 first = last < 255 ? 0 : last - 255;
            for (u64 i = first; i <= last; ++i) {
                for(unsigned core=0;core<machine.core_count();++core) {
                    const TraceSample &s=history[core][i%256];
                    printf("  PC[%llu] core%u=%08x a0=%08x a1=%08x a4=%08x PS=%08x WB=%u WS=%08x\n",
                        (unsigned long long)i,core,s.pc,s.a0,s.a1,s.a4,s.ps,s.windowbase,s.windowstart);
                }
            }
        }
    }
    fflush(stdout);
    return passed;
}
}

int main(int argc, char **argv)
{
    std::string root = env_get("ESP_FLASH_DUMPS"), filter;
    std::string firmware,app_marker,boot_marker,command,digest,wifi_passphrase;
    StrList adc_inputs;
    esp::Chip chip=esp::CHIP_UNKNOWN;
    long long psram_mb=0,button_pin=-1,relay_pin=-1;
    /* Tuya board drivers initialize after the SDK banner; allow time for
     * real button/relay interaction. ESP32 also runs at a higher clock. */
    u64 steps = 800000000;
    u64 button_delay_us=~u64(0); /* use the fixture's firmware readiness gate */
    double timeout=600;
    bool bootloader = true, trace = false,progress=false,list=false,wifi_rx=false,wifi_probe_reply=false,wifi_network=false,ble_advertising=false,ble_scanning=false,ble_active_scanning=false,gpio_reads=false,rom_hle=false;
    for (int i = 1; i < argc; ++i) {
        std::string argument = argv[i];
        if (argument == "--app") bootloader = false;
        else if (argument == "--trace") trace = true;
        else if (argument == "--progress") progress = true;
        else if (argument == "--list") list = true;
        else if (argument == "--wifi-rx") wifi_rx = true;
        else if (argument == "--wifi-probe-reply") wifi_rx = wifi_probe_reply = true;
        else if (argument == "--wifi-network") wifi_network = true;
        else if (argument == "--ble-advertising") ble_advertising = true;
        else if (argument == "--ble-scanning") ble_scanning = true;
        else if (argument == "--ble-active-scanning") ble_scanning = ble_active_scanning = true;
        else if (argument == "--wifi-passphrase" && i+1<argc) wifi_passphrase=argv[++i];
        else if (argument == "--gpio-reads") gpio_reads = true;
        else if (argument == "--rom-hle") rom_hle = true;
        else if (argument == "--adc" && i+1<argc) adc_inputs.push_back(argv[++i]);
        else if (argument == "--button-delay-ms" && i+1<argc) {
            long long delay;
            if(!parse_int(argv[++i],10,delay) || delay<0 || u64(delay)>~u64(0)/1000) {
                fprintf(stderr,"--button-delay-ms requires nonnegative milliseconds\n");return 2;
            }
            button_delay_us=u64(delay)*1000;
        }
        else if (argument == "--filter" && i + 1 < argc) filter = argv[++i];
        else if (argument == "--firmware" && i + 1 < argc) firmware = argv[++i];
        else if (argument == "--app-marker" && i + 1 < argc) app_marker = argv[++i];
        else if (argument == "--boot-marker" && i + 1 < argc) boot_marker = argv[++i];
        else if (argument == "--command" && i + 1 < argc) command = std::string(argv[++i])+"\r\n";
        else if (argument == "--sha256" && i + 1 < argc) digest = argv[++i];
        else if (argument == "--chip" && i + 1 < argc) {
            std::string name=argv[++i];
            if(name=="ESP8266" || name=="esp8266")chip=esp::CHIP_ESP8266;
            else if(name=="ESP32" || name=="esp32")chip=esp::CHIP_ESP32;
            else if(name=="ESP32-S3" || name=="ESP32S3" || name=="esp32-s3" || name=="esp32s3")chip=esp::CHIP_ESP32S3;
            else {fprintf(stderr,"--chip requires ESP8266, ESP32 or ESP32-S3\n");return 2;}
        }
        else if ((argument == "--psram-mb" || argument == "--button-pin" || argument == "--relay-pin") && i + 1 < argc) {
            long long value;
            if(!parse_int(argv[++i],10,value) || value<0 || value>48) {
                fprintf(stderr,"%s requires a valid nonnegative value\n",argument.c_str());return 2;
            }
            if(argument=="--psram-mb")psram_mb=value;
            else if(argument=="--button-pin")button_pin=value;
            else relay_pin=value;
        }
        else if (argument == "--timeout" && i + 1 < argc) {
            long long n;
            if(!parse_int(argv[++i],10,n) || n<=0) {
                fprintf(stderr,"--timeout requires a positive number of seconds\n");return 2;
            }
            timeout=(double)n;
        }
        else if (argument == "--steps" && i + 1 < argc) {
            long long n;
            if (!parse_int(argv[++i], 0, n) || n <= 0) {
                fprintf(stderr, "--steps requires a positive instruction budget\n"); return 2;
            }
            steps = (u64)n;
        } else if (!argument.empty() && argument[0] != '-' && root.empty()) root = argument;
        else {
            fprintf(stderr, "Usage: esp_firmware [FlashDumps-root] [--app] [--filter text] [--steps N] [--timeout seconds] [--progress] [--trace] [--list] [--wifi-rx | --wifi-probe-reply | --wifi-network] [--wifi-passphrase text] [--ble-advertising | --ble-scanning | --ble-active-scanning] [--gpio-reads] [--rom-hle]\n"
                "       esp_firmware --firmware path --chip ESP32|ESP32S3|ESP8266 --app-marker text [--app | --boot-marker text]\n"
                "         [--command text] [--sha256 hex] [--psram-mb N] [--button-pin N --relay-pin N] [--button-delay-ms N] [--adc pin:value[mV]]\n");
            return 2;
        }
    }
    if(ble_advertising && ble_scanning) {
        fprintf(stderr,"Run BLE advertising and scanning acceptance separately.\n");return 2;
    }
    if(!wifi_passphrase.empty() && !wifi_network) {
        fprintf(stderr,"--wifi-passphrase requires --wifi-network.\n");return 2;
    }
    if(wifi_network && wifi_rx) {
        fprintf(stderr,"--wifi-network uses its own station; run --wifi-rx or --wifi-probe-reply separately.\n");return 2;
    }
    if(!firmware.empty()) {
        if(list || !filter.empty() || chip==esp::CHIP_UNKNOWN || app_marker.empty() ||
           (bootloader && boot_marker.empty()) || (button_pin<0)!=(relay_pin<0) ||
           (button_pin>=0 && button_pin==relay_pin)) {
            fprintf(stderr,"Custom firmware requires --chip, --app-marker and either --app or --boot-marker; supply both distinct GPIO pins if used.\n");
            return 2;
        }
        if(!digest.empty()) {
            if(digest.size()!=64 || digest.find_first_not_of("0123456789abcdef")!=std::string::npos) {
                fprintf(stderr,"--sha256 requires 64 lowercase hexadecimal digits\n");return 2;
            }
        }
        EspFixture custom={firmware.c_str(),chip,firmware.c_str(),digest.c_str(),app_marker.c_str(),
            boot_marker.c_str(),command.c_str(),0,0,0,0,0,(unsigned)psram_mb,(int)button_pin,(int)relay_pin,false,0,""};
        return run_fixture("",custom,steps,timeout,bootloader,trace,progress,wifi_rx,wifi_probe_reply,wifi_network,ble_advertising,ble_scanning,ble_active_scanning,button_delay_us,gpio_reads,rom_hle,adc_inputs,wifi_passphrase)?0:1;
    }
    if(chip!=esp::CHIP_UNKNOWN || !app_marker.empty() || !boot_marker.empty() || !command.empty() ||
       !digest.empty() || psram_mb || button_pin>=0 || relay_pin>=0) {
        fprintf(stderr,"Custom image options require --firmware.\n");return 2;
    }
    if (root.empty()) root = "../FlashDumps";
    unsigned ran = 0, failed = 0;
    for (unsigned i = 0; i < ESP_FIXTURE_COUNT; ++i) {
        if (!filter.empty() && !contains(ESP_FIXTURES[i].label, filter)) continue;
        ++ran;
        if(list) {
            printf("%s | %s | %s | %s\n",ESP_FIXTURES[i].label,esp::chip_name(ESP_FIXTURES[i].chip),
                ESP_FIXTURES[i].sha256,ESP_FIXTURES[i].relative_path);
            continue;
        }
        if (!run_fixture(root, ESP_FIXTURES[i], steps, timeout, bootloader, trace,progress,wifi_rx,wifi_probe_reply,wifi_network,ble_advertising,ble_scanning,ble_active_scanning,button_delay_us,gpio_reads,rom_hle,adc_inputs,wifi_passphrase)) ++failed;
    }
    if(list)printf("%u firmware fixtures listed.\n",ran);
    else printf("%u real-firmware tests, %u failed.\n", ran, failed);
    return !ran || failed ? 1 : 0;
}
