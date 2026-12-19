#include "esp/esp_machine.h"
#include "esp/esp_rom.h"
#include "esp8266/esp8266_interrupts.h"
#include "esp8266/esp8266_watchdog.h"
#include "esp8266/esp8266_mac_timers.h"
#include "esp8266/esp8266_wdev.h"

bool EspMachine::esp8266_timer_read(u32 address,u32 &value)
{
    if(esp8266_watchdog::handles(address)) {
        esp8266_timer_check_ticks_=0;
        if(!update_esp8266_timers())return false;
        return esp8266_watchdog::read(registers_,address,esp32_apb_ticks(),value);
    }
    return frc_timers_.read(address,esp32_apb_ticks(),value);
}

bool EspMachine::esp8266_timer_write(u32 address,u32 value)
{
    esp8266_timer_check_ticks_=0;
    if(esp8266_watchdog::handles(address)) {
        if(!update_esp8266_timers())return false;
        const bool ok=esp8266_watchdog::write(registers_,address,value,esp32_apb_ticks());
        esp8266_timer_check_ticks_=0;
        return ok;
    }
    if(address==0x3ff00000 || address==0x3ff00004) {
        if(address==0x3ff00000 && (register_value(address)&31)==1 && (value&31)!=1)cpu_.set_irq(14,false);
        registers_[address]=value;
        frc_timers_.set_routing(register_value(0x3ff00004),register_value(0x3ff00000),esp32_apb_ticks());
        esp8266_interrupts::update_mac(registers_,cpu_);
        return true;
    }
    return frc_timers_.write(address,esp32_apb_ticks(),value);
}

bool EspMachine::update_esp8266_timers()
{
    if(chip_!=esp::CHIP_ESP8266)return true;
    const u64 now=esp32_apb_ticks();frc_timers_.advance(now);
    if(hspi_.advance_if_due(now))update_hspi_interrupt();
    if(now<esp8266_timer_check_ticks_)return true;
    esp8266_mac_timers::advance(registers_,now);
    wifi_dma_.advance(registers_,now);
    if(!wifi_dma_.receive_error().empty()) {
        diagnostic_=wifi_dma_.receive_error();return false;
    }
    esp8266_interrupts::update_mac(registers_,cpu_);
    const unsigned events=esp8266_watchdog::advance(registers_,now);
    if((events&esp8266_watchdog::INTERRUPT) && (register_value(0x3ff00004)&1))cpu_.set_irq(8);
    if(events&esp8266_watchdog::RESET)request_reset(RESET_DIGITAL,1,4);
    u64 delta,best=~u64(0);
    if(wifi_dma_.next_event_ticks(now,delta) && delta<best)best=delta;
    if(esp8266_mac_timers::next_event_ticks(registers_,now,delta) && delta<best)best=delta;
    if(esp8266_watchdog::next_event_ticks(registers_,now,delta) && delta<best)best=delta;
    esp8266_timer_check_ticks_=best==~u64(0)?~u64(0):now+best;
    return true;
}

bool EspMachine::cycles_to_esp8266_timer(u64 &cycles) const
{
    if(chip_!=esp::CHIP_ESP8266)return false;
    u64 ticks,candidate;bool found=frc_timers_.next_event_ticks(ticks);
    if(hspi_.next_event(esp32_apb_ticks(),candidate) && (!found || candidate<ticks)) {
        ticks=candidate;found=true;
    }
    if(wifi_dma_.next_event_ticks(esp32_apb_ticks(),candidate) && (!found || candidate<ticks)) {
        ticks=candidate;found=true;
    }
    if(esp8266_mac_timers::next_event_ticks(registers_,esp32_apb_ticks(),candidate) && (!found || candidate<ticks)) {
        ticks=candidate;found=true;
    }
    if(esp8266_watchdog::next_event_ticks(registers_,esp32_apb_ticks(),candidate) && (!found || candidate<ticks)) {
        ticks=candidate;found=true;
    }
    return found && cycles_for_apb_ticks(ticks,cycles);
}

/* Both LX6 cores share one bus and one deterministic clock. Instructions
 * interleave at instruction boundaries, so atomic instructions stay atomic
 * and both CCOUNTs keep ticking while either core executes or waits. */
