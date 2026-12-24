#ifndef BK_ESP_MACHINE_H
#define BK_ESP_MACHINE_H

#include "esp/esp_image.h"
#include "arch/xtensa/xtensa_cpu.h"
#include "esp32/esp32_interrupts.h"
#include "esp32s3/esp32s3_interrupts.h"
#include "esp32/esp32_ledc.h"
#include "esp32/esp32_i2c.h"
#include "esp32/esp32_spi.h"
#include "esp8266/esp8266_hspi.h"
#include "esp8266/esp8266_timers.h"
#include "esp8266/esp8266_wifi_dma.h"
#include "esp32/esp32_wifi_dma.h"
#include "esp32s3/esp32s3_wifi_dma.h"
#include "esp32s3/esp32s3_i2c.h"
#include "esp32s3/esp32s3_twai.h"
#include "esp32s3/esp32s3_efuse.h"
#include "esp32s3/esp32s3_flash_crypt.h"
#include "esp32/esp32_ble_radio.h"
#include "esp8266/esp8266_radio.h"
#include "esp/esp_uart.h"
#include "esp/esp_adc.h"
#include "rom_image.h"

class EspBleHci;

/* A chip owns its address map and peripherals; XtensaCpu only sees a bus.
 * ROM services are explicit ABI implementations. Unknown ROM addresses and
 * peripherals fail closed instead of silently returning fabricated values. */
