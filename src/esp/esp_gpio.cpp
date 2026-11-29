#include "esp/esp_machine.h"
#include "esp/esp_gpio.h"
#include "esp32/esp32_rtc_io.h"

/* GPIO register semantics shared by both chips. ESP32 INT_ENA selects
 * per-core normal/NMI source levels before the interrupt matrix. Edge status
 * latches until W1TC; an active level immediately reasserts after W1TC. */
namespace {
bool gpio_offset(esp::Chip chip,u32 offset) {
    if(offset&3)return false;
    if(chip==esp::CHIP_ESP8266)return offset<=0x68;
    if(chip==esp::CHIP_ESP32S3)return offset<=0x62c || offset==0x6fc;
    return (offset<=0x124 && offset!=0x5c) || (offset>=0x130 && offset<=0x5cc);
}
}

bool EspMachine::gpio_state(unsigned pin,bool &input,bool &output,bool &enabled,bool *pullup_out) const
{
    if(!esp_gpio::valid_pin(chip_,pin))return false;
    u32 output_address,enable_address,pad_address,pullup,opendrain;
    bool rtc_pull=false,has_rtc_pad=false,rtc_selected=false,held=false,held_output=false,held_enabled=false;
    unsigned bit=pin&31;
    if(chip_==esp::CHIP_ESP32S3) {
        output_address=pin<32?0x60004004u:0x60004010u;
        enable_address=pin<32?0x60004020u:0x6000402cu;
        pad_address=esp_gpio::mux_address(chip_,pin);pullup=0x100u;
        opendrain=register_value(0x60004074u+pin*4u)&4u;
    } else if(chip_==esp::CHIP_ESP32) {
        output_address=pin<32?0x3ff44004:0x3ff44010;
        enable_address=pin<32?0x3ff44020:0x3ff4402c;
        pad_address=esp_gpio::mux_address(chip_,pin);pullup=pin<34?0x100:0;
        opendrain=register_value(0x3ff44088+pin*4)&4;
        esp32_rtc_io::Pad rtc;
        if(esp32_rtc_io::pad(registers_,pin,rtc)) {
            has_rtc_pad=true;rtc_pull=rtc.pullup;
            if(rtc.selected) {
                rtc_selected=true;
                output_address=0x3ff48400;enable_address=0x3ff4840c;
                bit=rtc.channel+14;opendrain=register_value(0x3ff48428+rtc.channel*4)&4;
            }
            if(rtc.held) {
                held=true;held_output=rtc.output;held_enabled=rtc.enabled;opendrain=rtc.opendrain?4:0;
            }
        }
    } else if(pin==16) {
        output_address=0x60000768;enable_address=0x60000774;bit=0;
        pad_address=0x600007a0;pullup=0;opendrain=0;
    } else {
        output_address=0x60000300;enable_address=0x6000030c;
        pad_address=esp_gpio::mux_address(chip_,pin);pullup=0x80;
        opendrain=register_value(0x60000328+pin*4)&4;
    }
    output=(register_value(output_address)&(1u<<bit))!=0;
    enabled=(register_value(enable_address)&(1u<<bit))!=0 && !(chip_==esp::CHIP_ESP32 && pin>=34);
    if(chip_==esp::CHIP_ESP32S3) {
        const u32 matrix=register_value(0x60004554u+pin*4u);
        if(matrix&(1u<<9))output=!output;
        if(matrix&(1u<<11))enabled=!enabled;
    } else if(chip_==esp::CHIP_ESP32 && !rtc_selected) {
        const u32 matrix=register_value(0x3ff44530+pin*4);
        const unsigned signal=matrix&0x1ff;
        bool peripheral_level;
        if(signal>=71 && signal<=86 && ledc_.output(signal,esp32_apb_ticks(),elapsed_us(),peripheral_level)) {
            output=peripheral_level;
            if(!(matrix&(1u<<10)))enabled=true;
        }
        if(matrix&(1u<<9))output=!output;
        if(matrix&(1u<<11))enabled=!enabled;
        if(pin>=34)enabled=false;
    }
    if(held){output=held_output;enabled=held_enabled;}
    const bool pad_pullup=has_rtc_pad?rtc_pull:(register_value(pad_address)&pullup)!=0;
    if(pullup_out)*pullup_out=pad_pullup;
    std::map<unsigned,int>::const_iterator external=gpio_external_.find(pin);
    if(external!=gpio_external_.end())input=external->second!=0;
    else if(enabled && !(opendrain && output))input=output;
    else input=pad_pullup;
    return true;
}

