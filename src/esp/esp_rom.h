#ifndef BK_ESP_ROM_H
#define BK_ESP_ROM_H
#include "common.h"

namespace esp_rom {
/* Classic LX6 mask ROM's APP view relocates its private RAM by 0x3f10.
 * Shared by the actual ROM mapping and fallback services so two cores
 * cannot overwrite each other's ROM variables or startup stack frames. */
inline u32 private_ram(u32 pro_address,unsigned core)
{
    return pro_address + (core ? 0x3f10u : 0);
}
}
#endif