bool EspMachine::core_clocked(unsigned core) const
{
    return !core || (core==1 && app_clocked_);
}

void EspMachine::update_core_controls_now()
{
    core_controls_dirty_=false;
    if(chip_==esp::CHIP_ESP32S3) {
        std::map<u32,u32>::const_iterator ctrl_it=registers_.find(0x600c0000u);
        const u32 ctrl0=ctrl_it==registers_.end()?4u:ctrl_it->second;
        const bool asserted=(ctrl0&4u)!=0;
        if(asserted && !app_reset_) {
            retired_cpu_instructions_+=cpu1_.instructions();
            cpu1_.reset(0x40000400u);
            u32 cause=registers_.count(0x60008038u)?registers_[0x60008038u]:0x3041u;
            registers_[0x60008038u]=(cause&~(63u<<6))|(14u<<6);
            ++reset_count_;
        }
        app_reset_=asserted;
        app_clocked_=!app_reset_ && ((ctrl0&2u)!=0);
        available_cores_=0;
        const u32 stall_low=registers_.count(0x60008000u)?registers_[0x60008000u]:0x1c00a000u;
        const u32 stall_high=register_value(0x600080bcu);
        for(unsigned core=0;core<2;++core) {
            if(!core_clocked(core) || (core && (ctrl0&1u)))continue;
            const unsigned c0=core?0:2,c1=core?20:26;
            const unsigned stall=((stall_low>>c0)&3u)|(((stall_high>>c1)&63u)<<2);
            if(stall!=0x86u)available_cores_|=1u<<core;
        }
        s3_interrupts_.attach_cpu(0,core_available(0)?&cpu_:0);
        s3_interrupts_.attach_cpu(1,core_available(1)?&cpu1_:0);
        return;
    }
    std::map<u32,u32>::const_iterator reset=registers_.find(0x3ff0002c);
    const bool asserted=reset==registers_.end() || (reset->second&1);
    if(asserted && !app_reset_) {
        retired_cpu_instructions_+=cpu1_.instructions();
        cpu1_.reset(0x40000400);
        u32 cause=registers_.count(0x3ff48034)?registers_[0x3ff48034]:0x41;
        registers_[0x3ff48034]=(cause&~(63u<<6))|(14u<<6);
        ++reset_count_;
    }
    app_reset_=asserted;
    app_clocked_=!app_reset_ && (register_value(0x3ff00030)&1);
    available_cores_=0;
    const u32 stall_low=register_value(0x3ff48000),stall_high=register_value(0x3ff480ac);
    for(unsigned core=0;core<2;++core) {
        if(!core_clocked(core) || (core && (register_value(0x3ff00034)&1)))continue;
        const unsigned c0=core?0:2,c1=core?20:26;
        const unsigned stall=((stall_low>>c0)&3)|(((stall_high>>c1)&63)<<2);
        if(stall!=0x86)available_cores_|=1u<<core;
    }
    interrupts_.attach_cpu(0,core_available(0)?&cpu_:0);
    interrupts_.attach_cpu(1,core_available(1)?&cpu1_:0);
}

bool EspMachine::core_available(unsigned core) const
{
    return core<core_count() && (available_cores_&(1u<<core));
}

bool EspMachine::core_runnable(unsigned core)
{
    if(!core_available(core)) return false;
    if(chip_==esp::CHIP_ESP32 || chip_==esp::CHIP_ESP32S3) {
        /* A ROM-less APP reset service waits for the same boot-address word
         * as ROM main(). A supplied mask ROM executes its own polling loop. */
        const u32 boot_reg=chip_==esp::CHIP_ESP32S3?0x600c0004u:0x3ff00038u;
        if(core && cpu1_.pc()==0x40000400 && !register_value(boot_reg)) {
            Region *reset=region(0x40000400,3);
            if(!reset || !reset->executable || reset->writable) return false;
        }
    }
    cpu(core).service_interrupts();
    return !cpu(core).waiting();
}

bool EspMachine::select_runnable_core()
{
    /* Runs once per instruction. next_core_ is already below the core count (step() keeps it so),
     * which spares the division; the modulo stays for any other value. */
    const unsigned n=core_count();
    unsigned core=next_core_<n?next_core_:next_core_%n;
    for(unsigned i=0;i<n;++i) {
        if(core_runnable(core)) { active_core_=core;return true; }
        if(++core==n) core=0;
    }
    return false;
}

