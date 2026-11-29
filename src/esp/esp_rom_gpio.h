#ifndef BK_ESP_ROM_GPIO_H
#define BK_ESP_ROM_GPIO_H
#include "common.h"
class EspMachine;
namespace esp_rom_gpio {
bool execute(EspMachine &machine, u32 address, u32 &result);
}
#endif
