#include "esp/esp_machine.h"
#include "esp/esp_symbols.h"
#include "esp/esp_ble_hci.h"

/* ESP-IDF VHCI boundary (components/bt/include/<chip>/esp_bt.h). With the
 * firmware's symbol table, calls into the Bluetooth controller library are
 * answered here and HCI traffic goes to an EspBleHci model instead of the
 * baseband. Host code (NimBLE or Bluedroid, the VHCI glue, FreeRTOS) still
 * runs natively; only the controller is replaced.
 *
 * Controller-to-host packets are delivered by calling the host's registered
 * notify_host_recv(data, len) from the start of the FreeRTOS tick hook on
 * core 0, i.e. in interrupt context, one packet per tick. The packet is
 * copied to a small buffer at VHCI_BUFFER that exists only in the emulator.
 * After each host packet the controller reports buffer space again through
 * notify_host_send_available(), in the sender's own task context. Both are
 * tail calls: the hooked function's caller receives the callee's return. */

namespace {
enum VhciHook {
    HOOK_SEND = 1, HOOK_REGISTER, HOOK_AVAILABLE, HOOK_INIT, HOOK_DEINIT, HOOK_ENABLE,
    HOOK_DISABLE, HOOK_STATUS, HOOK_SUCCESS, HOOK_TICK
};
struct HookName { const char *name; VhciHook kind; bool required; };
const HookName hook_names[] = {
    {"esp_vhci_host_send_packet", HOOK_SEND, true},
    {"esp_vhci_host_register_callback", HOOK_REGISTER, true},
    {"esp_vhci_host_check_send_available", HOOK_AVAILABLE, true},
    {"esp_bt_controller_init", HOOK_INIT, true},
    {"esp_bt_controller_deinit", HOOK_DEINIT, false},
    {"esp_bt_controller_enable", HOOK_ENABLE, true},
    {"esp_bt_controller_disable", HOOK_DISABLE, false},
    {"esp_bt_controller_get_status", HOOK_STATUS, false},
    {"esp_bt_controller_mem_release", HOOK_SUCCESS, false},
    {"esp_bt_mem_release", HOOK_SUCCESS, false},
    {"esp_bt_sleep_enable", HOOK_SUCCESS, false},
    {"esp_bt_sleep_disable", HOOK_SUCCESS, false},
    {"esp_ble_tx_power_set", HOOK_SUCCESS, false},
    {"esp_vApplicationTickHook", HOOK_TICK, true},
};
}

bool EspMachine::load_symbols(const Bytes &elf, std::string *error)
{
    symbols_.clear();
    return read_elf_symbols(elf, symbols_, error);
}

bool EspMachine::symbol(const std::string &name, u32 &address) const
{
    std::map<std::string, u32>::const_iterator it = symbols_.find(name);
    if (it == symbols_.end()) return false;
    address = it->second;
    return true;
}

bool EspMachine::attach_ble_hci(EspBleHci *hci, std::string *error)
{
    if (chip_ != esp::CHIP_ESP32S3) {
        if (error) *error = "the VHCI controller model is implemented for the ESP32-S3";
        return false;
    }
    std::map<u32, unsigned> hooks;
    for (size_t i = 0; i < sizeof(hook_names) / sizeof(hook_names[0]); ++i) {
        u32 address;
        if (!symbol(hook_names[i].name, address)) {
            if (hook_names[i].required) {
                if (error) *error = strf("the firmware ELF has no %s symbol", hook_names[i].name);
                return false;
            }
            continue;
        }
        hooks[address & ~1u] = hook_names[i].kind;
    }
    hooks_ = hooks;
    for (unsigned i = 0; i < 32; ++i) hook_filter_[i] = 0;
    for (std::map<u32, unsigned>::const_iterator it = hooks_.begin(); it != hooks_.end(); ++it)
        hook_filter_[(it->first >> 2) & 31] |= 1u << ((it->first >> 7) & 31);
    ble_hci_ = hci;
    vhci_callbacks_ = 0;
    bt_status_ = 0;
    return true;
}

bool EspMachine::vhci_hook(u32 pc, XtensaResult &result)
{
    std::map<u32, unsigned>::const_iterator it = hooks_.find(pc);
    if (it == hooks_.end() || !ble_hci_) return false;
    XtensaCpu &cpu = active_cpu();
    const unsigned increment = cpu.pending_call_increment();
    if (!increment) return false; /* only windowed C calls are intercepted */
    u32 target = 0;
    switch (it->second) {
    case HOOK_TICK: {
        /* Run the real hook unless a packet waits and the host can take it. */
        if (active_core_ != 0 || !vhci_callbacks_ || !ble_hci_->host_pending()) return false;
        if (!read(vhci_callbacks_ + 4, 4, target, false) || !target) return false;
        const Bytes packet = ble_hci_->pop_to_host();
        if (packet.size() > VHCI_BUFFER_SIZE) return false;
        for (size_t i = 0; i < packet.size(); ++i)
            if (!write(VHCI_BUFFER + (u32)i, 1, (u8)packet[i])) return false;
        cpu.set_reg(increment * 4 + 2, VHCI_BUFFER);
        cpu.set_reg(increment * 4 + 3, (u32)packet.size());
        cpu.set_pc(target);
        break;
    }
    case HOOK_SEND: {
        const u32 data = cpu.rom_argument(0), length = cpu.rom_argument(1) & 0xffffu;
        Bytes packet;
        for (u32 i = 0; i < length; ++i) {
            u32 byte;
            if (!read(data + i, 1, byte, false)) return false;
            packet += (char)byte;
        }
        ble_hci_->host_packet(packet);
        if (vhci_callbacks_ && read(vhci_callbacks_, 4, target, false) && target) cpu.set_pc(target);
        else cpu.rom_return(0);
        break;
    }
    case HOOK_REGISTER:
        vhci_callbacks_ = cpu.rom_argument(0);
        cpu.rom_return(0);
        break;
    case HOOK_AVAILABLE: cpu.rom_return(1); break;
    case HOOK_INIT:
        bt_status_ = 1;
        ble_hci_->reset();
        cpu.rom_return(0);
        break;
    case HOOK_DEINIT: bt_status_ = 0; cpu.rom_return(0); break;
    case HOOK_ENABLE: bt_status_ = 2; cpu.rom_return(0); break;
    case HOOK_DISABLE: bt_status_ = 1; cpu.rom_return(0); break;
    case HOOK_STATUS: cpu.rom_return(bt_status_); break;
    case HOOK_SUCCESS: cpu.rom_return(0); break;
    default: return false;
    }
    ++rom_calls_;
    result = XTENSA_OK;
    return true;
}