void EspMachine::advance_clocked_cores(u64 cycles,int except_core)
{
    for(unsigned core=0;core<core_count();++core) {
        if((int)core==except_core || !core_clocked(core)) continue;
        /* Full counter turns latch all compares once. Subsequent turns do
         * not change their sticky state, and need no host-side loop. */
        if(cycles>0xffffffffull) {
            cpu(core).advance_cycles(0xffffffffu);cpu(core).advance_cycles(1);
        }
        cpu(core).advance_cycles((u32)cycles);
    }
}

bool EspMachine::pro_rom_bootstrap()
{
    const bool s3=chip_==esp::CHIP_ESP32S3;
    if((chip_!=esp::CHIP_ESP32 && !s3) || active_core_!=0 || cpu_.pc()!=0x40000400 || !has_loaded_image_) return false;
    if(s3)invalidate_esp32s3_mmu();
    esp::Image image=loaded_image_;
    const bool bootloader=loaded_bootloader_;
    esp::FlashImage parsed;
    if(esp::parse_flash(flash_,chip_,parsed)) {
        const int idx=bootloader?parsed.boot_index:parsed.app_index;
        if(idx>=0 && (size_t)idx<parsed.images.size())image=parsed.images[idx];
    }
    for(size_t i=regions_.size();i>0;--i)
        if(regions_[i-1].flash_mapped)regions_.erase(regions_.begin()+(i-1));
    region_hint_=~size_t(0);
    for(size_t i=0;i<image.segments.size();++i) {
        std::string err;
        if(!load_segment(image.segments[i],&err)) {
            diagnostic_=err.empty()?std::string("ESP reset reload failed"):err;
            return false;
        }
    }
    if(!bootloader) {
        for(size_t i=0;i<image.segments.size();++i) {
            const esp::Segment &s=image.segments[i];
            if(!s.mapped || s.data.empty())continue;
            const u64 end=u64(s.address)+s.data.size();
            const u32 first=s.address&~0xffffu;
            if(s3) {
                for(u64 address=first;address<end;address+=0x10000) {
                    const unsigned entry=unsigned((address&0x01ffffffu)>>16);
                    registers_[0x600c5000u+entry*4u]=u32((s.file_offset>>16)+((address-first)>>16));
                }
                registers_[0x600c4000u]=1u;
                registers_[0x600c4060u]=1u;
            } else {
                const bool drom=s.address>=0x3f400000 && s.address<0x3f800000;
                for(u64 address=first;address<end;address+=0x10000) {
                    const unsigned entry=drom?unsigned((address-0x3f400000)>>16):
                        64+unsigned((address-0x40000000)>>16);
                    const u32 physical=u32((s.file_offset>>16)+((address-first)>>16));
                    registers_[0x3ff10000+entry*4]=physical;
                    registers_[0x3ff12000+entry*4]=physical;
                }
                registers_[0x3ff00040]|=8;
                registers_[0x3ff00058]|=0x28;
            }
        }
    }
    const u32 sp=s3?(!bootloader?0x3fceb500u:0x3fceb710u):(!bootloader?0x3ffe3d00u:0x3ffe3f20u);
    cpu_.set_reg(1,sp);
    cpu_.set_special(XT_SR_PS,0x00060020u);
    cpu_.set_reg(8,s3?0x80000500u:0x80000740u);
    write(sp-12,4,sp+64);
    if(s3) {
        write(0x3fcef758u,4,cpu_mhz_);
    } else {
        write(0x3ffe01e0,4,cpu_mhz_);
        write(0x3ffe01e4,4,cpu_mhz_);
    }
    initialize_flash_descriptor();
    cpu_.set_pc(image.entry_point);
    ++rom_calls_;
    return true;
}

