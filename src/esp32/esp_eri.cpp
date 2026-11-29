#include "esp/esp_machine.h"

namespace {
bool eri_latch_register(u32 address)
{
    if (address == 0x100004 || (address >= 0x10000c && address <= 0x100024))
        return true; /* XDM TRAX control/scratch (ESP-IDF app_trace uses 0x100014/0x100018) */
    if (address == 0x101000 || address == 0x101010 ||
        (address >= 0x101080 && address <= 0x10109c) ||
        (address >= 0x101100 && address <= 0x10111c) ||
        (address >= 0x101180 && address <= 0x10119c))
        return true; /* XDM performance monitor counters & controls */
    return address == 0x103020; /* XDM_MISC_PWRCTL */
}
}

/* External Register Interface is a separate Xtensa bus, not a RAM alias.
 * ESP32 uses OCD DCR to detect an attached debugger during early startup, and
 * ESP-IDF app_trace / perfmon access per-core TRAX and PM registers via ERI.
 * Definitions: ESP-IDF components/xtensa/include/xtensa/xdm-regs.h.
 * We model idle debugger/TRAX/PM state, not host instruction injection. */
bool EspMachine::external_read(u32 address,u32 &value)
{
    if((chip_!=esp::CHIP_ESP32 && chip_!=esp::CHIP_ESP32S3) || (address&3))return fault("unsupported Xtensa external read",address);
    const u32 bank=(active_cpu().special(XT_SR_PRID)&0x2000)?0x01000000:0;
    const u32 control=bank|0x10200c,status=bank|0x102010,data=bank|0x102014;
    if(eri_latch_register(address)) { value=register_value(bank|address);return true; }
    switch(address) {
    case 0x100000:value=0x12000000u;return true; // XDM_TRAX_ID
    case 0x100008:value=0;return true; // XDM_TRAX_STATUS (idle)
    case 0x102000:value=0x0100008du;return true; // XDM_OCD_ID
    case 0x102008:case 0x10200c:value=register_value(control);return true;
    case 0x102010:value=0xc0000000u|register_value(status);return true; // core/debug powered, nohostpending
    case 0x102014:
        value=register_value(data);registers_[status]|=0x800;return true;
    case 0x103024:value=0x00001101u;return true; // XDM_MISC_PWRSTAT (PWRSTAT_ALL_ON)
    case 0x103028:value=0;return true; // no outstanding synchronous ERI transaction
    default:return fault("unsupported Xtensa external read",address);
    }
}

bool EspMachine::external_write(u32 address,u32 value)
{
    if((chip_!=esp::CHIP_ESP32 && chip_!=esp::CHIP_ESP32S3) || (address&3))return fault("unsupported Xtensa external write",address);
    const u32 bank=(active_cpu().special(XT_SR_PRID)&0x2000)?0x01000000:0;
    const u32 control=bank|0x10200c,status=bank|0x102010,data=bank|0x102014;
    if(eri_latch_register(address)) { registers_[bank|address]=value;return true; }
    switch(address) {
    case 0x100008:case 0x103024:return true; // W1C status registers with no latched fault bits
    case 0x102008:registers_[control]=register_value(control)&~value;return true;
    case 0x10200c:
        if(value&0x4a)return fault("unsupported Xtensa debugger run control",address);
        registers_[control]=register_value(control)|(value&0x03770035u);return true;
    case 0x102010:registers_[status]=register_value(status)&~(value&0xcc0b);return true;
    case 0x102014:registers_[data]=value;registers_[status]|=0x400;return true;
    default:return fault("unsupported Xtensa external write",address);
    }
}
