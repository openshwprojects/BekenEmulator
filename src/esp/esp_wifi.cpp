#include "esp/esp_machine.h"
#include "esp8266/esp8266_interrupts.h"
#include "esp8266/esp8266_wdev.h"
#include "esp32/esp32_wifi_dma.h"
#include "esp32s3/esp32s3_wifi_dma.h"
#include "esp32/esp32_analog.h"
#include "esp32/esp32_phy.h"
#include "esp/esp_rf_math.h"

namespace {
unsigned esp32s3_primary_channel(const std::map<u32, u32> &regs, u32 frequency_khz)
{
    std::map<u32, u32>::const_iterator bb_it = regs.find(0x6002600cu);
    const unsigned width = bb_it == regs.end() ? 0u : ((bb_it->second >> 2) & 3u);
    if (!width) return esp_rf_math::wifi_channel(frequency_khz);
    if (width != 1u || frequency_khz < 10000u || frequency_khz > 0xffffffffu - 10000u) return 0u;
    std::map<u32, u32>::const_iterator cbw_it = regs.find(0x6001d000u);
    if (cbw_it != regs.end() && (cbw_it->second & 64u))
        return esp_rf_math::wifi_channel(frequency_khz);
    const unsigned lower = esp_rf_math::wifi_channel(frequency_khz - 10000u);
    const unsigned upper = esp_rf_math::wifi_channel(frequency_khz + 10000u);
    if (!lower || !upper || lower > 13u || upper > 13u) return 0u;
    std::map<u32, u32>::const_iterator off_it = regs.find(0x60033400u);
    return (off_it != regs.end() && (off_it->second & 3u) == 3u) ? lower : upper;
}
}

bool EspMachine::wifi_radio_state(WifiRadioState &state)
{
    state=WifiRadioState();
    if(chip_==esp::CHIP_ESP32) {
        if(flash_.empty())return false;
        const esp32_analog::RadioState analog=esp32_analog::radio_state(registers_,xtal_frequency()*1000,elapsed_us());
        state.pll_enabled=analog.enabled;
        state.calibration_held=analog.calibration_held;
        state.calibration_pending=analog.calibration_pending;
        state.frequency_khz=analog.frequency_khz;
        state.channel=esp32_phy::primary_channel(registers_,analog.frequency_khz);
        state.power_blocked=(register_value(0x3ff000d0)&7)!=0;
        state.digital_rx_enabled=esp32_phy::agc_enabled(registers_) &&
            esp32_phy::frontend_signal(registers_,8,true);
        state.mac_rx_enabled=(register_value(0x3ff73084)&0x80000000u)!=0;
        state.generation=register_value(0xffff3010u);
        return true;
    }
    if(chip_==esp::CHIP_ESP32S3) {
        if(flash_.empty())return false;
        unsigned freq_idx=(register_value(0x6000e170u)>>17)&0x7fu;
        if(!freq_idx)freq_idx=(register_value(0x6000e150u)>>20)&0xffu;
        if(!freq_idx) {
            const unsigned chan_init=(register_value(0x6000e0c4u)>>16)&0xfu;
            if(chan_init>=1u && chan_init<=13u)freq_idx=7u+5u*chan_init;
            else if(chan_init==14u)freq_idx=84u;
        }
        u32 freq_khz=0;
        if(freq_idx>=12u && freq_idx<=84u)freq_khz=(2400u+freq_idx)*1000u;
        else if(register_value(0x60033c34u)!=0 || (register_value(0x60033084u)&0x80000000u)!=0)
            freq_khz=2412000u;
        state.power_blocked=(register_value(0x60026018u)&7u)!=0;
        state.pll_enabled=freq_khz!=0 && !state.power_blocked;
        state.calibration_held=false;
        state.calibration_pending=false;
        state.frequency_khz=freq_khz;
        state.channel=esp32s3_primary_channel(registers_,freq_khz);
        state.digital_rx_enabled=!state.power_blocked && !(register_value(0x6001c080u)&1u);
        state.mac_rx_enabled=(register_value(0x60033084u)&0x80000000u)!=0;
        state.generation=register_value(0xffff3010u);
        return true;
    }
    if(chip_!=esp::CHIP_ESP8266)return false;
    state=esp8266_radio::snapshot(registers_,xtal_mhz_,elapsed_us());
    return true;
}

bool EspMachine::set_wifi_air(Esp8266WifiDma::Air *air)
{
    if(chip_==esp::CHIP_ESP32 || chip_==esp::CHIP_ESP32S3) {
        if(flash_.empty())return false;
        wifi_dma_.set_air(air);return true;
    }
    if(chip_!=esp::CHIP_ESP8266)return false;
    wifi_dma_.set_air(air);return true;
}

Esp8266WifiDma::Air *EspMachine::wifi_air_if_ready()
{
    Esp8266WifiDma::Air *air=wifi_dma_.air();
    if(!air)return 0;
    WifiRadioState radio;
    return wifi_radio_state(radio) && radio.tx_ready()?air:0;
}

Esp8266WifiDma::ReceiveResult EspMachine::receive_wifi(const Bytes &frame,
    const Esp8266WifiDma::RxInfo &info,std::string *error)
{
    if(chip_==esp::CHIP_ESP32) {
        if(flash_.empty()) {
            if(error)*error="ESP32 Wi-Fi receive requires a loaded machine";
            return Esp8266WifiDma::RX_INVALID;
        }
        WifiRadioState radio;wifi_radio_state(radio);
        if(!radio.rx_ready()) {
            if(error)error->clear();
            return Esp8266WifiDma::RX_DISABLED;
        }
        if(info.channel!=radio.channel) {
            if(error)error->clear();
            return Esp8266WifiDma::RX_FILTERED;
        }
        const Esp8266WifiDma::ReceiveResult result=esp32_wifi_dma::receive(
            *this,registers_,frame,info,elapsed_us(),error);
        if(result!=Esp8266WifiDma::RX_ACCEPTED)return result;
        const u32 ena=register_value(0x3ff73c40);
        interrupts_.set_source(0,(register_value(0x3ff73c48)&(ena|(ena?0x04u:0u)))!=0);
        return result;
    }
    if(chip_==esp::CHIP_ESP32S3) {
        if(flash_.empty()) {
            if(error)*error="ESP32-S3 Wi-Fi receive requires a loaded machine";
            return Esp8266WifiDma::RX_INVALID;
        }
        WifiRadioState radio;wifi_radio_state(radio);
        if(!radio.rx_ready()) {
            if(error)error->clear();
            return Esp8266WifiDma::RX_DISABLED;
        }
        if(info.channel!=radio.channel) {
            if(error)error->clear();
            return Esp8266WifiDma::RX_FILTERED;
        }
        const Esp8266WifiDma::ReceiveResult result=esp32s3_wifi_dma::receive(
            *this,registers_,frame,info,elapsed_us(),error);
        if(result!=Esp8266WifiDma::RX_ACCEPTED)return result;
        s3_interrupts_.set_source(0u,(register_value(0x60033c3cu)&register_value(0x60033c34u))!=0);
        return result;
    }
    if(chip_!=esp::CHIP_ESP8266) {
        if(error)*error="Wi-Fi receive is unavailable for this chip";
        return Esp8266WifiDma::RX_INVALID;
    }
    const Esp8266WifiDma::ReceiveResult result=wifi_dma_.receive(registers_,frame,info,esp32_apb_ticks(),error);
    esp8266_timer_check_ticks_=0;
    esp8266_interrupts::update_mac(registers_,cpu_);return result;
}