bool EspMachine::app_rom_bootstrap()
{
    const bool s3=chip_==esp::CHIP_ESP32S3;
    if((chip_!=esp::CHIP_ESP32 && !s3) || active_core_!=1 || cpu1_.pc()!=0x40000400) return false;
    const u32 boot=register_value(s3?0x600c0004u:0x3ff00038u);
    if(!boot) return false;
    /* ROM's fast-boot path is CALLX0; the normal path prepares a windowed
     * call after initializing its stack. The supplied entry still executes
     * all application initialization and inter-core synchronization. */
    if(boot&0x80000000u) {
        cpu1_.set_reg(0,0x40000471);
        cpu1_.set_pc(boot&0x7fffffffu);
    } else {
        const u32 stack=s3?0x3fced710u:esp_rom::private_ram(0x3ffe3eb0,1);
        cpu1_.set_reg(1,stack);
        cpu1_.set_special(XT_SR_PS,0x60020);
        cpu1_.set_reg(8,s3?0x80000500u:0x80007c18u);
        write(stack-12,4,stack+112);
        cpu1_.set_pc(boot);
    }
    ++rom_calls_;
    return true;
}

XtensaResult EspMachine::idle_until_event()
{
    /* A masked periodic peripheral or external radio may keep scheduling
     * events indefinitely. Yield without retiring a guest instruction so
     * the backend can process pause, stop and host input between batches. */
    for (unsigned events=0;events<128;++events) {
        advance_clocked_devices();
        if(!update_esp32_rtc() || !update_esp32s3_rtc()) return XTENSA_EXCEPTION;
        if(apply_pending_reset())return XTENSA_OK;
        update_esp32_interrupts();
        update_esp32s3_interrupts();
        if(stopped_!=XTENSA_OK && stopped_!=XTENSA_WAIT)return stopped_;
        if(!update_esp8266_timers())return XTENSA_MEMORY_FAULT;
        advance_uart_interrupts();
        if(apply_pending_reset())return XTENSA_OK;
        if(select_runnable_core()) return XTENSA_OK;
        bool found=false;u64 cycles=0,candidate;
        for(unsigned core=0;core<core_count();++core) {
            u32 delta;
            if(core_available(core) && cpu(core).cycles_to_next_timer(delta) && (!found || delta<cycles)) {
                cycles=delta;found=true;
            }
        }
        if(cycles_to_esp32_interrupt(candidate) && (!found || candidate<cycles)) {cycles=candidate;found=true;}
        if(cycles_to_esp32s3_interrupt(candidate) && (!found || candidate<cycles)) {cycles=candidate;found=true;}
        if(cycles_to_esp8266_timer(candidate) && (!found || candidate<cycles)) {cycles=candidate;found=true;}
        if(cycles_to_esp32_rtc(candidate) && (!found || candidate<cycles)) {cycles=candidate;found=true;}
        if(cycles_to_esp32s3_rtc(candidate) && (!found || candidate<cycles)) {cycles=candidate;found=true;}
        if(cycles_to_uart_interrupt(candidate) && (!found || candidate<cycles)) {cycles=candidate;found=true;}
        if(cycles_to_clocked_device(candidate) && (!found || candidate<cycles)) {cycles=candidate;found=true;}
        if(!found) return XTENSA_WAIT;
        clock_skipped_cycles_+=cycles;
        s3_gate_cycles_=0;
        advance_clocked_cores(cycles);
    }
    return XTENSA_OK;
}