std::string EspMachine::pwm_summary() const
{
    if(chip_!=esp::CHIP_ESP32)return std::string();
    const u64 apb=esp32_apb_ticks(),us=elapsed_us();
    const unsigned apb_hz=apb_frequency()*1000000u;
    StrList active;
    for(unsigned ch=0;ch<16;++ch) {
        double freq=0.0,duty=0.0;
        if(!ledc_.channel_info(ch,apb_hz,apb,us,freq,duty))continue;
        int routed_pin=-1;
        for(unsigned pin=0;pin<34;++pin) {
            if((register_value(0x3ff44530+pin*4)&0x1ff)==71+ch) {
                routed_pin=(int)pin;
                break;
            }
        }
        std::string label=routed_pin>=0?strf("ch%u(GPIO%d)",ch,routed_pin):strf("ch%u",ch);
        active.push_back(strf("%s %.0fHz %.1f%%",label.c_str(),freq,duty));
    }
    if(active.empty())return std::string();
    return "LEDC PWM: "+join(active,", ");
}

bool EspMachine::set_gpio_input(int pin,int level)
{
    bool input,output,enabled;
    if(pin<0 || level<-1 || level>1 || !gpio_state(pin,input,output,enabled))return false;
    update_gpio_interrupts();
    if(level<0)gpio_external_.erase(pin);else gpio_external_[pin]=level;
    update_gpio_interrupts();
    return true;
}

u32 EspMachine::gpio_interrupt_status(unsigned bank,unsigned enable_mask) const
{
    u32 status=0;
    if(chip_==esp::CHIP_ESP32S3) {
        const u32 raw=register_value(bank?0x60004050u:0x60004044u);
        for(unsigned bit=0;bit<(bank?17u:32u);++bit) {
            const unsigned pin=bank*32+bit;
            if((raw&(1u<<bit)) && ((register_value(0x60004074u+pin*4u)>>13)&enable_mask))status|=1u<<bit;
        }
        return status;
    }
    const u32 raw=register_value(bank?0x3ff44050:0x3ff44044);
    for(unsigned bit=0;bit<(bank?8u:32u);++bit) {
        const unsigned pin=bank*32+bit;
        if((raw&(1u<<bit)) && ((register_value(0x3ff44088+pin*4)>>13)&enable_mask))status|=1u<<bit;
    }
    return status;
}