class EspMachine : public XtensaBus, private Esp32SpiDma::Memory {
public:
    explicit EspMachine(esp::Chip chip);
    bool load(const Bytes &flash, const esp::FlashImage &layout, bool bootloader,
              std::string *error = 0);
    bool load_rom(const std::vector<RomSegment> &segments, std::string *error = 0);
    /* Power on from the mask ROM's reset vector instead of loading the
     * bootloader directly (needs a supplied ROM). */
    bool power_on_from_rom(const Bytes &flash, std::string *error = 0);
    bool load_rom(const Bytes &image, std::string *error = 0);
    /* Optional acceleration of known ABI calls with a supplied mask ROM.
     * Unknown code and all ROM data still use the supplied image. */
    void set_rom_hle(bool enabled) { rom_hle_=enabled; }
    XtensaResult step();
    XtensaResult run(u64 max_steps);
    virtual bool read(u32 address, unsigned size, u32 &value, bool instruction);
    virtual bool write(u32 address, unsigned size, u32 value);
    virtual bool fetch_instruction(u32 address,u32 &opcode,unsigned &length,u32 &fault);
    virtual bool external_read(u32 address, u32 &value);
    virtual bool external_write(u32 address, u32 value);
    XtensaCpu &cpu(unsigned core = 0) { return core == 1 ? cpu1_ : cpu_; }
    const XtensaCpu &cpu(unsigned core = 0) const { return core == 1 ? cpu1_ : cpu_; }
    unsigned active_core() const { return active_core_; }
    unsigned core_count() const { return (chip_ == esp::CHIP_ESP32 || chip_ == esp::CHIP_ESP32S3) ? 2 : 1; }
    const std::string &uart() const { return uart(0); }
    const std::string &uart(unsigned index) const;
    const std::string &usb_serial_tx() const { return usb_tx_; }
    /* Everything a UART transmitted, without the S3 console merge of uart(0). */
    const std::string &uart_output(unsigned index) const;
    void receive_uart(unsigned index, const Bytes &data);
    /* Paced like a wire at the UART's configured baud rate and frame. */
    void receive_uart_line(unsigned index, const Bytes &data);
    void receive_usb_serial(const Bytes &data);
    void feed_uart(int port, const Bytes &data) { if (port >= 0) receive_uart((unsigned)port, data); }
    bool set_gpio_input(int pin, int level);
    bool gpio_state(unsigned pin, bool &input, bool &output, bool &enabled, bool *pullup = 0) const;
    std::string pwm_summary() const;
    /* External I2C bus adapters are caller-owned; detach before destruction. */
    bool set_i2c_bus(unsigned controller,Esp32I2c::Bus *bus);
    /* SPI controller is ESP32 2/3 or ESP8266 1 (HSPI); caller owns the bus. */
    bool set_spi_bus(unsigned controller,Esp32Spi::Bus *bus);
    bool set_adc_input(int channel,int raw) {return set_adc_input(1,channel,raw);}
    bool set_adc_voltage(int channel,int millivolts) {return set_adc_voltage(1,channel,millivolts);}
    bool set_adc_input(unsigned unit,int channel,int raw) {
        return channel>=0 && adc_.set_input(chip_,esp::adc_input_key(chip_,unit,(unsigned)channel),raw,false);
    }
    bool set_adc_voltage(unsigned unit,int channel,int millivolts) {
        return channel>=0 && adc_.set_input(chip_,esp::adc_input_key(chip_,unit,(unsigned)channel),millivolts,true);
    }
    const std::string &diagnostic() const { return diagnostic_; }
    u64 instructions() const { return cpu_instructions()+rom_calls_; }
    u64 rom_calls() const { return rom_calls_; }
    u64 elapsed_us() const;
    bool set_xtal_frequency(unsigned mhz);
    unsigned xtal_frequency() const { return xtal_mhz_; }
    bool set_psram_size(unsigned bytes);
    /* Firmware symbols (from its ELF) for interfaces that need a known
     * entry point, such as the VHCI controller boundary. */
    bool load_symbols(const Bytes &elf, std::string *error = 0);
    bool symbol(const std::string &name, u32 &address) const;
    const std::map<std::string, u32> &symbols() const { return symbols_; }
    /* Replace the Bluetooth controller library with an HCI model. Needs the
     * symbols; the caller owns the model and keeps it alive. */
    bool attach_ble_hci(EspBleHci *hci, std::string *error = 0);
    unsigned bt_controller_status() const { return bt_status_; }
    /* ESP32-S3 eFuse contents (Esp32s3Efuse::image layout), to keep a chip's
     * one-time-programmable state across emulator runs. */
    Bytes efuse_image() const { return s3_efuse_.image(); }
    bool set_efuse_image(const Bytes &image);
    /* Counts eFuse loads that changed a burned bit the software can see. */
    unsigned efuse_generation() const { return efuse_generation_; }
    std::string efuse_summary() const;
    /* Guest clock cycles charged per executed instruction (default 1). A
     * larger value models a slower CPU: firmware that spins in a busy loop
     * then reaches its next timed event after fewer emulated instructions. */
    bool set_instruction_cycles(unsigned cycles);
    unsigned instruction_cycles() const { return insn_cycles_; }
    /* The CPU clock the firmware selected, in MHz. With instruction_cycles()
     * it tells how many instructions fit in a given guest time. */
    unsigned cpu_frequency_mhz() const { return cpu_mhz_; }
    /* External inputs (frames, UART bytes, GPIO) may move a peripheral's
     * next event earlier; this makes the next step re-evaluate all of them. */
    void wake_peripherals() { s3_gate_cycles_ = 0; }
    unsigned psram_size() const { return (unsigned)psram_.size(); }
    unsigned reset_count() const { return reset_count_; }
    esp::Chip chip() const { return chip_; }
    const Bytes &flash() const { return flash_; }
    /* Backend-owned external devices share the guest clock. Deadlines are
     * absolute microseconds, including time skipped by WAIT. Callbacks must
     * not attach/detach devices or recursively step the machine. Detach before
     * destroying a device; the machine never takes ownership. */
    class ClockedDevice {
    public:
        virtual ~ClockedDevice() {}
        virtual void reset(u64 now_us)=0;
        virtual bool next_event_us(u64 &deadline) const=0;
        virtual void advance(u64 now_us)=0;
    };
    bool attach_clocked_device(ClockedDevice *device);
    bool detach_clocked_device(ClockedDevice *device);
    /* Radio adapters pass actual frame bytes through hardware descriptors.
     * Callers own the peer lifetime and enforce channel reception policy. */
    bool set_wifi_air(Esp8266WifiDma::Air *air);
    bool set_ble_air(esp32_ble_radio::Air *air) {
        if(chip_!=esp::CHIP_ESP32)return false;
        ble_tx_.set_air(air);return true;
    }
    u64 ble_transmissions() const {return ble_tx_.transmissions();}
    u64 ble_events() const {return ble_tx_.events();}
    bool ble_scanning() const {return ble_enabled_ && ble_tx_.scanning();}
    unsigned ble_receive_channel() const {return ble_scanning()?ble_tx_.receive_channel():0;}
    u64 ble_receptions() const {return ble_tx_.receptions();}
    u64 ble_scan_events() const {return ble_tx_.scan_events();}
    /* Full LE1M physical packet, including preamble, access address, whitening
     * and CRC. READY queues reception; guest DMA/IRQ follows packet airtime. */
    esp32_ble_radio::Result receive_ble(unsigned channel,const Bytes &packet,
        int rssi,std::string *error=0);
    typedef esp8266_radio::State WifiRadioState;
    bool wifi_radio_state(WifiRadioState &state);
    Esp8266WifiDma::ReceiveResult receive_wifi(const Bytes &frame,
        const Esp8266WifiDma::RxInfo &info,std::string *error=0);
    u64 wifi_transmissions() const { return (chip_ == esp::CHIP_ESP32 || chip_ == esp::CHIP_ESP32S3) ? register_value(0xffff3000u) : wifi_dma_.transmissions(); }
    u64 wifi_receptions() const { return (chip_ == esp::CHIP_ESP32 || chip_ == esp::CHIP_ESP32S3) ? register_value(0xffff3004u) : wifi_dma_.receptions(); }

private:
    struct Region {
        u32 base;
        Bytes bytes;
        bool writable, executable, flash_mapped;
        unsigned core_mask;
        Region(u32 start, size_t size, bool w, bool x, unsigned cores = 3)
            : base(start), bytes(size, '\0'), writable(w), executable(x), flash_mapped(false), core_mask(cores) {}
    };
    esp::Chip chip_;
    XtensaCpu cpu_, cpu1_;
    Esp32Interrupts interrupts_;
    Esp32s3Interrupts s3_interrupts_;
    Esp32Ledc ledc_;
    Esp32I2c i2c_[2];
    Esp32s3I2c s3_i2c_[2];
    Esp32s3Twai s3_twai_;
    Esp32s3Efuse s3_efuse_;
    Esp32s3FlashCrypt s3_crypt_;
    Bytes s3_xts_key_;
    bool s3_decrypt_;
    unsigned efuse_generation_;
    Bytes efuse_seen_;
    void sync_esp32s3_efuse();
    Esp32Spi spi_[2];
    Esp8266Hspi hspi_;
    EspAdc adc_;
    Esp8266Timers frc_timers_;
    Esp8266WifiDma wifi_dma_;
    esp32_wifi_dma::Transmitter wifi_tx_;
    esp32s3_wifi_dma::Transmitter s3_wifi_tx_;
    esp32_ble_radio::Transmitter ble_tx_;
    std::vector<ClockedDevice *> clocked_devices_;
    unsigned active_core_, next_core_;
    bool app_reset_;
    bool core_controls_dirty_,app_clocked_;
    unsigned available_cores_;
    enum ResetDomain { RESET_NONE, RESET_CPU, RESET_DIGITAL, RESET_RTC };
    ResetDomain reset_domain_;
    unsigned reset_mask_, reset_reason_, reset_count_;
    u64 rtc_epoch_us_;
    u64 retired_cpu_instructions_;
    Bytes flash_, psram_;
    esp::Image loaded_image_;
    bool has_loaded_image_, loaded_bootloader_;
    std::vector<Region> regions_;
    /* region() result for the last hit, used only for a region that no
     * earlier entry overlaps (so it is the first match for every address in
     * it). Any change to regions_ must reset it to ~0. */
    size_t region_hint_;
    std::map<u32, u32> registers_;
    /* Cached MMU register values, never host pointers or guest instruction
     * results. Bit 16 records an absent table entry; bit 17 means unqueried. */
    u32 s3_mmu_cache_[512], s3_cache_control_;
    EspUart uarts_[3];
    std::string usb_tx_, console_;
    bool usb_console_;
    std::deque<u8> usb_rx_;
    std::map<unsigned,int> gpio_external_;
    u64 gpio_levels_;
    u64 gpio_pwm_pins_,gpio_pwm_next_apb_,gpio_pwm_next_us_;
    u64 gpio_pwm_due_apb_[49],gpio_pwm_due_us_[49];
    std::string diagnostic_;
    struct RomOutput {
        u32 return_pc, callback;
        std::string text;
        size_t position;
        RomOutput() : return_pc(0), callback(0), position(0) {}
    };
    std::vector<RomOutput> output_stack_;
    u32 putc1_;
    u64 rom_calls_, delay_us_, clock_origin_instructions_, clock_skipped_cycles_;
    unsigned insn_cycles_;
    /* ESP32-S3: elapsed_cycles() before which no timer, watchdog, UART, TSF,
     * radio or clocked-device deadline can fire. Peripheral bookkeeping is
     * skipped until then; any MMIO access or external input reopens it. */
    u64 s3_gate_cycles_;
    std::map<std::string, u32> symbols_;
    std::map<u32, unsigned> hooks_;
    u32 hook_filter_[32];
    EspBleHci *ble_hci_;
    u32 vhci_callbacks_;
    unsigned bt_status_;
    /* Emulator-only RAM for controller-to-host packets; no device has it. */
    static const u32 VHCI_BUFFER = 0x5ff00000u, VHCI_BUFFER_SIZE = 0x400u;
    bool vhci_hook(u32 pc, XtensaResult &result);
    u64 elapsed_cycles() const {
        return (cpu_instructions()-clock_origin_instructions_)*insn_cycles_+clock_skipped_cycles_;
    }
    bool cycles_for_us(u64 us,u64 &cycles) const;
    void close_esp32s3_gate();
    u64 apb_origin_ticks_, apb_origin_delay_us_;
    u64 rtc_wake_us_, rtc_calibration_us_, esp8266_timer_check_ticks_;
    u64 rtc_check_apb_ticks_,rtc_check_us_;
    u64 bluetooth_event_us_, s3_tsf_event_us_;
    u32 cpu_mhz_, xtal_mhz_, flash_window_, random_;
    bool cache_enabled_,rom_hle_,ble_enabled_;
    XtensaResult stopped_;

