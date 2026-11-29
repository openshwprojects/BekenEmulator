#ifndef BK_ESP_ADC_H
#define BK_ESP_ADC_H

#include "esp/esp_image.h"

namespace esp {
bool parse_adc_inputs(const StrList &specs,Chip chip,std::map<int,int> &raw,
                      std::map<int,int> &millivolts,std::string *error=0);
int adc1_pin(unsigned channel);
int adc_pin(unsigned unit,unsigned channel);
int adc_pin(Chip chip,unsigned unit,unsigned channel);
/* Input-map keys preserve ADC1 channel numbers; ADC2 uses 16..25 internally. */
int adc_input_key(unsigned unit,unsigned channel);
int adc_input_key(Chip chip,unsigned unit,unsigned channel);
}

/* Explicit external inputs. Voltage conversion is an ideal nominal transfer
 * function, without silicon calibration/noise. Raw values bypass attenuation
 * and denote a full-resolution code (12 bits ESP32,10 bits ESP8266) before
 * additional guest driver calibration (e.g. NONOSSDK3.0.5 scales by12/11). */
class EspAdc {
public:
    EspAdc() { reset(true); }
    void reset(bool clear_inputs=false);
    bool set_input(esp::Chip chip,int channel,int value,bool voltage);
    unsigned tout() const;
    bool read(std::map<u32,u32> &regs,u32 address,u64 now_us,u32 &value);
    bool write(std::map<u32,u32> &regs,u32 address,u64 now_us,unsigned fast_khz,
               u32 value,std::string &error);
    void synchronize(std::map<u32,u32> &regs,u64 now_us);
    static bool handles(u32 address) {
        return address==0x3ff48854 || address==0x3ff48894 || address==0x3ff4883c ||
               address==0x3ff48804 || address==0x3ff48814;
    }
private:
    struct Input {unsigned value;bool configured,voltage;} inputs_[26];
    u64 deadline_[2];
    u32 pending_[2];
};

#endif