void EspMachine::update_gpio_interrupts()
{
    const bool s3=chip_==esp::CHIP_ESP32S3;
    const bool esp32=chip_==esp::CHIP_ESP32;
    const u32 base=s3?0x60004000u:(esp32?0x3ff44000u:0x60000300u);
    u64 levels=0;
    const u64 previous_pwm_pins=gpio_pwm_pins_;
    gpio_pwm_pins_=0;gpio_pwm_next_apb_=gpio_pwm_next_us_=~u64(0);
    const u64 apb=esp32?esp32_apb_ticks():0,us=esp32?elapsed_us():0;
    for(unsigned pin=0;pin<(s3?49u:(esp32?40u:16u));++pin) {
        bool input,output,enabled;
        bool held=false,pullup=false,rtc_pad=false;
        if(!gpio_state(pin,input,output,enabled))continue;
        if(esp32) {
            esp32_rtc_io::Pad rtc;
            if(esp32_rtc_io::pad(registers_,pin,rtc)) {
                if(rtc.selected)continue;
                held=rtc.held;pullup=rtc.pullup;rtc_pad=true;
            }
        }
        const u64 bit=u64(1)<<pin;
        if(input)levels|=bit;
        const bool old=(gpio_levels_&bit)!=0;
        const unsigned type=(register_value(base+(s3?0x74u:(esp32?0x88u:0x28u))+pin*4)>>7)&7;
        const bool timed=(previous_pwm_pins&bit) &&
            (apb>=gpio_pwm_due_apb_[pin] || us>=gpio_pwm_due_us_[pin]);
        gpio_pwm_due_apb_[pin]=gpio_pwm_due_us_[pin]=~u64(0);
        const bool triggered=timed || (type==1 && !old && input) || (type==2 && old && !input) ||
            (type==3 && old!=input) || (type==4 && !input) || (type==5 && input);
        const u32 status_address=base+((esp32 || s3)?(pin<32?0x44u:0x50u):0x1cu);
        if(triggered)registers_[status_address]|=1u<<(pin&31);
        if(esp32 && type>=1 && type<=5 && enabled && !held && !(register_value(status_address)&(1u<<(pin&31))) &&
            gpio_external_.find(pin)==gpio_external_.end()) {
            u64 delta_apb,delta_us;
            const u32 matrix=register_value(0x3ff44530+pin*4);
            const unsigned signal=matrix&0x1ff;
            const bool open_drain=(register_value(0x3ff44088+pin*4)&4)!=0;
            if(!rtc_pad)pullup=(register_value(esp_gpio::mux_address(chip_,pin))&0x100)!=0;
            int target=type==3?-1:(type==1 || type==5?1:0);
            if(target>=0 && (matrix&(1u<<9)))target^=1;
            if((!open_drain || pullup) && ledc_.next_transition(signal,target,apb,us,delta_apb,delta_us)) {
                gpio_pwm_pins_|=bit;
                if(delta_apb!=~u64(0) && delta_apb<=~u64(0)-apb) {
                    gpio_pwm_due_apb_[pin]=apb+delta_apb;
                    if(apb+delta_apb<gpio_pwm_next_apb_)gpio_pwm_next_apb_=apb+delta_apb;
                }
                if(delta_us!=~u64(0) && delta_us<=~u64(0)-us) {
                    gpio_pwm_due_us_[pin]=us+delta_us;
                    if(us+delta_us<gpio_pwm_next_us_)gpio_pwm_next_us_=us+delta_us;
                }
            }
        }
    }
    gpio_levels_=levels;
    if(s3) {
        s3_interrupts_.set_source(16u,(gpio_interrupt_status(0,1u)|gpio_interrupt_status(1,1u))!=0);
        s3_interrupts_.set_source(17u,(gpio_interrupt_status(0,2u)|gpio_interrupt_status(1,2u))!=0);
    } else if(esp32) {
        for(unsigned core=0;core<2;++core) {
            const unsigned normal=core?1:4,nmi=core?2:8;
            interrupts_.set_core_source(core,22,(gpio_interrupt_status(0,normal)|gpio_interrupt_status(1,normal))!=0);
            interrupts_.set_core_source(core,23,(gpio_interrupt_status(0,nmi)|gpio_interrupt_status(1,nmi))!=0);
        }
    } else cpu_.set_irq(4,(register_value(base+0x1c)&0xffff)!=0);
}

