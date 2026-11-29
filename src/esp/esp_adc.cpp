#include "esp/esp_adc.h"
#include <stdlib.h>

namespace {
const u32 START_REG[]={0x3ff48854,0x3ff48894},STATUS_REG=0x3ff4883c;
const u32 START=1u<<17,DONE=1u<<16,FORCE=1u<<18,PAD_FORCE=1u<<31;
u32 get(const std::map<u32,u32> &r,u32 address,u32 reset=0)
{
    std::map<u32,u32>::const_iterator i=r.find(address);return i==r.end()?reset:i->second;
}
bool fail(std::string &error,const char *text) {error=text;return false;}
bool conversion_error(std::string &error,unsigned unit,const char *text)
{
    error=strf("ESP32 ADC%u %s",unit+1,text);return false;
}
const char *conversion_owner(const std::map<u32,u32> &regs,unsigned unit)
{
    const u32 ctrl=get(regs,unit?0x3ff48890:0x3ff48800,0x70902);
    if(!unit)return ctrl&(1u<<27)?"digital/DMA controller conversion is not implemented":0;
    if((ctrl&(1u<<27)) || ((ctrl&(1u<<28)) && !(get(regs,0x3ff66010,0x007f8240)&4)))
        return "conversion unavailable: owned by the Wi-Fi power detector";
    if(ctrl&(1u<<28))return "digital/DMA controller conversion is not implemented";
    if(get(regs,0x3ff4882c,15)&16)return "internal test source conversion is not implemented";
    return 0;
}
}

namespace esp {
int adc1_pin(unsigned channel)
{
    return adc_pin(1,channel);
}
int adc_pin(Chip chip,unsigned unit,unsigned channel)
{
    if(chip==CHIP_ESP32S3) {
        if(unit==1 && channel<10)return (int)(1+channel);
        if(unit==2 && channel<10)return (int)(11+channel);
        return -1;
    }
    static const int adc1[]={36,37,38,39,32,33,34,35};
    static const int adc2[]={4,0,2,15,13,12,14,27,25,26};
    return unit==1 && channel<8?adc1[channel]:unit==2 && channel<10?adc2[channel]:-1;
}
int adc_pin(unsigned unit,unsigned channel)
{
    return adc_pin(CHIP_ESP32,unit,channel);
}
int adc_input_key(Chip chip,unsigned unit,unsigned channel)
{
    return adc_pin(chip,unit,channel)<0?-1:(int)((unit-1)*16+channel);
}
int adc_input_key(unsigned unit,unsigned channel)
{
    return adc_input_key(CHIP_ESP32,unit,channel);
}

bool parse_adc_inputs(const StrList &specs,Chip chip,std::map<int,int> &raw,
                      std::map<int,int> &millivolts,std::string *error)
{
    raw.clear();millivolts.clear();
    const bool s3=chip==CHIP_ESP32S3;
    const bool esp32=chip==CHIP_ESP32 || s3;
    if(!esp32 && chip!=CHIP_ESP8266) {
        if(error)*error="ADC parser requires ESP32, ESP32-S3 or ESP8266";
        return false;
    }
    const unsigned adc1_count=s3?10u:8u;
    for(size_t i=0;i<specs.size();++i) {
        const std::string text=lower(strip(specs[i]));
        const size_t colon=text.find_first_of(":=");
        int channel=-1,value=0;bool voltage=false,valid=colon!=std::string::npos;
        if(valid) {
            std::string target=strip(text.substr(0,colon));
            const std::string rhs=strip(text.substr(colon+1));
            long long number;
            if(chip==CHIP_ESP8266 && (target=="tout" || target=="a0"))channel=0;
            else if(startswith(target,"gpio") || startswith(target,"p")) {
                const std::string pin=target.substr(startswith(target,"gpio")?4:1);
                if(esp32 && parse_int(pin,0,number))
                    for(unsigned unit=1;unit<=2;++unit)for(unsigned c=0;c<(unit==1?adc1_count:10u);++c)
                        if(number==adc_pin(chip,unit,c))channel=adc_input_key(chip,unit,c);
            } else if(startswith(target,"adc1_ch") || startswith(target,"adc2_ch")) {
                if(esp32 && parse_int(target.substr(7),0,number) && number>=0 && number<10)
                    channel=adc_input_key(chip,target[3]-'0',(unsigned)number);
            } else {
                if(startswith(target,"ch"))target=target.substr(2);
                else if(startswith(target,"adc"))target=target.substr(3);
                if(parse_int(target,0,number) && number>=0 && number<(int)(esp32?adc1_count:1u))channel=(int)number;
            }
            if(rhs.size() && rhs[rhs.size()-1]=='v') {
                const bool mv=rhs.size()>1 && rhs[rhs.size()-2]=='m';
                const std::string amount=rhs.substr(0,rhs.size()-(mv?2:1));
                char *end=0;const double numeric=strtod(amount.c_str(),&end)*(mv?1:1000);
                valid=end && end!=amount.c_str() && *end=='\0' && numeric>=0 && numeric<=(esp32?3300:1000);
                if(valid)value=(int)(numeric+0.5);
                voltage=true;
            } else {
                valid=parse_int(rhs,0,number) && number>=0 && number<=(esp32?4095:1023);
                if(valid)value=(int)number;
            }
            valid=valid && channel>=0;
        }
        if(!valid) {
            if(error)*error=s3?
                "Invalid ESP32-S3 --adc input; use ADC1 channel0..9, ADC2_CH0..9 or an ADC-capable GPIO, raw0..4095 or voltage0..3.3V":
                chip==CHIP_ESP32?
                "Invalid ESP32 --adc input; use ADC1 channel0..7, ADC2_CH0..9 or an ADC-capable GPIO, raw0..4095 or voltage0..3.3V":
                "Invalid ESP8266 --adc input; use channel0/A0/TOUT, raw0..1023 or voltage0..1V";
            return false;
        }
        (voltage?millivolts:raw)[channel]=value;
        (voltage?raw:millivolts).erase(channel);
    }
    return true;
}
}

