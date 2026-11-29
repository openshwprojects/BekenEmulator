#include "esp/esp_rom_gpio.h"
#include "esp/esp_machine.h"
#include "esp/esp_gpio.h"
#include "esp/esp_rom.h"

/* ABI entry addresses: ESP8266 NONOS eagle.rom.addr.v6.ld and ESP-IDF
 * components/esp_rom/esp32/ld/esp32.rom.ld. All operations use the same bus
 * as guest instructions, including pin masks, edge latches and RTC holds. */
namespace esp_rom_gpio {
bool execute(EspMachine &machine, u32 address, u32 &result)
{
    XtensaCpu &cpu = machine.cpu(machine.active_core());
    const u32 a = cpu.rom_argument(0), b = cpu.rom_argument(1), c = cpu.rom_argument(2);
    const bool esp32 = machine.chip() == esp::CHIP_ESP32;
    const u32 base = esp32 ? 0x3ff44000u : 0x60000300u;
    const u32 pin_base = base + (esp32 ? 0x88 : 0x28);
    result = 0;
    switch (address) {
    case 0x40004cd0: case 0x40009b24: case 0x40009b5c: {
        const bool high = address == 0x40009b5c;
        const u32 output = base + (esp32 ? (high ? 0x10 : 4) : 0);
        const u32 enable = base + (esp32 ? (high ? 0x2c : 0x20) : 0xc);
        return machine.write(output + 4, 4, a) && machine.write(output + 8, 4, b) &&
            machine.write(enable + 4, 4, c) && machine.write(enable + 8, 4, cpu.rom_argument(3));
    }
    case 0x40004cf0: case 0x40009b88: case 0x40009b9c:
        return machine.read(base + (esp32 ? (address == 0x40009b9c ? 0x40 : 0x3c) : 0x18), 4, result, false);
    case 0x40004d04: case 0x40009bbc: {
        // Both ROMs perform the bus access before checking the pin number.
        // Match their wrapping 32-bit arithmetic; the bus validates the
        // destination. Only the saved interrupt-state array is pin-bounded.
        if(!machine.write(pin_base+a*4,4,b))return false;
        if(a >= (esp32?40u:16u))return true;
        // The ROM interrupt dispatcher temporarily masks hardware INT_TYPE.
        // Its public register API preserves the requested type in ROM RAM.
        const u32 type=(b>>7)&7;
        const u32 saved=esp32?esp_rom::private_ram(0x3ffe0010u,machine.active_core()):0x3fffdfe0u;
        if(!machine.write(saved+a,1,type))return false;
        if(!type) {
            const u32 pending=esp32?esp_rom::private_ram(a<32?0x3ffe0038u:0x3ffe0044u,machine.active_core()):0x3fffdfd0u;
            u32 value;
            if(!machine.read(pending,4,value,false) ||
               !machine.write(pending,4,value&~(1u<<(a&31))))return false;
        }
        return true;
    }
    case 0x40004d5c: case 0x40009cbc: {
        if(!machine.read(pin_base+a*4,4,result,false))return false;
        if(a < (esp32?40u:16u)) {
            u32 type;
            const u32 saved=esp32?esp_rom::private_ram(0x3ffe0010u,machine.active_core()):0x3fffdfe0u;
            if(!machine.read(saved+a,1,type,false))return false;
            result=(result&~0x380u)|(type<<7);
        }
        return true;
    }
    case 0x40004d90: case 0x40009d04: {
        u32 value;
        if (!machine.read(pin_base + a * 4, 4, value, false)) return false;
        return machine.write(pin_base + a * 4, 4, (value & ~0x380u) | (b << 7));
    }
    case 0x40009edc: // gpio_matrix_in: constants 0x30/0x38 are valid selectors.
        return machine.write(base + 0x130 + b * 4, 4, a | ((c&255) ? 0x40u : 0) | (a == 0x34 ? 0 : 0x80u));
    case 0x40009f0c:
        // ROM accepts every matrix slot, including unbonded GPIOs. Firmware
        // initializes whole ranges (Emporia's PSRAM setup includes GPIO28).
        // Physical pad availability is enforced by the GPIO enable mask.
        if (a > 39) return true;
        return machine.write(base + (a < 32 ? 0x24 : 0x30), 4, 1u << (a & 31)) &&
            machine.write(base + 0x530 + a * 4, 4,
            b | ((c&255) ? 0x200u : 0) | ((cpu.rom_argument(3)&255) ? 0x800u : 0));
    case 0x40009fdc: {
        const u32 pad = esp_gpio::mux_address(machine.chip(), a);
        u32 value;
        if (!pad || !machine.read(pad, 4, value, false)) return false;
        return machine.write(pad, 4, (value & ~(7u << 12)) | (2u << 12));
    }
    default: return false;
    }
}
}