    void initialize_memory();
    void reset_to_flash(const Bytes &flash);
    const u8 *esp32_mmu_fetch(u32 address);
    void request_reset(ResetDomain domain,unsigned cpu_mask,unsigned reason);
    /* Asked up to four times per instruction; nearly always there is nothing pending, so that
     * answer stays inline and only a real reset takes the call. */
    bool apply_pending_reset() { return reset_domain_ != RESET_NONE && apply_pending_reset_now(); }
    bool apply_pending_reset_now();
    void initialize_flash_descriptor();
    Region *region(u32 address, unsigned size);
    virtual bool spi_dma_access(u32 address,void *data,unsigned length,bool write);
    bool load_segment(const esp::Segment &segment, std::string *error);
    bool uart_address(u32 address, unsigned &index, u32 &offset) const;
    void uart_transmit(unsigned index, u8 byte);
    void mirror_uart0_console(size_t before);
    void update_uart_interrupts();
    void advance_uart_interrupts();
    bool cycles_to_uart_interrupt(u64 &cycles) const;
    bool gpio_mmio_read(u32 address, u32 &value);
    bool gpio_mmio_write(u32 address, u32 value);
    void update_gpio_interrupts();
    u32 gpio_interrupt_status(unsigned bank, unsigned enable_mask) const;
    bool mmio_read(u32 address, u32 &value);
    bool mmio_write(u32 address, u32 value);
    u64 esp32_apb_ticks() const;
    unsigned apb_frequency() const;
    bool cycles_for_apb_ticks(u64 ticks, u64 &cycles) const;
    bool update_esp32_rtc();
    bool cycles_to_esp32_rtc(u64 &cycles) const;
    void update_esp32_interrupts();
    bool update_bluetooth();
    Esp8266WifiDma::Air *wifi_air_if_ready();
    bool cycles_to_esp32_interrupt(u64 &cycles) const;
    bool update_esp8266_timers();
    void update_hspi_interrupt();
    bool cycles_to_esp8266_timer(u64 &cycles) const;
    bool esp8266_timer_read(u32 address, u32 &value);
    bool esp8266_timer_write(u32 address, u32 value);
    bool esp32_mmio_read(u32 address, u32 &value);
    bool esp32_mmio_write(u32 address, u32 value);
    bool esp32_mmu_read(u32 address, unsigned size, u32 &value,
                       bool instruction, bool &handled);
    bool esp32_psram_read(u32 address, unsigned size, u32 &value,
                         bool instruction, bool &handled);
    bool esp32_psram_write(u32 address, unsigned size, u32 value, bool &handled);
    u64 esp32s3_systimer_ticks() const;
    bool cycles_for_systimer_ticks(u64 ticks, u64 &cycles) const;
    const u8 *esp32s3_mmu_fetch(u32 address);
    void invalidate_esp32s3_mmu();
    u32 esp32s3_mmu_mapping(unsigned entry);
    u32 esp32s3_cache_controls();
    bool esp32s3_mmu_read(u32 address, unsigned size, u32 &value,
                          bool instruction, bool &handled);
    bool esp32s3_mmu_write(u32 address, unsigned size, u32 value, bool &handled);
    bool update_esp32s3_rtc();
    bool cycles_to_esp32s3_rtc(u64 &cycles) const;
    void update_esp32s3_interrupts();
    void update_esp32s3_tsf();
    bool cycles_to_esp32s3_interrupt(u64 &cycles) const;
    bool esp32s3_mmio_read(u32 address, u32 &value);
    u32 usb_serial_sof() const;
    bool esp32s3_mmio_write(u32 address, u32 value);
    bool esp8266_mmio_read(u32 address, u32 &value);
    bool esp8266_mmio_write(u32 address, u32 value);
    bool fault(const char *operation, u32 address);
    bool rom_service(u32 address, XtensaResult &result);
    bool rom_string(u32 address, std::string &out, size_t limit = 65536);
    bool rom_printf(std::string &out);
    bool rom_vprintf(u32 format_addr, u32 va_stack, u32 va_reg, u32 va_ndx, std::string &out);
    bool rom_argument(unsigned index, u32 &value);
    bool rom_copy(u32 dst, u32 src, u32 length);
    void set_cpu_frequency(u32 mhz);
    XtensaResult idle_until_event();
    void reset_clocked_devices();
    void advance_clocked_devices();
    bool cycles_to_clocked_device(u64 &cycles) const;
    XtensaResult step_core();
    XtensaCpu &active_cpu() { return cpu(active_core_); }
    const XtensaCpu &active_cpu() const { return cpu(active_core_); }
    u64 cpu_instructions() const { return retired_cpu_instructions_ + cpu_.instructions() + cpu1_.instructions(); }
    bool core_clocked(unsigned core) const;
    bool core_available(unsigned core) const;
    bool core_runnable(unsigned core);
    bool select_runnable_core();
    /* Asked before every instruction; the controls change only after a write to them. */
    void update_core_controls() {
        if (core_controls_dirty_ && (chip_ == esp::CHIP_ESP32 || chip_ == esp::CHIP_ESP32S3)) update_core_controls_now();
    }
    void update_core_controls_now();
    void advance_clocked_cores(u64 cycles, int except_core = -1);
    bool pro_rom_bootstrap();
    bool app_rom_bootstrap();
    u32 register_value(u32 address) const;
};

#endif