void EspAdc::reset(bool clear_inputs)
{
    for(unsigned i=0;i<2;++i) {deadline_[i]=0;pending_[i]=0;}
    if(clear_inputs)for(unsigned i=0;i<26;++i) {
        inputs_[i].value=0;inputs_[i].configured=inputs_[i].voltage=false;
    }
}

bool EspAdc::set_input(esp::Chip chip,int channel,int value,bool voltage)
{
    const bool s3=chip==esp::CHIP_ESP32S3;
    const bool esp32=chip==esp::CHIP_ESP32 || s3;
    if(!esp32 && chip!=esp::CHIP_ESP8266)return false;
    const bool valid_channel=s3?
        ((channel>=0 && channel<10) || (channel>=16 && channel<26)):
        chip==esp::CHIP_ESP32?
        ((channel>=0 && channel<8) || (channel>=16 && channel<26)):channel==0;
    if(!valid_channel || value<0 ||
       value>(voltage?(esp32?3300:1000):(esp32?4095:1023)))return false;
    inputs_[channel].value=value;inputs_[channel].voltage=voltage;inputs_[channel].configured=true;
    return true;
}

unsigned EspAdc::tout() const
{
    return inputs_[0].voltage?(inputs_[0].value*1023+500)/1000:inputs_[0].value;
}

void EspAdc::synchronize(std::map<u32,u32> &regs,u64 now_us)
{
    for(unsigned unit=0;unit<2;++unit) {
        if(!deadline_[unit])continue;
        /* STOP/power-down or loss of RTC ownership cancels without DONE.
         * The classic chip has no hardware arbiter; SDK locks run in guest. */
        const bool abort=(get(regs,0x3ff4882c,15)&(1u<<(23-unit))) ||
            (get(regs,0x3ff4880c,0x20000a)&0xc0000)==0x80000 || conversion_owner(regs,unit);
        if(abort || now_us>=deadline_[unit]) {
            if(!abort)regs[START_REG[unit]]=(get(regs,START_REG[unit])&0xfffe0000)|DONE|pending_[unit];
            if(!unit)regs[STATUS_REG]&=~(255u<<22);
            deadline_[unit]=0;
        }
    }
}