XtensaResult EspMachine::step_core()
{
    XtensaCpu &current=active_cpu();
    XtensaResult result;
    const u32 pc=current.pc();
    if(!hooks_.empty() && (hook_filter_[(pc>>2)&31]&(1u<<((pc>>7)&31))) && vhci_hook(pc,result))
        return result;
    const u32 rom_end=chip_==esp::CHIP_ESP32?0x40070000u:(chip_==esp::CHIP_ESP32S3?0x40060000u:0x40010000u);
    if(pc>=0x40000000u && pc<rom_end) {
        const bool ram_boot=chip_==esp::CHIP_ESP32 && pc<0x40008000 &&
            (register_value(0x3ff00000+active_core_*4)&1);
        Region *code=region(ram_boot?0x400b0000+(pc-0x40000000):pc,1);
        bool mapped_rom=code && code->executable && !code->flash_mapped && !code->writable;
        if(!ram_boot && !mapped_rom && (pro_rom_bootstrap() || app_rom_bootstrap())) return XTENSA_OK;
        if(!ram_boot && (!mapped_rom || rom_hle_) && rom_service(pc,result)) return result;
        if(!ram_boot && !mapped_rom) {
            diagnostic_=strf("unsupported %s ROM service at 0x%08x",esp::chip_name(chip_),pc);
            return XTENSA_EXCEPTION;
        }
    }
    result=current.step();
    if(result==XTENSA_EXCEPTION) {
        const bool remap=chip_==esp::CHIP_ESP32 && (register_value(0x3ff00000+active_core_*4)&1);
        const bool windowed=chip_==esp::CHIP_ESP32 || chip_==esp::CHIP_ESP32S3;
        const u32 ps=current.special(XT_SR_PS);
        const u32 offset=(ps&16)?(windowed?0x3c0:0x70):
            (ps&32)?(windowed?0x340:0x50):(windowed?0x300:0x30);
        const u32 vector=current.special(XT_SR_VECBASE)+offset;
        const u32 physical=remap && vector>=0x40000000 && vector<0x40008000?
            0x400b0000+(vector-0x40000000):vector;
        Region *handler=remap && vector>=0x400b0000 && vector<0x400b8000?0:region(physical,3);
        if(handler && handler->executable) {
            size_t start=physical-handler->base;
            if(handler->bytes[start] || handler->bytes[start+1] || handler->bytes[start+2]) {
                current.enter_exception(current.special(XT_SR_EXCCAUSE));result=XTENSA_OK;
            }
        }
    }
    if(result!=XTENSA_OK && result!=XTENSA_WAIT && diagnostic_.empty())
        diagnostic_=strf("Xtensa core %u stopped with status %d at 0x%08x, instruction 0x%06x",
            active_core_,(int)result,pc,current.last_instruction());
    return result;
}

XtensaResult EspMachine::step()
{
    if(apply_pending_reset())return XTENSA_OK;
    if(stopped_!=XTENSA_OK && stopped_!=XTENSA_WAIT) return stopped_;
    if(chip_!=esp::CHIP_ESP32S3 || elapsed_cycles()>=s3_gate_cycles_) {
        advance_clocked_devices();
        update_core_controls();
        if(!update_esp32_rtc() || !update_esp32s3_rtc()) return stopped_=XTENSA_EXCEPTION;
        if(apply_pending_reset())return XTENSA_OK;
        update_esp32_interrupts();
        update_esp32s3_interrupts();
        if(stopped_!=XTENSA_OK && stopped_!=XTENSA_WAIT)return stopped_;
        if(!update_esp8266_timers())return stopped_=XTENSA_MEMORY_FAULT;
        advance_uart_interrupts();
        if(apply_pending_reset())return XTENSA_OK;
        if(chip_==esp::CHIP_ESP32S3)close_esp32s3_gate();
    } else update_core_controls();
    if(!select_runnable_core()) {
        const unsigned previous_resets=reset_count_;
        const XtensaResult idle=idle_until_event();
        if(idle!=XTENSA_OK) return stopped_=idle;
        if(reset_count_!=previous_resets)return XTENSA_OK;
        if(!select_runnable_core())return stopped_=XTENSA_OK;
    }
    const u64 before=active_cpu().instructions();
    XtensaResult result=step_core();
    if(stopped_!=XTENSA_OK && stopped_!=XTENSA_WAIT)return stopped_;
    {
        const u64 cycles=(active_cpu().instructions()-before)*insn_cycles_;
        /* Two cores: the other core is advance_clocked_cores' only pass that is not skipped, and an
         * instruction's cycles never fill a counter turn - so that pass alone, without the call. */
        if(core_count()==2 && active_core_<2 && cycles<=0xffffffffull) {
            const unsigned other=1u-active_core_;
            if(core_clocked(other)) cpu(other).advance_cycles((u32)cycles);
        } else advance_clocked_cores(cycles,(int)active_core_);
    }
    if(apply_pending_reset())return XTENSA_OK;
    {
        /* (active_core_+1) % core_count() without a division for every instruction. */
        const unsigned n=core_count(),following=active_core_+1;
        next_core_=following<n?following:(following==n?0:following%n);
    }
    if(result==XTENSA_WAIT) result=idle_until_event();
    return stopped_=result;
}