bool EspMachine::gpio_mmio_read(u32 address,u32 &value)
{
    const bool s3=chip_==esp::CHIP_ESP32S3;
    const bool esp32=chip_==esp::CHIP_ESP32;
    const u32 base=s3?0x60004000u:(esp32?0x3ff44000u:0x60000300u),offset=address-base;
    if(!gpio_offset(chip_,offset))return false;
    update_gpio_interrupts();
    if(s3) {
        if(offset==0x38) { value=0x0008u;return true; }
        if(offset==0x3c || offset==0x40) { value=u32(gpio_levels_>>(offset==0x40?32:0));return true; }
        if(offset>=0x5c && offset<=0x70) {
            const unsigned slot=(offset-0x5cu)/4u;
            static const unsigned masks[]={1u,2u,4u};
            value=gpio_interrupt_status(slot/3u,masks[slot%3u]);return true;
        }
        if(offset==0x14c || offset==0x150) { value=register_value(base+(offset==0x150?0x50u:0x44u));return true; }
        if(offset>=0x554 && offset<=0x628 && registers_.find(address)==registers_.end()) { value=0x100u;return true; }
        if(offset==0x62c && registers_.find(address)==registers_.end()) { value=1u;return true; }
        if(offset==0x6fc && registers_.find(address)==registers_.end()) { value=0x01907040u;return true; }
        value=register_value(address);return true;
    }
    if(esp32 && offset==0x38) { value=0x13;return true; }
    if((esp32 && (offset==0x3c || offset==0x40)) || (!esp32 && offset==0x18)) {
        value=u32(gpio_levels_>>((esp32 && offset==0x40)?32:0));return true;
    }
    if(esp32 && offset>=0x60 && offset<=0x84) {
        const unsigned slot=(offset-0x60)/4;
        static const unsigned masks[]={1,2,4,8,16};
        value=gpio_interrupt_status(slot/5,masks[slot%5]);return true;
    }
    value=register_value(address);return true;
}

bool EspMachine::gpio_mmio_write(u32 address,u32 value)
{
    const bool s3=chip_==esp::CHIP_ESP32S3;
    const bool esp32=chip_==esp::CHIP_ESP32;
    const u32 base=s3?0x60004000u:(esp32?0x3ff44000u:0x60000300u),offset=address-base;
    if(!gpio_offset(chip_,offset))return false;
    if((s3 && (offset==0x38 || offset==0x3c || offset==0x40 || (offset>=0x5c && offset<=0x70) || offset==0x14c || offset==0x150)) ||
       (esp32 && (offset==0x38 || offset==0x3c || offset==0x40 || (offset>=0x60 && offset<=0x84))) ||
       (!esp32 && !s3 && offset==0x18))return false;
    update_gpio_interrupts();
    static const u32 roots8266[]={0,0xc,0x1c};
    static const u32 roots32[]={4,0x10,0x20,0x2c,0x44,0x50};
    const u32 *roots=(esp32 || s3)?roots32:roots8266;
    for(unsigned i=0;i<((esp32 || s3)?6u:3u);++i) {
        const u32 root=roots[i];
        if(offset>=root && offset<=root+8) {
            u32 mask=s3?(i&1?0x0001ffffu:0xfc3fffffu):(esp32?(i&1?0xffu:0x0eefffffu):0xffffu);
            if(esp32 && (i==2 || i==3))mask&=i==3?3u:~0u; // GPIO34..39 inputonly
            u32 next=offset==root?value:offset==root+4?register_value(base+root)|value:register_value(base+root)&~value;
            if(!esp32 && !s3 && root<=0xc) {
                const u32 selectors=root?0x003f0000:0xffff0000;
                next=(next&mask)|(offset==root?(value&selectors):(register_value(base+root)&selectors));
            } else next&=mask;
            registers_[base+root]=next;update_gpio_interrupts();return true;
        }
    }
    if(s3 && offset>=0x554 && offset<=0x628)value&=0xfffu;
    else if(s3 && offset>=0x154 && offset<=0x550)value&=0xffu;
    else if(s3 && offset>=0x74 && offset<=0x148)value&=0x3ffffu;
    else if(esp32 && offset>=0x130)value&=offset<0x530?0xff:0xfff;
    else if(esp32 && offset>=0x88)value&=0x3ffff;
    else if(!esp32 && !s3 && offset>=0x28 && offset<=0x64)value&=0x1f85;
    else if(!esp32 && !s3 && offset==0x68)value&=0x1ffff;
    registers_[address]=value;update_gpio_interrupts();return true;
}