bool EspAdc::read(std::map<u32,u32> &regs,u32 address,u64 now_us,u32 &value)
{
    if(!handles(address))return false;
    synchronize(regs,now_us);
    value=get(regs,address);return true;
}

bool EspAdc::write(std::map<u32,u32> &regs,u32 address,u64 now_us,unsigned fast_khz,
                   u32 value,std::string &error)
{
    if(!handles(address))return false;
    synchronize(regs,now_us);
    if(address==0x3ff48804 || address==0x3ff48814)return fail(error,"ESP32 ADC reader status is read-only");
    if(address==STATUS_REG) {
        regs[address]=(get(regs,address)&(255u<<22))|(value&0x3fffff);return true;
    }
    const unsigned unit=address==START_REG[1]?1:0;
    const u32 old=get(regs,address);
    if((value&(FORCE|START))==(FORCE|START) && (old&(FORCE|START))!=(FORCE|START)) {
        const u32 pads=(value>>19)&0xfff,ctrl=get(regs,unit?0x3ff48890:0x3ff48800,0x70902);
        const u32 force=get(regs,0x3ff4882c,15),power=get(regs,0x3ff4880c,0x20000a);
        const char *owner=conversion_owner(regs,unit);
        if(owner)return conversion_error(error,unit,owner);
        if(!(value&PAD_FORCE) || !pads || (pads&(pads-1)) || (pads&~(unit?1023u:255u)))
            return conversion_error(error,unit,"one-shot conversion requires exactly one valid software-selected channel");
        if(ctrl&(255u<<19))return conversion_error(error,unit,"multi-sample conversion is not implemented");
        if((power&0xc0000)==0x80000 || (force&(1u<<(23-unit))))
            return conversion_error(error,unit,"conversion requested while powered down or stopped");
        if(!(ctrl&(1<<18)) || !(ctrl&255) || !fast_khz)
            return conversion_error(error,unit,"conversion clock is disabled");
        const unsigned format=(force>>(unit*2))&3,bits=9+format;
        if(((ctrl>>16)&3)!=format)return conversion_error(error,unit,"sample width and output width differ");
        unsigned channel=0;while(!(pads&(1u<<channel)))++channel;
        const Input &input=inputs_[unit*16+channel];
        if(!input.configured)return conversion_error(error,unit,"channel has no configured external input");
        const u32 maximum=(1u<<bits)-1;
        unsigned sample=input.value;
        if(input.voltage) {
            /* ESP-IDF classic ESP32 nominal full-scale voltages. This is an
             * ideal board model; calibration eFuse/nonlinearity are separate. */
            static const unsigned full_scale[]={1100,1500,2200,3900};
            const unsigned scale=full_scale[(get(regs,unit?0x3ff48838:0x3ff48834,~0u)>>(channel*2))&3];
            sample=(sample*maximum+scale/2)/scale;
            if(sample>maximum)sample=maximum;
        } else sample>>=12-bits;
        /* The SAR produces inverted codes; IDF enables DATA_INV to obtain
         * ordinary increasing raw readings. */
        pending_[unit]=(ctrl&(1u<<(28+unit)))?sample:(sample^maximum);
        const u32 waits=get(regs,0x3ff48808,0x000a000a);
        const u64 clocks=((ctrl>>8)&255)+1+bits;
        const u64 cycles=clocks*(ctrl&255)+(waits&65535)+(waits>>16)+(power&65535)+(unit?((power>>20)&255):0);
        u64 duration=(cycles*1000+fast_khz-1)/fast_khz;if(!duration)duration=1;
        deadline_[unit]=now_us+duration;
        regs[address]=(value&0xfffe0000)|(old&65535);
        if(!unit)regs[STATUS_REG]=(get(regs,STATUS_REG)&0x3fffff)|(1u<<22);
    } else regs[address]=(value&0xfffe0000)|(old&0x1ffff);
    return true;
}
