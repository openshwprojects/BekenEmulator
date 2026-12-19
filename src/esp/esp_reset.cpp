#include "esp/esp_machine.h"
#include "esp/esp_ble_hci.h"
#include "esp/esp_spi.h"
#include "esp32/esp32_rtc_io.h"

void EspMachine::request_reset(ResetDomain domain,unsigned mask,unsigned reason)
{
    mask&=(1u<<core_count())-1;
    if(!mask || domain==RESET_NONE)return;
    if(domain>reset_domain_) {reset_domain_=domain;reset_mask_=mask;reset_reason_=reason;}
    else if(domain==reset_domain_) {reset_mask_|=mask;reset_reason_=reason;}
}

bool EspMachine::apply_pending_reset_now()
{
    if(reset_domain_==RESET_NONE)return false;
    const ResetDomain domain=reset_domain_;
    const unsigned mask=reset_mask_,reason=reset_reason_&63;
    reset_domain_=RESET_NONE;reset_mask_=reset_reason_=0;
    const bool s3=chip_==esp::CHIP_ESP32S3;
    const u32 cause_reg=s3?0x60008038u:0x3ff48034u;
    u32 causes=registers_.count(cause_reg)?registers_[cause_reg]:(s3?0x3041u:0x41u);
    for(unsigned core=0;core<core_count();++core) if(mask&(1u<<core)) {
        if(s3)s3_interrupts_.attach_cpu(core,0);
        else interrupts_.attach_cpu(core,0);
        retired_cpu_instructions_+=cpu(core).instructions();
        cpu(core).reset((chip_==esp::CHIP_ESP32 || s3)?0x40000400:0x40000080);
        causes=(causes&~(63u<<(core*6)))|(reason<<(core*6));
    }
    if(domain>=RESET_DIGITAL) {
        /* Reset controller state, not physical SRAM or external devices.
         * A digital reset retains the RTC domain, including its watchdog's
         * next stage; the wider RTC reset also restarts the RTC counter. */
        std::map<u32,u32> retained;
        for(std::map<u32,u32>::const_iterator i=registers_.begin();i!=registers_.end();++i) {
            const u32 address=i->first;
            const bool rtc=s3?
                ((address>=0x60008000u && address<0x60009000u) ||
                 (address>=0xffff2200u && address<=0xffff2208u)):
                chip_==esp::CHIP_ESP32?
                ((address>=0x3ff48000 && address<0x3ff49000) ||
                 (address>=0xffff1200 && address<=0xffff1208) || esp32_rtc_io::retained_state_register(address)):
                (address>=0x60000700 && address<0x60000800);
            const bool ext_spi=esp_spi::external_state_register(address) ||
                (s3 && address>=0xff810000u && address<=0xff810008u);
            if((domain==RESET_DIGITAL && rtc) || ext_spi)
                retained[address]=i->second;
        }
        registers_.swap(retained);
        invalidate_esp32s3_mmu();
        ledc_.reset();
        for(unsigned i=0;i<2;++i){i2c_[i].reset();s3_i2c_[i].reset();}
        s3_twai_.reset();
        if(s3) {
            /* The controller reloads every eFuse block at reset. */
            s3_crypt_.reset_engine();
            s3_efuse_.load();
            s3_efuse_.take_changed();
            sync_esp32s3_efuse();
        }
        for(unsigned i=0;i<2;++i)spi_[i].reset(esp32_apb_ticks());
        hspi_.reset(esp32_apb_ticks());
        wifi_dma_.reset();
        wifi_tx_.reset();
        s3_wifi_tx_.reset();
        ble_tx_.reset();
        bluetooth_event_us_=s3_tsf_event_us_=~u64(0);ble_enabled_=false;
        interrupts_.reset();
        s3_interrupts_.reset();
        usb_rx_.clear();
        usb_console_=false; /* the next boot log starts on UART0 again */
        if(ble_hci_ && (mask&1u)) { ble_hci_->chip_reset(); vhci_callbacks_=0; bt_status_=0; }
        for(unsigned i=0;i<3;++i)uarts_[i].reset(chip_==esp::CHIP_ESP32,true,s3);
        /* The RTC clock mux survives a digital reset. Reuse the clock
         * controller's divider reset instead of assuming a PLL clock. */
        if(s3)esp32s3_mmio_write(0x600c0060u,1u);
        else if(chip_==esp::CHIP_ESP32)esp32_mmio_write(0x3ff0003c,0);
        else {
            set_cpu_frequency(80);
            frc_timers_.reset(esp32_apb_ticks());
        }
        app_reset_=true;gpio_levels_=0;
        gpio_pwm_pins_=0;gpio_pwm_next_apb_=gpio_pwm_next_us_=~u64(0);
        putc1_=0;output_stack_.clear();flash_window_=0;cache_enabled_=true;esp8266_timer_check_ticks_=0;
        if(domain==RESET_RTC) {
            adc_.reset();
            rtc_epoch_us_=elapsed_us();rtc_wake_us_=rtc_calibration_us_=0;
        }
        reset_clocked_devices();
    }
    if(chip_==esp::CHIP_ESP32 || s3)registers_[cause_reg]=causes;
    else registers_[0x60000714]=(register_value(0x60000714)&~15u)|(reason&15);
    active_core_=next_core_=0;
    core_controls_dirty_=true;
    rtc_check_apb_ticks_=rtc_check_us_=0;
    diagnostic_.clear();stopped_=XTENSA_OK;++reset_count_;
    update_core_controls();update_gpio_interrupts();update_uart_interrupts();
    return true;
}
