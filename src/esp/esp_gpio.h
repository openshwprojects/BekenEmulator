#ifndef BK_ESP_GPIO_H
#define BK_ESP_GPIO_H

#include "esp/esp_image.h"

namespace esp_gpio {
inline bool valid_pin(esp::Chip chip, unsigned pin)
{
    if (chip == esp::CHIP_ESP8266) return pin <= 16;
    if (chip == esp::CHIP_ESP32S3) return pin <= 48 && !(pin >= 22 && pin <= 25);
    return pin < 40 && pin != 20 && pin != 24 && !(pin >= 28 && pin <= 31);
}

/* IO_MUX offsets from the Espressif chip register headers. GPIO16 on LX106
 * uses the RTC pad instead. Keep the pad map shared with ROM entry points. */
inline u32 mux_address(esp::Chip chip, unsigned pin)
{
    if (!valid_pin(chip, pin)) return 0;
    if (chip == esp::CHIP_ESP8266) {
        static const u8 offsets[] = {0x34,0x18,0x38,0x14,0x3c,0x40,0x1c,0x20,
            0x24,0x28,0x2c,0x30,4,8,12,16};
        return pin == 16 ? 0x600007a0u : 0x60000800u + offsets[pin];
    }
    if (chip == esp::CHIP_ESP32S3) return 0x60009004u + pin * 4u;
    static const u8 offsets[] = {0x44,0x88,0x40,0x84,0x48,0x6c,0x60,0x64,
        0x68,0x54,0x58,0x5c,0x34,0x38,0x30,0x3c,0x4c,0x50,0x70,0x74,
        0,0x7c,0x80,0x8c,0,0x24,0x28,0x2c,0,0,0,0,0x1c,0x20,0x14,0x18,4,8,12,16};
    return 0x3ff49000u + offsets[pin];
}
}
#endif
