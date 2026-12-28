#include "esp/esp_machine.h"
#include "emulator_backend.h"
#include "esp/esp_ble_hci.h"
#include "esp32s3/esp32s3_flash_crypt.h"
#include "esp/esp_gpio.h"
#include "esp/esp_wifi_frame.h"
#include "esp/esp_symbols.h"
#include "esp32s3/esp32s3_crypto.h"
#include "wpa2_ccmp.h"
#include "crypto_prims.h"
#include <stdio.h>
#include <string.h>

namespace {
int s3_checks = 0;
#define S3_CHECK(c) do { ++s3_checks; if (!(c)) { printf("[FAIL] esp32s3:%d: %s\n", __LINE__, #c); return false; } } while (0)

void emit24(Bytes &code, u32 op)
{
    code += (char)(op & 0xffu);
    code += (char)((op >> 8) & 0xffu);
    code += (char)((op >> 16) & 0xffu);
}

void emit_l32r(Bytes &code, unsigned reg, unsigned lit_offset)
{
    const u32 disp = (lit_offset - (((u32)code.size() + 3u) & ~3u)) / 4u;
    emit24(code, 1u | (reg << 4) | ((disp & 0xffffu) << 8));
}

Bytes make_s3_image(u32 entry, u32 seg_addr, const Bytes &seg_data, bool append_hash)
{
    Bytes im(24, '\0');
    im[0] = (char)0xe9;
    im[1] = 1;
    im[2] = 2;
    im[3] = 0x20;
    wr32le(&im[4], entry);
    wr16le(&im[12], 9); /* ESP32-S3 chip_id == 9 */
    im[23] = append_hash ? 1 : 0;

    u8 xor_sum = 0xefu;
    Bytes hdr(8, '\0');
    wr32le(&hdr[0], seg_addr);
    wr32le(&hdr[4], (u32)seg_data.size());
    im += hdr;
    im += seg_data;
    for (size_t i = 0; i < seg_data.size(); ++i) xor_sum ^= (u8)seg_data[i];
    const size_t pad = 15u - (im.size() % 16u);
    im.append(pad, '\0');
    im += (char)xor_sum;
    if (append_hash) im += sha256(im);
    return im;
}

Bytes make_partition(u8 type, u8 subtype, u32 offset, u32 size, const char *label)
{
    Bytes p(32, '\0');
    wr16le(&p[0], 0x50aa);
    p[2] = type;
    p[3] = subtype;
    wr32le(&p[4], offset);
    wr32le(&p[8], size);
    strncpy(&p[12], label, 15);
    return p;
}

bool load_s3_program(EspMachine &m, const Bytes &iram_code, u32 entry = 0x40374000u)
{
    const Bytes app = make_s3_image(entry, 0x40374000u, iram_code, true);
    Bytes flash(0x40000, (char)0xff);
    flash.replace(0x10000, app.size(), app);
    Bytes table = make_partition(0, 0, 0x10000, 0x20000, "factory");
    Bytes digest(16, (char)0xff);
    wr16le(&digest[0], 0xebeb);
    digest += md5(table);
    table += digest;
    flash.replace(0x8000, table.size(), table);
    esp::FlashImage layout;
    std::string err;
    if (!esp::parse_flash(flash, esp::CHIP_ESP32S3, layout, &err)) return false;
    return m.load(flash, layout, false, &err);
}

bool test_loader_and_memory()
{
    /* Bootloader at offset 0x0 + partition table at 0x8000 + app at 0x10000. */
    Bytes boot_code(16, '\0');
    Bytes app_code(16, '\0');
    const Bytes boot = make_s3_image(0x403ce000u, 0x403ce000u, boot_code, true);
    const Bytes app = make_s3_image(0x40374000u, 0x40374000u, app_code, true);
    Bytes flash(0x40000, (char)0xff);
    flash.replace(0x0000, boot.size(), boot);
    flash.replace(0x10000, app.size(), app);
    Bytes table = make_partition(0, 0x10, 0x10000, 0x20000, "ota_0");
    Bytes digest(16, (char)0xff);
    wr16le(&digest[0], 0xebeb);
    digest += md5(table);
    table += digest;
    flash.replace(0x8000, table.size(), table);

    esp::FlashImage layout;
    std::string err;
    S3_CHECK(esp::parse_flash(flash, esp::CHIP_UNKNOWN, layout, &err));
    S3_CHECK(layout.chip == esp::CHIP_ESP32S3);
    S3_CHECK(layout.boot_index == 0 && layout.images[layout.boot_index].file_offset == 0);
    S3_CHECK(layout.app_index == 1 && layout.images[layout.app_index].file_offset == 0x10000);

    EspMachine m(esp::CHIP_ESP32S3);
    S3_CHECK(m.core_count() == 2);
    S3_CHECK(m.set_psram_size(0x800000));
    S3_CHECK(m.load(flash, layout, true, &err));
    S3_CHECK(m.cpu(0).pc() == 0x403ce000u);

    /* Linear SRAM1 DIRAM alias (0x3fc88000..0x3fceffff == 0x40378000..0x403dffff)
     * and seamless SRAM0/SRAM1 & SRAM1/SRAM2 boundary accesses. */
    u32 val = 0;
    S3_CHECK(m.write(0x3fc88000u, 4, 0xdeadbeefu));
    S3_CHECK(m.read(0x40378000u, 4, val, false) && val == 0xdeadbeefu);
    S3_CHECK(m.write(0x403dfffcu, 4, 0x12345678u));
    S3_CHECK(m.read(0x3fcefffcu, 4, val, false) && val == 0x12345678u);
    /* Straddling SRAM0->SRAM1 in IRAM and SRAM1->SRAM2 in DRAM */
    S3_CHECK(m.write(0x40377ffeu, 4, 0xaabbccddu));
    S3_CHECK(m.read(0x40377ffeu, 4, val, false) && val == 0xaabbccddu);
    S3_CHECK(m.read(0x3fc88000u, 2, val, false) && val == 0xaabbu);
    S3_CHECK(m.write(0x3fcefffeu, 4, 0x55667788u));
    S3_CHECK(m.read(0x3fcefffeu, 4, val, false) && val == 0x55667788u);
    /* DRAM is non-executable; 0x403e0000 (SRAM2 IRAM gap) is unmapped */
    S3_CHECK(!m.read(0x3fc88000u, 3, val, true));
    S3_CHECK(!m.read(0x403e0000u, 4, val, false));
    /* RTC SLOW alias 0x50000000 == 0x60021000, RTC FAST 0x600fe000 */
    S3_CHECK(m.write(0x50000100u, 4, 0xcafebabeu));
    S3_CHECK(m.read(0x60021100u, 4, val, false) && val == 0xcafebabeu);
    S3_CHECK(m.write(0x600fe020u, 4, 0x0badf00du));
    S3_CHECK(m.read(0x600fe020u, 4, val, false) && val == 0x0badf00du);

    /* Shared Cache MMU: map Flash page 1 to DROM 0x3c000000 and PSRAM page 2 to 0x3c010000. */
    S3_CHECK(m.write(0x600c5000u, 4, 1u));          /* entry 0 -> Flash 0x10000 */
    S3_CHECK(m.write(0x600c5004u, 4, 0x8002u));     /* entry 1 -> PSRAM 0x20000 */
    S3_CHECK(m.read(0x3c000000u, 4, val, false) && (val & 0xffu) == 0xe9u);
    S3_CHECK(!m.write(0x3c000000u, 4, 0u));         /* Flash DROM is read-only */
    S3_CHECK(m.write(0x3c010008u, 4, 0x89abcdefu)); /* PSRAM via DCache is R/W */
    S3_CHECK(m.read(0x3c010008u, 4, val, false) && val == 0x89abcdefu);
    return true;
}

bool test_temperature_sensor_register()
{
    EspMachine m(esp::CHIP_ESP32S3);
    Bytes code;
    emit24(code, 0x007000u); /* WAITI 0 */
    code.resize(16, '\0');
    S3_CHECK(load_s3_program(m, code));

    /* ESP32-S3 SENS_SAR_TSENS_CTRL_REG is SENS + 0x50, not + 0x44. */
    u32 v = 0;
    S3_CHECK(m.read(0x60008850u, 4, v, false) && (v & 0x1ffu) == 0x180u);
    /* The driver's read-modify-write of POWER_UP_FORCE keeps the sample;
     * READY must remain asserted even when its read-only bit is written as 0. */
    const u32 control = (v | (1u << 23)) & ~(1u << 8);
    S3_CHECK(m.write(0x60008850u, 4, control));
    S3_CHECK(m.read(0x60008850u, 4, v, false) && v == (control | (1u << 8)) &&
             (v & 0xffu) == 128u);
    S3_CHECK(m.read(0x60008844u, 4, v, false) && v == 0u);
    S3_CHECK(m.write(0x60008844u, 4, 0x00400000u));
    S3_CHECK(m.read(0x60008844u, 4, v, false) && v == 0x00400000u);
    return true;
}

bool test_clock_rounding_and_frequency_changes()
{
    EspMachine m(esp::CHIP_ESP32S3);
    Bytes code;
    emit24(code, 0xffff06u); /* J . : retire one guest instruction per step. */
    S3_CHECK(load_s3_program(m, code));
    S3_CHECK(m.write(0x60023000u, 4, 0xc0000000u)); /* SYSTIMER unit 0 */
    S3_CHECK(m.write(0x6001f000u, 4, 0xc0004000u)); /* TIMG0 up, APB / 2 */
    const struct ClockMode { unsigned mhz, xtal, period, sysclk; } modes[] = {
        {80u, 40u, 0u, 0x400u}, {160u, 40u, 1u, 0x400u},
        {240u, 40u, 2u, 0x400u}, {40u, 40u, 0u, 0u},
        {26u, 26u, 0u, 0u}, {13u, 26u, 0u, 1u}, {1u, 26u, 0u, 31u}
    };
    u64 base_us = 0, base_apb = 0;
    for (unsigned mode = 0; mode < sizeof(modes) / sizeof(modes[0]); ++mode) {
        const ClockMode &clock = modes[mode];
        S3_CHECK(m.set_xtal_frequency(clock.xtal));
        S3_CHECK(m.write(0x600c0010u, 4, clock.period));
        S3_CHECK(m.write(0x600c0060u, 4, clock.sysclk));
        const unsigned apb_mhz = clock.mhz < 80u ? clock.mhz : 80u;
        /* Check both sides of every 16 MHz tick and microsecond boundary.
         * Each mode ends on an integer microsecond before changing clocks. */
        for (unsigned cycles = 0; cycles <= clock.mhz * 2u; ++cycles) {
            S3_CHECK(m.elapsed_us() == base_us + cycles / clock.mhz);
            S3_CHECK(m.write(0x60023004u, 4, 1u << 30));
            u32 low = 0, high = 0;
            S3_CHECK(m.read(0x60023044u, 4, low, false));
            S3_CHECK(m.read(0x60023040u, 4, high, false));
            S3_CHECK((u64(high) << 32 | low) == base_us * 16u + u64(cycles) * 16u / clock.mhz);
            S3_CHECK(m.write(0x6001f00cu, 4, 1u << 31));
            S3_CHECK(m.read(0x6001f004u, 4, low, false));
            S3_CHECK(low == (base_apb + u64(cycles) * apb_mhz / clock.mhz) / 2u);
            if (cycles != clock.mhz * 2u) S3_CHECK(m.cpu().step() == XTENSA_OK);
        }
        base_us += 2u;
        base_apb += apb_mhz * 2u;
    }
    return true;
}

bool test_lx7_configid_and_systimer_waiti()
{
    /* Guest program at 0x40374100:
     * 1) Reads RSR CONFIGID0 (SR 176) and RSR CONFIGID1 (SR 208) into 0x3fc90000/4.
     * 2) Programs SYSTIMER TARGET0 one-shot alarm +500us (8000 ticks at 16 MHz),
     *    routes IRQ source 57 -> CPU IRQ 9 (level 1), sets VECBASE=0x40374400,
     *    executes WAITI 0, and inside vector 0x40374700 writes 'S' to USB_SERIAL_JTAG. */
    Bytes code(0x100, '\0');
    wr32le(&code[0x00], 0x3fc90000u);
    wr32le(&code[0x04], 0x60023000u); /* SYSTIMER base */
    wr32le(&code[0x08], 0x600c2000u + 57u * 4u); /* CORE_0_SYSTIMER_TARGET0_INT_MAP */
    wr32le(&code[0x0c], 0x40374400u); /* VECBASE */
    wr32le(&code[0x10], 8000u);       /* +500 us at 16 MHz */
    wr32le(&code[0x14], 0xc1000000u); /* CLK_EN | UNIT0_WORK_EN | TARGET0_WORK_EN */

    /* Read CONFIGID0 & CONFIGID1 */
    emit_l32r(code, 3, 0x00);
    emit24(code, 0x03b020u); /* RSR a2, 176 (CONFIGID0) */
    emit24(code, 0x006322u); /* S32I a2, a3, 0 */
    emit24(code, 0x03d020u); /* RSR a2, 208 (CONFIGID1) */
    emit24(code, 0x016322u); /* S32I a2, a3, 4 */

    /* Set VECBASE & PS=0 (kernel mode, WOE=0) */
    emit_l32r(code, 2, 0x0c);
    emit24(code, 0x13e720u); /* WSR a2, VECBASE */
    emit24(code, 0x00a022u); /* MOVI a2, 0 */
    emit24(code, 0x13e620u); /* WSR a2, PS */

    /* Route SYSTIMER_TARGET0 (source 57) -> CPU IRQ 9 */
    emit_l32r(code, 3, 0x08);
    emit24(code, 0x09a022u); /* MOVI a2, 9 */
    emit24(code, 0x006322u); /* S32I a2, a3, 0 */

    /* Configure SYSTIMER TARGET0 = 8000 ticks, COMP0_LOAD=1, CONF=0xc1000000, INT_ENA=1 */
    emit_l32r(code, 3, 0x04);
    emit_l32r(code, 2, 0x10);
    emit24(code, 0x086322u); /* S32I a2, a3, 0x20 (TARGET0_LO = 8000) */
    emit24(code, 0x01a022u); /* MOVI a2, 1 */
    emit24(code, 0x146322u); /* S32I a2, a3, 0x50 (COMP0_LOAD = 1) */
    emit24(code, 0x196322u); /* S32I a2, a3, 0x64 (INT_ENA = 1) */
    emit_l32r(code, 2, 0x14);
    emit24(code, 0x006322u); /* S32I a2, a3, 0x00 (CONF) */

    /* Enable CPU IRQ 9 (1 << 9 = 0x200) and WAITI 0 */
    emit24(code, 0x00a222u); /* MOVI a2, 0x200 */
    emit24(code, 0x13e420u); /* WSR a2, INTENABLE */
    emit24(code, 0x007000u); /* WAITI 0 */

    /* Kernel exception vector at offset 0x400 + 0x300 = 0x700 */
    code.resize(0x700, '\0');
    wr32le(&code[0x6f0], 0x60038000u); /* USB_SERIAL_JTAG_EP1_REG */
    wr32le(&code[0x6f4], 0x6002306cu); /* SYSTIMER_INT_CLR_REG */
    emit_l32r(code, 3, 0x6f0);         /* L32R a3, 0x6f0 */
    emit24(code, 0x53a022u);           /* MOVI a2, 'S' */
    emit24(code, 0x006322u);           /* S32I a2, a3, 0 */
    emit_l32r(code, 3, 0x6f4);         /* L32R a3, 0x6f4 */
    emit24(code, 0x01a022u);           /* MOVI a2, 1 */
    emit24(code, 0x006322u);           /* S32I a2, a3, 0 (clear SYSTIMER INT) */
    emit24(code, 0x00a022u);           /* MOVI a2, 0 */
    emit24(code, 0x13e420u);           /* WSR a2, INTENABLE */
    emit24(code, 0x007000u);           /* WAITI 0 */
    code.resize(0x800, '\0');

    EspMachine m(esp::CHIP_ESP32S3);
    S3_CHECK(load_s3_program(m, code, 0x40374100u));
    const XtensaResult res = m.run(64);
    S3_CHECK(res == XTENSA_WAIT);
    S3_CHECK(m.uart() == "S");
    S3_CHECK(m.elapsed_us() >= 500 && m.elapsed_us() < 520);
    u32 cid0 = 0, cid1 = 0;
    S3_CHECK(m.read(0x3fc90000u, 4, cid0, false) && cid0 == 0xc2f0fffeu);
    S3_CHECK(m.read(0x3fc90004u, 4, cid1, false) && cid1 == 0x23090f1fu);
    return true;
}

bool test_spimem_sha_gpio_uart_and_dualcore()
{
    EspMachine m(esp::CHIP_ESP32S3);
    Bytes nop_code;
    emit24(nop_code, 0x007000u); /* WAITI 0 */
    nop_code.resize(16, '\0');
    S3_CHECK(load_s3_program(m, nop_code, 0x40374000u));

    /* 1. SPIMEM1 (0x60002000): JEDEC ID (0x9f), sector erase (0x20), page program (0x02), read (0x03). */
    u32 v = 0;
    S3_CHECK(m.write(0x60002018u, 4, 1u << 28));     /* USER: USR_MISO */
    S3_CHECK(m.write(0x60002028u, 4, 23u));          /* MISO_DLEN = 24 bits - 1 */
    S3_CHECK(m.write(0x60002020u, 4, 0x7000009fu));  /* USER2: opcode 0x9f */
    S3_CHECK(m.write(0x60002000u, 4, 1u << 18));     /* CMD: USR */
    S3_CHECK(m.read(0x60002058u, 4, v, false) && (v & 0xffffu) == 0x40efu);

    /* Write Enable -> Erase 0x30000 -> Write Enable -> Program 0x30000 -> Read back */
    S3_CHECK(m.write(0x60002000u, 4, 1u << 30));     /* WREN */
    S3_CHECK(m.write(0x60002004u, 4, 0x30000u));
    S3_CHECK(m.write(0x60002000u, 4, 1u << 24));     /* SE (4 KiB) */
    S3_CHECK(m.write(0x60002000u, 4, 1u << 30));     /* WREN */
    S3_CHECK(m.write(0x60002058u, 4, 0x44332211u));  /* W0 */
    S3_CHECK(m.write(0x60002024u, 4, 31u));          /* MOSI_DLEN = 32 bits - 1 */
    S3_CHECK(m.write(0x60002018u, 4, (1u << 30) | (1u << 27))); /* USR_ADDR | USR_MOSI */
    S3_CHECK(m.write(0x60002020u, 4, 0x70000002u));  /* PP (0x02) */
    S3_CHECK(m.write(0x60002000u, 4, 1u << 18));
    S3_CHECK(m.write(0x60002058u, 4, 0u));
    S3_CHECK(m.write(0x60002028u, 4, 31u));
    S3_CHECK(m.write(0x60002018u, 4, (1u << 30) | (1u << 28))); /* USR_ADDR | USR_MISO */
    S3_CHECK(m.write(0x60002020u, 4, 0x70000003u));  /* READ (0x03) */
    S3_CHECK(m.write(0x60002000u, 4, 1u << 18));
    S3_CHECK(m.read(0x60002058u, 4, v, false) && v == 0x44332211u);

    /* A user-mode sector erase as ESP-IDF sends it on the S3: a 16-bit address
     * phase with the low address byte moved into a one-byte data phase. It must
     * erase 0x30000, not 0x300 (sector 0, which holds a programmed word here). */
    S3_CHECK(m.write(0x60002000u, 4, 1u << 30));     /* WREN */
    S3_CHECK(m.write(0x60002004u, 4, 0u));
    S3_CHECK(m.write(0x60002058u, 4, 0x5aa55aa5u));
    S3_CHECK(m.write(0x60002024u, 4, 31u));
    S3_CHECK(m.write(0x60002018u, 4, (1u << 30) | (1u << 27)));
    S3_CHECK(m.write(0x60002020u, 4, 0x70000002u));  /* PP 0x0 */
    S3_CHECK(m.write(0x60002000u, 4, 1u << 18));
    S3_CHECK(m.write(0x60002000u, 4, 1u << 30));     /* WREN */
    S3_CHECK(m.write(0x6000201cu, 4, (15u << 26) | 7u)); /* USER1: 16 address bits */
    S3_CHECK(m.write(0x60002004u, 4, 0x300u));       /* address >> 8 */
    S3_CHECK(m.write(0x60002058u, 4, 0x00u));        /* address & 0xff */
    S3_CHECK(m.write(0x60002024u, 4, 7u));
    S3_CHECK(m.write(0x60002018u, 4, (1u << 31) | (1u << 30) | (1u << 27)));
    S3_CHECK(m.write(0x60002020u, 4, 0x70000020u));  /* SE (0x20) */
    S3_CHECK(m.write(0x60002000u, 4, 1u << 18));
    S3_CHECK(m.write(0x6000201cu, 4, (23u << 26) | 7u)); /* USER1: 24 address bits */
    S3_CHECK(m.write(0x60002028u, 4, 31u));
    S3_CHECK(m.write(0x60002018u, 4, (1u << 30) | (1u << 28)));
    S3_CHECK(m.write(0x60002020u, 4, 0x70000003u));
    S3_CHECK(m.write(0x60002004u, 4, 0x30000u));
    S3_CHECK(m.write(0x60002000u, 4, 1u << 18));
    S3_CHECK(m.read(0x60002058u, 4, v, false) && v == 0xffffffffu);
    S3_CHECK(m.write(0x60002004u, 4, 0u));
    S3_CHECK(m.write(0x60002000u, 4, 1u << 18));
    S3_CHECK(m.read(0x60002058u, 4, v, false) && v == 0x5aa55aa5u);

    /* 2. SHA-256 accelerator (0x6003b000): SHA-256("abc") = ba7816bf 8f01cfea ... */
    for (unsigned i = 0; i < 16; ++i) S3_CHECK(m.write(0x6003b080u + i * 4u, 4, 0u));
    S3_CHECK(m.write(0x6003b080u, 4, 0x80636261u));  /* "abc" + 0x80 in little-endian memory order */
    S3_CHECK(m.write(0x6003b0bcu, 4, 0x18000000u));  /* 24 bits big-endian at byte 60..63 */
    S3_CHECK(m.write(0x6003b000u, 4, 2u));           /* SHA_MODE = 2 (SHA-256) */
    S3_CHECK(m.write(0x6003b010u, 4, 1u));           /* SHA_START */
    S3_CHECK(m.read(0x6003b018u, 4, v, false) && v == 0u); /* BUSY == 0 */
    S3_CHECK(m.read(0x6003b040u, 4, v, false) && v == 0xbf1678bau);
    S3_CHECK(m.read(0x6003b044u, 4, v, false) && v == 0xeacf018fu);

    /* 3. 49-pin GPIO (0x60004000): GPIO48 output & rising-edge interrupt, GPIO22..25 invalid. */
    S3_CHECK(esp_gpio::valid_pin(esp::CHIP_ESP32S3, 48) && !esp_gpio::valid_pin(esp::CHIP_ESP32S3, 22));
    S3_CHECK(m.read(0x60004038u, 4, v, false) && v == 0x0008u); /* SPI flash boot strapping */
    S3_CHECK(m.write(0x60004030u, 4, 1u << (48 - 32))); /* ENABLE1_W1TS bit 16 (GPIO48) */
    S3_CHECK(m.write(0x60004014u, 4, 1u << (48 - 32))); /* OUT1_W1TS bit 16 */
    bool in = false, out = false, en = false;
    S3_CHECK(m.gpio_state(48, in, out, en) && in && out && en);
    S3_CHECK(m.read(0x60004040u, 4, v, false) && (v & (1u << 16)) != 0);
    /* Rising-edge interrupt on GPIO47 with shared S3 INT_ENA bit 0 (1 << 13) */
    S3_CHECK(m.set_gpio_input(47, 0));
    S3_CHECK(m.write(0x60004074u + 47u * 4u, 4, (1u << 13) | (1u << 7)));
    S3_CHECK(m.set_gpio_input(47, 1));
    S3_CHECK(m.read(0x60004068u, 4, v, false) && v == (1u << (47 - 32))); /* PCPU_INT1 */
    S3_CHECK(m.read(0x600c218cu, 4, v, false) && (v & (1u << 16)) != 0);  /* IRQ source 16 active */

    /* 4. S3 UART2 (0x6002e000, span 0x84) & USB_SERIAL_JTAG RX (0x60038000, IRQ 96). */
    S3_CHECK(m.read(0x6002e080u, 4, v, false) && v == 0x40000500u); /* UART_ID_REG */
    S3_CHECK(m.write(0x6002e080u, 4, 0x80000500u));                 /* REG_UPDATE self-clears */
    S3_CHECK(m.read(0x6002e080u, 4, v, false) && v == 0x40000500u);
    S3_CHECK(m.write(0x6002e000u, 4, 'Z') && m.uart(2) == "Z");
    S3_CHECK(m.write(0x60038010u, 4, 4u)); /* SERIAL_OUT_RECV_PKT_INT_ENA */
    m.receive_usb_serial("OK");
    S3_CHECK(m.read(0x600c2198u, 4, v, false) && (v & 1u) != 0); /* IRQ 96 == bit 0 of STATUS_3 */
    S3_CHECK(m.read(0x60038000u, 1, v, false) && v == 'O');
    S3_CHECK(m.read(0x60038000u, 1, v, false) && v == 'K');

    /* 5. Dual-core Core 1 release via SYSTEM_CORE_1_CONTROL_0/1 (0x600c0000 / 0x600c0004). */
    Bytes c1_code;
    emit24(c1_code, 0x004136u); /* ENTRY a1, 32 */
    emit24(c1_code, 0x0020f0u); /* NOP */
    emit24(c1_code, 0x007000u); /* WAITI 0 */
    for (size_t i = 0; i < c1_code.size(); ++i)
        S3_CHECK(m.write(0x40375000u + (u32)i, 1, (u8)c1_code[i]));
    S3_CHECK(m.write(0x600c0004u, 4, 0x40375000u)); /* CORE_1_CONTROL_1 = boot entry */
    S3_CHECK(m.write(0x600c0000u, 4, 2u));          /* CLKGATE_EN=1, RESETING=0, RUNSTALL=0 */
    for (unsigned step = 0; step < 8; ++step) m.step();
    S3_CHECK(m.cpu(1).pc() >= 0x40375003u && m.cpu(1).instructions() >= 2);

    /* 6. SYSTIMER TARGET1 PERIOD_MODE enabled via RMW after COMP_LOAD + WORK_EN (ESP-IDF vSystimerSetup order). */
    S3_CHECK(m.write(0x60023000u, 4, (1u << 31) | (1u << 29) | (1u << 23))); /* CLK_EN | T1_WORK_EN | TU1_WORK_EN */
    S3_CHECK(m.write(0x60023038u, 4, (1u << 31) | 160u)); /* UNIT_SEL=1, PERIOD_MODE=0, PERIOD=160 (10 us) */
    S3_CHECK(m.write(0x60023054u, 4, 1u));                /* COMP1_LOAD */
    S3_CHECK(m.read(0x60023038u, 4, v, false));           /* RMW read while PERIOD_MODE=0 */
    S3_CHECK(m.write(0x60023038u, 4, v | (1u << 30)));    /* RMW enable PERIOD_MODE=1 */
    S3_CHECK(m.write(0x60023064u, 4, 2u));                /* INT_ENA: TARGET1 */
    S3_CHECK(m.write(0x6002306cu, 4, 7u));                /* INT_CLR */
    S3_CHECK(m.write(0x600c20e8u, 4, 1u));                /* Map SYSTIMER_TARGET1 (58) -> CPU0 IRQ 1 */
    m.cpu(0).set_special(XT_SR_INTENABLE, 2u);
    for (unsigned step = 0; step < 8; ++step) m.step();
    S3_CHECK(m.read(0x60023068u, 4, v, false) && (v & 2u) != 0); /* TARGET1 fired periodically */

    /* 7. GP-SPI2 (0x60024000, IRQ 21), GDMA TX CH0 (0x6003f080, IRQ 71), I2C0 (IRQ 42), RMT (IRQ 40) & USB OTG. */
    S3_CHECK(m.write(0x60024034u, 4, 1u << 12));          /* SPI_TRANS_DONE_INT_ENA */
    S3_CHECK(m.write(0x60024000u, 4, (1u << 24) | (1u << 23))); /* SPI_USR | SPI_UPDATE */
    S3_CHECK(m.read(0x60024000u, 4, v, false) && (v & ((1u << 24) | (1u << 23))) == 0);
    S3_CHECK(m.read(0x600c218cu, 4, v, false) && (v & (1u << 21)) != 0); /* IRQ 21 active */

    S3_CHECK(m.write(0x3fc91000u, 4, 0xc0000004u));       /* GDMA descriptor: OWNER=1, EOF=1, len=4 */
    S3_CHECK(m.write(0x3fc91004u, 4, 0x3fc91010u));
    S3_CHECK(m.write(0x3fc91008u, 4, 0u));
    S3_CHECK(m.write(0x6003f070u, 4, 2u));                /* OUT_EOF_INT_ENA */
    S3_CHECK(m.write(0x6003f080u, 4, (1u << 21) | 0x91000u)); /* OUTLINK_START */
    S3_CHECK(m.read(0x6003f088u, 4, v, false) && v == 0x3fc91000u);
    S3_CHECK(m.read(0x600c2194u, 4, v, false) && (v & (1u << (71 - 64))) != 0); /* IRQ 71 active */

    S3_CHECK(m.write(0x60013058u, 4, (2u << 11)));        /* I2C0 COMD0 = STOP (S3 op code 2) */
    S3_CHECK(m.write(0x60013028u, 4, 0x80u));             /* TRANS_COMPLETE_INT_ENA */
    S3_CHECK(m.write(0x60013004u, 4, (1u << 11) | (1u << 5))); /* CONF_UPGATE | TRANS_START */
    S3_CHECK(m.read(0x600c2190u, 4, v, false) && (v & (1u << (42 - 32))) != 0); /* IRQ 42 active */

    S3_CHECK(m.write(0x60016078u, 4, 1u));                /* RMT CH0_TX_END_INT_ENA */
    S3_CHECK(m.write(0x60016020u, 4, 1u));                /* RMT CH0 TX_START */
    S3_CHECK(m.read(0x600c2190u, 4, v, false) && (v & (1u << (40 - 32))) != 0); /* IRQ 40 active */

    S3_CHECK(m.write(0x600260a8u, 4, 0x1ffu) && m.read(0x600260a8u, 4, v, false) && v == 0x1ffu);
    S3_CHECK(m.read(0x60080040u, 4, v, false) && v == 0x4f54400au); /* DWC2 GSNPSID */
    S3_CHECK(m.write(0x60080010u, 4, 1u) && m.read(0x60080010u, 4, v, false) && (v & 0x80000001u) == 0x80000000u);
    S3_CHECK(m.read(0x60031004u, 4, v, false) && v == 0x09001b00u); /* RWBLE v9 BLE_VERSION_REG */
    S3_CHECK(m.write(0x6003101cu, 4, 0x80000000u) && m.read(0x6003101cu, 4, v, false) && !(v & 0x80000000u));
    S3_CHECK(m.write(0x60031210u, 4, 0x1234u) && m.read(0x60031210u, 4, v, false) &&
             ((v >> 18) << 2) == 0x1000u && (v & 0x3ffffu) == 0x1234u);
    return true;
}

struct S3CaptureAir : public Esp8266WifiDma::Air {
    std::vector<Bytes> frames;
    bool ack;
    S3CaptureAir() : ack(true) {}
    virtual bool transmit(const Esp8266WifiDma::Frame &frame) {
        frames.push_back(frame.bytes);
        return ack;
    }
};

void write_guest_bytes(EspMachine &m, u32 addr, const Bytes &data)
{
    for (size_t i = 0; i < data.size(); ++i)
        m.write(addr + (u32)i, 1, (u8)data[i]);
}

Bytes read_guest_bytes(EspMachine &m, u32 addr, size_t len)
{
    Bytes out(len, '\0');
    for (size_t i = 0; i < len; ++i) {
        u32 b = 0;
        m.read(addr + (u32)i, 1, b, false);
        out[i] = (char)(b & 0xffu);
    }
    return out;
}

bool test_wifi_dma_wpa2_and_radio()
{
    EspMachine m(esp::CHIP_ESP32S3);
    Bytes code;
    emit24(code, 0x007000u); /* WAITI 0 */
    code.resize(16, '\0');
    S3_CHECK(load_s3_program(m, code, 0x40374000u));

    /* 1. RF synthesizer (0x6000e0c4 -> 0x6000e170[23:17]) & HT20/HT40 primary channel decode. */
    u32 v = 0;
    EspMachine::WifiRadioState radio;
    S3_CHECK(m.write(0x6000e0c4u, 4, (37u << 1) | 0x100u)); /* 2437 MHz = channel 6 */
    S3_CHECK(m.read(0x6000e170u, 4, v, false) && ((v >> 17) & 0x7fu) == 37u);
    S3_CHECK(m.wifi_radio_state(radio) && radio.pll_enabled && radio.digital_rx_enabled &&
             radio.frequency_khz == 2437000u && radio.channel == 6u);

    /* HT40 secondary-above: center 2447 MHz -> primary channel 6 */
    S3_CHECK(m.write(0x6002600cu, 4, 4u));
    S3_CHECK(m.write(0x60033400u, 4, 3u));
    S3_CHECK(m.write(0x6000e0c4u, 4, (47u << 1) | 0x100u));
    S3_CHECK(m.wifi_radio_state(radio) && radio.channel == 6u);

    /* HT40 secondary-below: center 2427 MHz -> primary channel 6 */
    S3_CHECK(m.write(0x60033400u, 4, 0u));
    S3_CHECK(m.write(0x6000e0c4u, 4, (27u << 1) | 0x100u));
    S3_CHECK(m.wifi_radio_state(radio) && radio.channel == 6u);

    /* Return to HT20 channel 1 (2412 MHz) */
    S3_CHECK(m.write(0x6002600cu, 4, 0u));
    S3_CHECK(m.write(0x6000e0c4u, 4, (12u << 1) | 0x100u));
    S3_CHECK(m.wifi_radio_state(radio) && radio.channel == 1u);

    /* 2. Configure STA MAC 02:00:00:00:00:53 at 0x60033040..0x60033064 & RX DMA ring. */
    S3_CHECK(m.write(0x60033040u, 4, 0x00000002u));
    S3_CHECK(m.write(0x60033044u, 4, 0x00005300u));
    S3_CHECK(m.write(0x60033064u, 4, 0x0001ffffu));
    S3_CHECK(m.write(0x60033c34u, 4, 0x19a879e0u)); /* WDEV INT_ENA (includes 0x4000 RX & 0x80 TX) */

    /* Two RX descriptors at 0x3fc92000 and 0x3fc92010 (capacity 0x400 each). */
    S3_CHECK(m.write(0x3fc92000u, 4, 0x80000400u));
    S3_CHECK(m.write(0x3fc92004u, 4, 0x3fc92100u));
    S3_CHECK(m.write(0x3fc92008u, 4, 0x3fc92010u));
    S3_CHECK(m.write(0x3fc92010u, 4, 0x80000400u));
    S3_CHECK(m.write(0x3fc92014u, 4, 0x3fc92600u));
    S3_CHECK(m.write(0x3fc92018u, 4, 0x3fc92000u));
    S3_CHECK(m.write(0x60033088u, 4, 0x3fc92000u));
    S3_CHECK(m.write(0x60033084u, 4, 0x80000000u)); /* rx_enable */

    S3CaptureAir air;
    S3_CHECK(m.set_wifi_air(&air));

    /* 3. Open 802.11 Probe Request TX on queue 2 (0x60033cf8, PLCP1 0x60034260). */
    Bytes probe_req(26, '\0');
    probe_req[0] = 0x40; /* Probe Request */
    memset(&probe_req[4], 0xff, 6);
    memcpy(&probe_req[10], "\x02\x00\x00\x00\x00\x53", 6);
    memset(&probe_req[16], 0xff, 6);
    probe_req[24] = 0; probe_req[25] = 0; /* wildcard SSID IE */
    Bytes tx_buf = probe_req + Bytes(4, '\0'); /* +4 bytes FCS reservation */
    write_guest_bytes(m, 0x3fc93000u, tx_buf);
    S3_CHECK(m.write(0x3fc92800u, 4, 0xc0000000u | ((u32)tx_buf.size() << 12) | 0x100u));
    S3_CHECK(m.write(0x3fc92804u, 4, 0x3fc93000u));
    S3_CHECK(m.write(0x3fc92808u, 4, 0u));
    S3_CHECK(m.write(0x600342f8u - 76u * 2u, 4, (11u << 12) | (u32)tx_buf.size())); /* 6 Mbps OFDM */
    S3_CHECK(m.write(0x60033d08u - 8u * 2u, 4, 0xc0092800u));
    m.run(8); /* WAITI advances clock across TX airtime */
    S3_CHECK(air.frames.size() == 1 && air.frames[0] == probe_req);
    S3_CHECK(m.wifi_transmissions() == 1);
    /* ESP-IDF lmacProcessTxComplete reads hal_mac_get_txq_state(2): CB0,
     * then clears through CAC. CA8 is a separate queue-state register. */
    S3_CHECK(m.read(0x60033cb0u, 4, v, false) && v == (1u << 2));
    S3_CHECK(m.read(0x60033ca8u, 4, v, false) && v == 0u);
    S3_CHECK(m.read(0x60033c3cu, 4, v, false) && (v & 0x80u) != 0);
    S3_CHECK(m.read(0x600c218cu, 4, v, false) && (v & 1u) != 0); /* WIFI_MAC_INTR source 0 */
    S3_CHECK(m.write(0x60033ca4u, 4, 1u << 2));
    S3_CHECK(m.write(0x60033cacu, 4, 1u << 1));
    S3_CHECK(m.write(0x60033cb0u, 4, 0u));
    S3_CHECK(m.read(0x60033cb0u, 4, v, false) && v == (1u << 2));
    S3_CHECK(m.write(0x60033cacu, 4, 1u << 2));
    S3_CHECK(m.read(0x60033cb0u, 4, v, false) && v == 0u);
    S3_CHECK(m.read(0x60033cacu, 4, v, false) && v == 0u);
    S3_CHECK(m.read(0x60033c3cu, 4, v, false) && (v & 0x80u) != 0);
    S3_CHECK(m.write(0x60033c40u, 4, 0x80u));
    S3_CHECK(m.read(0x60033c3cu, 4, v, false) && (v & 0x80u) == 0);

    /* 4. Open 802.11 Probe Response RX -> 48-byte wifi_pkt_rx_ctrl_t header + frame + FCS. */
    Bytes probe_resp(38, '\0');
    probe_resp[0] = 0x50;
    memcpy(&probe_resp[4], "\x02\x00\x00\x00\x00\x53", 6);
    memcpy(&probe_resp[10], "\x02\x00\x00\x00\x00\x01", 6);
    memcpy(&probe_resp[16], "\x02\x00\x00\x00\x00\x01", 6);
    probe_resp[36] = 0; probe_resp[37] = 0;
    Esp8266WifiDma::RxInfo rx_info;
    rx_info.rate = 11;
    rx_info.channel = 1;
    rx_info.rssi_dbm = -42;
    rx_info.noise_floor_dbm = -95;
    std::string err;
    S3_CHECK(m.receive_wifi(probe_resp, rx_info, &err) == Esp8266WifiDma::RX_ACCEPTED);
    S3_CHECK(m.wifi_receptions() == 1);
    S3_CHECK(m.read(0x60033c3cu, 4, v, false) && (v & 0x4000u) != 0);
    S3_CHECK(m.read(0x3fc92000u, 4, v, false) && (v & 0xc0000000u) == 0x40000000u &&
             ((v >> 12) & 0xfffu) == 48u + probe_resp.size() + 4u);
    const Bytes rx_raw = read_guest_bytes(m, 0x3fc92100u, 48u + probe_resp.size() + 4u);
    S3_CHECK((s8)rx_raw[0] == -42);
    S3_CHECK(((rd32le(&rx_raw[0]) >> 8) & 0x1fu) == 11u);
    S3_CHECK((rd32le(&rx_raw[0]) & 0x30000000u) == 0x10000000u);
    S3_CHECK(((rd32le(&rx_raw[8]) >> 16) & 0xfu) == 1u);
    S3_CHECK((s8)rx_raw[20] == -95);
    S3_CHECK((rd32le(&rx_raw[44]) & 0xfffu) == probe_resp.size() + 4u);
    S3_CHECK(rx_raw.substr(48, probe_resp.size()) == probe_resp);
    S3_CHECK(rd32le(&rx_raw[48 + probe_resp.size()]) == esp_wifi_frame::fcs(probe_resp));
    S3_CHECK(m.write(0x60033c40u, 4, 0x4000u));

    /* 5. Hardware WPA2-CCMP key slot 0 (0x60034400) TX encrypt & RX decrypt. */
    const Bytes tk = H("000102030405060708090a0b0c0d0e0f");
    S3_CHECK(m.write(0x60034400u, 4, 0x00000002u)); /* peer 02:00:00:00:00:01 */
    S3_CHECK(m.write(0x60034404u, 4, 0x00000100u | (3u << 18) | (2u << 21))); /* cipher=3 CCMP, match=2, iface=0, key_id=0 */
    for (unsigned i = 0; i < 4u; ++i)
        S3_CHECK(m.write(0x60034408u + i * 4u, 4, rd32le(tk.data() + i * 4u)));
    S3_CHECK(m.write(0x60033814u, 4, 1u));
    S3_CHECK(m.write(0x60033800u, 4, 0x00010103u));

    Bytes ccmp_hdr(24, '\0');
    ccmp_hdr[0] = 0x08; ccmp_hdr[1] = 0x41; /* Protected Data ToDS */
    memcpy(&ccmp_hdr[4], "\x02\x00\x00\x00\x00\x01", 6);
    memcpy(&ccmp_hdr[10], "\x02\x00\x00\x00\x00\x53", 6);
    memcpy(&ccmp_hdr[16], "\x02\x00\x00\x00\x00\x01", 6);
    Bytes iv(8, '\0'); iv[0] = 1; iv[3] = 0x20; /* PN=1, ExtIV=1, KeyID=0 */
    const Bytes msg = "S3-WPA2-OK";
    const Bytes prepared = ccmp_hdr + iv + msg + Bytes(8, '\0') + Bytes(4, '\0');
    write_guest_bytes(m, 0x3fc93200u, prepared);
    S3_CHECK(m.write(0x3fc92820u, 4, 0xc0000000u | ((u32)prepared.size() << 12) | 0x100u));
    S3_CHECK(m.write(0x3fc92824u, 4, 0x3fc93200u));
    S3_CHECK(m.write(0x3fc92828u, 4, 0u));
    S3_CHECK(m.write(0x600342f8u, 4, (11u << 12) | (u32)prepared.size()));
    S3_CHECK(m.write(0x60033d08u, 4, 0xc0092820u));
    m.run(8);
    S3_CHECK(air.frames.size() == 2);
    Bytes tx_plain;
    S3_CHECK(wpa2_ccmp::decrypt(tk, air.frames[1], tx_plain));
    S3_CHECK(tx_plain.substr(24) == msg);

    /* Downlink CCMP RX decrypt into second descriptor (0x3fc92010 -> 0x3fc92600). */
    Bytes dl_plain(24, '\0');
    dl_plain[0] = 0x08; dl_plain[1] = 0x02; /* FromDS */
    memcpy(&dl_plain[4], "\x02\x00\x00\x00\x00\x53", 6);
    memcpy(&dl_plain[10], "\x02\x00\x00\x00\x00\x01", 6);
    memcpy(&dl_plain[16], "\x02\x00\x00\x00\x00\x01", 6);
    dl_plain += "PONG-S3";
    Bytes dl_wire;
    S3_CHECK(wpa2_ccmp::encrypt(tk, dl_plain, 7ull, 0u, dl_wire));
    S3_CHECK(m.receive_wifi(dl_wire, rx_info, &err) == Esp8266WifiDma::RX_ACCEPTED);
    const Bytes dl_dma = read_guest_bytes(m, 0x3fc92600u + 48u + 24u + 8u, 7u);
    S3_CHECK(dl_dma == "PONG-S3");
    return true;
}

bool test_rsa_register_reset()
{
    EspMachine m(esp::CHIP_ESP32S3);
    Esp32s3Interrupts irq(m.cpu());
    esp32s3_crypto::Registers regs;
    const u32 before = 0x6003bffcu, after = 0x6003c834u;
    regs[before] = 0x12345678u;
    regs[after] = 0x87654321u;
    for (u32 address = 0x6003c000u; address <= 0x6003c830u; address += 4u)
        regs[address] = address;

    esp32s3_crypto::reset_rsa(regs, irq);
    S3_CHECK(regs.size() == 2u);
    S3_CHECK(regs.find(before) != regs.end() && regs.find(before)->second == 0x12345678u);
    S3_CHECK(regs.find(after) != regs.end() && regs.find(after)->second == 0x87654321u);

    /* Resetting an already empty RSA bank must preserve both neighbours. */
    esp32s3_crypto::reset_rsa(regs, irq);
    S3_CHECK(regs.size() == 2u);
    S3_CHECK(regs.find(before) != regs.end() && regs.find(before)->second == 0x12345678u);
    S3_CHECK(regs.find(after) != regs.end() && regs.find(after)->second == 0x87654321u);
    return true;
}

/* USB Serial/JTAG, host to device: a host is flow-controlled - what the device has not read
   yet waits on the host's side and none of it is lost, however much the host wrote at once. */
bool test_usb_serial_host_keeps_unread_bytes()
{
    EspMachine m(esp::CHIP_ESP32S3);
    Bytes sent;
    for (unsigned i = 0; i < 700u; ++i) sent.push_back((u8)(i * 7u + 3u));
    m.receive_usb_serial(sent);
    u32 v = 0;
    for (unsigned i = 0; i < 700u; ++i) {
        S3_CHECK(m.read(0x60038004u, 4, v, false) && (v & 4u) != 0); /* data available */
        S3_CHECK(m.read(0x60038000u, 4, v, false) && v == (u32)(u8)sent[i]);
    }
    S3_CHECK(m.read(0x60038004u, 4, v, false) && (v & 4u) == 0); /* all of it read, nothing more */
    return true;
}

/* The console is UART0 until the USB Serial/JTAG port prints. Firmware reaches UART0 through
   its FIFO register, by word or by byte; the ROM's putc is not the only way in. */
bool test_uart0_fifo_reaches_console()
{
    EspMachine m(esp::CHIP_ESP32S3);
    S3_CHECK(m.write(0x60000000u, 4, 'X') && m.write(0x60000000u, 1, 'Y'));
    S3_CHECK(m.uart(0) == "XY" && m.uart_output(0) == "XY");
    S3_CHECK(m.write(0x60010000u, 4, 'q') && m.uart(0) == "XY" && m.uart(1) == "q"); /* UART1 is not it */
    S3_CHECK(m.write(0x60038000u, 4, 'u')); /* the USB port prints: the console is its stream now */
    S3_CHECK(m.write(0x60000000u, 4, 'Z'));
    S3_CHECK(m.uart(0) == "XYu" && m.uart_output(0) == "XYZ");
    return true;
}

void capture_console(void *context, int port, u8 byte)
{
    if (port == 0) ((Bytes *)context)->push_back((char)byte);
}

/* The same through the backend, as the command line and the desktop UI drive the chip: what
   the host types reaches the USB Serial/JTAG port once - also when the firmware enabled that
   port's receive interrupt - and what the firmware writes to the UART0 FIFO is on the console. */
bool test_backend_console_input_and_output()
{
    Bytes code(16, '\0');
    wr32le(&code[0], 0x60038010u);  /* USB Serial/JTAG INT_ENA */
    wr32le(&code[4], 0x60038004u);  /* EP1_CONF: bit 2, a received byte is waiting */
    wr32le(&code[8], 0x60038000u);  /* EP1: that byte */
    wr32le(&code[12], 0x60000000u); /* UART0 FIFO */
    emit_l32r(code, 3, 0);
    emit24(code, 0x04a022u); /* MOVI a2,4 */
    emit24(code, 0x006322u); /* S32I a2,a3,0: enable the receive interrupt */
    emit_l32r(code, 4, 4);
    emit_l32r(code, 5, 8);
    emit_l32r(code, 6, 12);
    const u32 loop = (u32)code.size();
    emit24(code, 0x002422u); /* L32I a2,a4,0 */
    emit24(code, 0x042220u); /* EXTUI a2,a2,2,1 */
    emit24(code, 0x000216u | (((loop - ((u32)code.size() + 4u)) & 0xfffu) << 12)); /* BEQZ a2,loop */
    emit24(code, 0x002522u); /* L32I a2,a5,0: take the byte from the USB port */
    emit24(code, 0x006622u); /* S32I a2,a6,0: print it on UART0 */
    emit24(code, 0x000006u | (((loop - ((u32)code.size() + 4u)) & 0x3ffffu) << 6)); /* J loop */

    const std::string path = make_temp_file("esp32s3_console_", ".bin");
    S3_CHECK(write_file(path, make_s3_image(0x40374010u, 0x40374000u, code, true)));
    BuildOptions options;
    options.chip = "ESP32-S3";
    options.only_uart = true;
    std::string error;
    EmulatorBackend *backend = build_backend(path, options, 0, &error);
    remove_file(path);
    S3_CHECK(backend != 0);
    Bytes console;
    backend->set_uart_sink(capture_console, &console);
    const std::string old_limit = env_get("EMU_MAX_INSNS");
    env_set("EMU_MAX_INSNS", "1024"); /* past the interrupt enable, into the polling loop */
    backend->run();
    const bool fed = backend->feed_uart(0, "abc");
    env_set("EMU_MAX_INSNS", "2048");
    backend->run();
    env_set("EMU_MAX_INSNS", old_limit.empty() ? 0 : old_limit.c_str());
    const BackendStatus status = backend->status();
    delete backend;
    S3_CHECK(fed && !status.faulted && status.instructions == 2048u);
    S3_CHECK(console == "abc");
    return true;
}

bool test_aes_sha_and_rsa_accelerators()
{
    EspMachine m(esp::CHIP_ESP32S3);
    Bytes code;
    emit24(code, 0x007000u);
    code.resize(16, '\0');
    S3_CHECK(load_s3_program(m, code, 0x40374000u));
    u32 v = 0;

    /* 1. AES-256 PIO (NIST FIPS 197 Appendix C.3). */
    const Bytes k256 = H("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f");
    const Bytes pt = H("00112233445566778899aabbccddeeff");
    const Bytes ct_expected = H("8ea2b7ca516745bfeafc49904b496089");
    for (unsigned i = 0; i < 8u; ++i)
        S3_CHECK(m.write(0x6003a000u + i * 4u, 4, rd32le(k256.data() + i * 4u)));
    for (unsigned i = 0; i < 4u; ++i)
        S3_CHECK(m.write(0x6003a020u + i * 4u, 4, rd32le(pt.data() + i * 4u)));
    S3_CHECK(m.write(0x6003a090u, 4, 0u)); /* DMA_ENABLE = 0 */
    S3_CHECK(m.write(0x6003a040u, 4, 2u)); /* AES-256 encrypt */
    S3_CHECK(m.write(0x6003a048u, 4, 1u)); /* TRIGGER */
    S3_CHECK(m.read(0x6003a04cu, 4, v, false) && v == 0u);
    Bytes pio_out(16, '\0');
    for (unsigned i = 0; i < 4u; ++i) {
        S3_CHECK(m.read(0x6003a030u + i * 4u, 4, v, false));
        wr32le(&pio_out[i * 4u], v);
    }
    S3_CHECK(pio_out == ct_expected);

    /* Decrypt back via PIO */
    for (unsigned i = 0; i < 4u; ++i)
        S3_CHECK(m.write(0x6003a020u + i * 4u, 4, rd32le(pio_out.data() + i * 4u)));
    S3_CHECK(m.write(0x6003a040u, 4, 6u)); /* AES-256 decrypt */
    S3_CHECK(m.write(0x6003a048u, 4, 1u));
    for (unsigned i = 0; i < 4u; ++i) {
        S3_CHECK(m.read(0x6003a030u + i * 4u, 4, v, false));
        wr32le(&pio_out[i * 4u], v);
    }
    S3_CHECK(pio_out == pt);

    /* 2. AES-128 GDMA CBC & CTR (GDMA CH1: cbase = 0x6003f0c0, PERI_SEL = 6, IRQ 77). */
    const Bytes k128 = H("2b7e151628aed2a6abf7158809cf4f3c");
    const Bytes iv0  = H("000102030405060708090a0b0c0d0e0f");
    const Bytes cbc_pt = H("6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e51");
    const Bytes cbc_ct = H("7649abac8119b246cee98e9b12e9197d5086cb9b507219ee95db113a917678b2");

    for (unsigned i = 0; i < 4u; ++i) {
        S3_CHECK(m.write(0x6003a000u + i * 4u, 4, rd32le(k128.data() + i * 4u)));
        S3_CHECK(m.write(0x6003a050u + i * 4u, 4, rd32le(iv0.data() + i * 4u)));
    }
    write_guest_bytes(m, 0x3fc94100u, cbc_pt);
    S3_CHECK(m.write(0x3fc94000u, 4, 0xc0000000u | (32u << 12) | 32u));
    S3_CHECK(m.write(0x3fc94004u, 4, 0x3fc94100u));
    S3_CHECK(m.write(0x3fc94008u, 4, 0u));
    S3_CHECK(m.write(0x3fc94010u, 4, 0x80000000u | 32u));
    S3_CHECK(m.write(0x3fc94014u, 4, 0x3fc94200u));
    S3_CHECK(m.write(0x3fc94018u, 4, 0u));

    S3_CHECK(m.write(0x6003f0c0u + 0x48u, 4, 6u)); /* IN_PERI_SEL = AES (6) */
    S3_CHECK(m.write(0x6003f0c0u + 0xa8u, 4, 6u)); /* OUT_PERI_SEL = AES (6) */
    S3_CHECK(m.write(0x6003f0c0u + 0x80u, 4, (1u << 22) | 0x94000u)); /* OUTLINK_START */
    S3_CHECK(m.write(0x6003f0c0u + 0x20u, 4, (1u << 22) | 0x94010u)); /* INLINK_START */
    /* Before AES_TRIGGER, output descriptor must still be owned by DMA! */
    S3_CHECK(m.read(0x3fc94010u, 4, v, false) && (v & 0x80000000u) != 0);

    S3_CHECK(m.write(0x6003a0b0u, 4, 1u)); /* AES_INT_ENA */
    S3_CHECK(m.write(0x6003a040u, 4, 0u)); /* AES-128 encrypt */
    S3_CHECK(m.write(0x6003a094u, 4, 1u)); /* BLOCK_MODE = CBC */
    S3_CHECK(m.write(0x6003a098u, 4, 2u)); /* BLOCK_NUM = 2 */
    S3_CHECK(m.write(0x6003a090u, 4, 1u)); /* DMA_ENABLE = 1 */
    S3_CHECK(m.write(0x6003a048u, 4, 1u)); /* TRIGGER */

    S3_CHECK(m.read(0x6003a04cu, 4, v, false) && v == 2u); /* AES_STATE_DONE */
    S3_CHECK(m.read(0x3fc94010u, 4, v, false) && (v & 0x80000000u) == 0 && (v & 0x40000000u) != 0);
    S3_CHECK(read_guest_bytes(m, 0x3fc94200u, 32u) == cbc_ct);
    S3_CHECK(m.read(0x600c2194u, 4, v, false) && (v & (1u << (77 - 64))) != 0); /* AES_INT (77) */
    S3_CHECK(m.write(0x6003a0acu, 4, 1u)); /* AES_INT_CLEAR */
    S3_CHECK(m.write(0x6003a0b8u, 4, 0u)); /* AES_DMA_EXIT */
    S3_CHECK(m.read(0x6003a04cu, 4, v, false) && v == 0u); /* AES_STATE_IDLE */

    /* 3. SHA-512 & SHA-384 GDMA (PERI_SEL = 7, IRQ 78) + SHA-512/t (t=256). */
    Bytes sha_blk(128, '\0');
    memcpy(&sha_blk[0], "abc", 3);
    sha_blk[3] = (char)0x80;
    sha_blk[127] = 24;
    write_guest_bytes(m, 0x3fc94400u, sha_blk);
    S3_CHECK(m.write(0x3fc94300u, 4, 0xc0000000u | (128u << 12) | 128u));
    S3_CHECK(m.write(0x3fc94304u, 4, 0x3fc94400u));
    S3_CHECK(m.write(0x3fc94308u, 4, 0u));

    S3_CHECK(m.write(0x6003f0c0u + 0xa8u, 4, 7u)); /* OUT_PERI_SEL = SHA (7) */
    S3_CHECK(m.write(0x6003f0c0u + 0x80u, 4, (1u << 22) | 0x94300u));
    S3_CHECK(m.write(0x6003b028u, 4, 1u)); /* SHA_INT_ENA */
    S3_CHECK(m.write(0x6003b00cu, 4, 1u)); /* SHA_BLOCK_NUM = 1 */
    S3_CHECK(m.write(0x6003b000u, 4, 4u)); /* SHA2_512 */
    S3_CHECK(m.write(0x6003b01cu, 4, 1u)); /* SHA_DMA_START */
    S3_CHECK(m.read(0x600c2194u, 4, v, false) && (v & (1u << (78 - 64))) != 0); /* SHA_INT (78) */
    Bytes s512_out(64, '\0');
    for (unsigned i = 0; i < 16u; ++i) {
        S3_CHECK(m.read(0x6003b040u + i * 4u, 4, v, false));
        wr32le(&s512_out[i * 4u], v);
    }
    S3_CHECK(s512_out == sha512("abc"));
    S3_CHECK(m.write(0x6003b024u, 4, 1u)); /* SHA_CLEAR_IRQ */

    /* SHA-512/t (t = 256 -> "256" + 0x80 = 0x32353680, len = 0x58) on "abc". */
    S3_CHECK(m.write(0x6003b004u, 4, 0x32353680u));
    S3_CHECK(m.write(0x6003b008u, 4, 0x58u));
    S3_CHECK(m.write(0x6003b000u, 4, 7u)); /* SHA2_512T */
    S3_CHECK(m.write(0x6003b010u, 4, 1u)); /* SHA_START initializes IV */
    S3_CHECK(m.write(0x6003f0c0u + 0x80u, 4, (1u << 22) | 0x94300u));
    S3_CHECK(m.write(0x6003b00cu, 4, 1u));
    S3_CHECK(m.write(0x6003b020u, 4, 1u)); /* SHA_DMA_CONTINUE hashes block */
    Bytes s512_256(32, '\0');
    for (unsigned i = 0; i < 8u; ++i) {
        S3_CHECK(m.read(0x6003b040u + i * 4u, 4, v, false));
        wr32le(&s512_256[i * 4u], v);
    }
    S3_CHECK(s512_256 == H("53048e2681941ef99b2e29b76b4c7dabe4c2d0c634fc6d46e0e2f13107e7af23"));

    /* 4. RSA / MPI (0x6003c000, IRQ 76): MULT, failover MOD_MULT, and RSA MODEXP round-trip. */
    S3_CHECK(m.read(0x6003c808u, 4, v, false) && v == 1u); /* RSA_QUERY_CLEAN == 1 */

    /* 4a. MULT: 64-bit * 64-bit -> 128-bit (X in X[0..1], Y in Z[2..3], length = 3). */
    S3_CHECK(m.write(0x6003c600u, 4, 0x89abcdefu));
    S3_CHECK(m.write(0x6003c604u, 4, 0x01234567u));
    S3_CHECK(m.write(0x6003c208u, 4, 0xfedcba98u));
    S3_CHECK(m.write(0x6003c20cu, 4, 0x76543210u));
    S3_CHECK(m.write(0x6003c804u, 4, 3u)); /* 4 words result */
    S3_CHECK(m.write(0x6003c82cu, 4, 1u)); /* RSA_INTERRUPT_REG = 1 */
    S3_CHECK(m.write(0x6003c814u, 4, 1u)); /* RSA_MULT_START */
    S3_CHECK(m.read(0x6003c818u, 4, v, false) && v == 1u);
    S3_CHECK(m.read(0x600c2194u, 4, v, false) && (v & (1u << (76 - 64))) != 0); /* RSA_INT (76) */
    u32 p0 = 0, p1 = 0, p2 = 0, p3 = 0;
    S3_CHECK(m.read(0x6003c200u, 4, p0, false) && m.read(0x6003c204u, 4, p1, false) &&
             m.read(0x6003c208u, 4, p2, false) && m.read(0x6003c20cu, 4, p3, false));
    /* 0x0123456789abcdef * 0x76543210fedcba98 == 0x0086a1c97652e6a8_9252c268ad05ebe8 */
    S3_CHECK(p0 == 0xad05ebe8u && p1 == 0x9252c268u && p2 == 0x7652e6a8u && p3 == 0x0086a1c9u);
    S3_CHECK(m.write(0x6003c81cu, 4, 1u)); /* CLEAR_INTERRUPT */
    /* 0x818 is the accelerator's idle flag (0 busy, 1 idle), not the interrupt: clearing the
       interrupt - as a driver's handler does - lowers the interrupt line and leaves the
       accelerator idle. A driver that then polls 0x818 for the result must not wait forever. */
    S3_CHECK(m.read(0x6003c818u, 4, v, false) && v == 1u);
    S3_CHECK(m.read(0x600c2194u, 4, v, false) && (v & (1u << (76 - 64))) == 0);

    /* 4b. Failover MOD_MULT (M = 2^128 - 1, Mprime = 1, Rinv = 1): same 128-bit product! */
    for (unsigned i = 0; i < 4u; ++i) {
        S3_CHECK(m.write(0x6003c000u + i * 4u, 4, 0xffffffffu));
        S3_CHECK(m.write(0x6003c200u + i * 4u, 4, i == 0u ? 1u : 0u));
        S3_CHECK(m.write(0x6003c400u + i * 4u, 4, 0u));
        S3_CHECK(m.write(0x6003c600u + i * 4u, 4, 0u));
    }
    S3_CHECK(m.write(0x6003c600u, 4, 0x89abcdefu) && m.write(0x6003c604u, 4, 0x01234567u));
    S3_CHECK(m.write(0x6003c400u, 4, 0xfedcba98u) && m.write(0x6003c404u, 4, 0x76543210u));
    S3_CHECK(m.write(0x6003c800u, 4, 1u)); /* Mprime = 1 */
    S3_CHECK(m.write(0x6003c804u, 4, 3u)); /* 4 words */
    S3_CHECK(m.write(0x6003c810u, 4, 1u)); /* RSA_MOD_MULT_START */
    S3_CHECK(m.read(0x6003c200u, 4, p0, false) && m.read(0x6003c204u, 4, p1, false) &&
             m.read(0x6003c208u, 4, p2, false) && m.read(0x6003c20cu, 4, p3, false));
    S3_CHECK(p0 == 0xad05ebe8u && p1 == 0x9252c268u && p2 == 0x7652e6a8u && p3 == 0x0086a1c9u);

    /* A product equal to the modulus must reduce to zero, including when
     * leading zero limbs are present. For M = 15, R^2 mod M = 1 for both
     * R = 2^32 and 2^64, and -15^(-1) mod 2^32 = 0x11111111. */
    for (unsigned words = 1u; words <= 2u; ++words) {
        for (unsigned i = 0; i < words; ++i) {
            S3_CHECK(m.write(0x6003c000u + i * 4u, 4, i == 0u ? 15u : 0u));
            S3_CHECK(m.write(0x6003c200u + i * 4u, 4, i == 0u ? 1u : 0u));
            S3_CHECK(m.write(0x6003c400u + i * 4u, 4, i == 0u ? 5u : 0u));
            S3_CHECK(m.write(0x6003c600u + i * 4u, 4, i == 0u ? 3u : 0u));
        }
        S3_CHECK(m.write(0x6003c800u, 4, 0x11111111u));
        S3_CHECK(m.write(0x6003c804u, 4, words - 1u));
        S3_CHECK(m.write(0x6003c810u, 4, 1u));
        for (unsigned i = 0; i < words; ++i)
            S3_CHECK(m.read(0x6003c200u + i * 4u, 4, v, false) && v == 0u);
    }

    /* 4c. 64-bit RSA MODEXP round-trip:
     * p = 4294967311 (0x10000000f), q = 4294967357 (0x10000003d) ->
     * M = p * q = 0x1_0000004c_00000393 (3 words, R = 2^96)
     * e = 65537, d = e^(-1) mod (p-1)(q-1) = 0x023cfdc3_a7de5829
     * R^2 mod M (2^192 mod M) = 0x00000000_bd41cfc4_1788fa78, Mprime = -M[0]^(-1) mod 2^32 = 0x15436d65. */
    const u32 rsa_m[3]  = {0x00000393u, 0x0000004cu, 0x00000001u};
    const u32 rsa_rb[3] = {0x1788fa78u, 0xbd41cfc4u, 0x00000000u};
    const u32 rsa_e[3]  = {65537u, 0u, 0u};
    const u32 rsa_d[3]  = {0xa7de5829u, 0x023cfdc3u, 0u};
    const u32 msg_in[3] = {0xdeadbeefu, 0x12345678u, 0u};
    const u32 mprime    = 0x15436d65u;

    for (unsigned i = 0; i < 3u; ++i) {
        S3_CHECK(m.write(0x6003c000u + i * 4u, 4, rsa_m[i]));
        S3_CHECK(m.write(0x6003c200u + i * 4u, 4, rsa_rb[i]));
        S3_CHECK(m.write(0x6003c400u + i * 4u, 4, rsa_e[i]));
        S3_CHECK(m.write(0x6003c600u + i * 4u, 4, msg_in[i]));
    }
    S3_CHECK(m.write(0x6003c800u, 4, mprime));
    S3_CHECK(m.write(0x6003c804u, 4, 2u)); /* 3 words */
    S3_CHECK(m.write(0x6003c80cu, 4, 1u)); /* MODEXP: c = msg^e mod M */
    u32 cipher[3] = {0};
    for (unsigned i = 0; i < 3u; ++i) S3_CHECK(m.read(0x6003c200u + i * 4u, 4, cipher[i], false));
    S3_CHECK(cipher[0] == 0x26e42182u && cipher[1] == 0x011bd5aau && cipher[2] == 0u);

    /* Decrypt: c^d mod M == msg_in */
    for (unsigned i = 0; i < 3u; ++i) {
        S3_CHECK(m.write(0x6003c200u + i * 4u, 4, rsa_rb[i]));
        S3_CHECK(m.write(0x6003c400u + i * 4u, 4, rsa_d[i]));
        S3_CHECK(m.write(0x6003c600u + i * 4u, 4, cipher[i]));
    }
    S3_CHECK(m.write(0x6003c80cu, 4, 1u));
    u32 plain[3] = {0};
    for (unsigned i = 0; i < 3u; ++i) S3_CHECK(m.read(0x6003c200u + i * 4u, 4, plain[i], false));
    S3_CHECK(plain[0] == msg_in[0] && plain[1] == msg_in[1] && plain[2] == msg_in[2]);
    return true;
}
} // namespace

/* An I2C target that acknowledges one 7-bit address and returns 0xa5. */
struct OneTarget : public Esp32I2c::Bus {
    unsigned address_;
    explicit OneTarget(unsigned address) : address_(address) {}
    void start(bool, u64) {}
    bool address(unsigned address, bool, bool, u64) { return address == address_; }
    bool write(u8, u64) { return true; }
    u8 read(bool, u64) { return 0xa5; }
    void stop(u64) {}
};

bool i2c_probe(EspMachine &m, u8 address, u32 &raw)
{
    if (!m.write(0x60013018u, 4, (1u << 12) | (1u << 13))) return false; /* RX/TX FIFO reset */
    if (!m.write(0x60013024u, 4, 0x3fffu)) return false;                  /* INT_CLR */
    if (!m.write(0x6001301cu, 4, (u32)address << 1)) return false;        /* address byte, write */
    if (!m.write(0x60013058u, 4, 6u << 11)) return false;                 /* RSTART */
    if (!m.write(0x6001305cu, 4, (1u << 11) | (1u << 8) | 1u)) return false; /* WRITE 1, ack check */
    if (!m.write(0x60013060u, 4, 2u << 11)) return false;                 /* STOP */
    if (!m.write(0x60013028u, 4, (1u << 10) | (1u << 7))) return false;   /* NACK | TRANS_COMPLETE */
    if (!m.write(0x60013004u, 4, (1u << 11) | (1u << 5))) return false;   /* CONF_UPGATE | TRANS_START */
    return m.read(0x60013020u, 4, raw, false);
}

bool spimem1_user(EspMachine &m, u32 user, u32 command, u32 address, u32 mosi_bits, u32 miso_bits)
{
    return m.write(0x60002034u, 4, 1u) &&                      /* MISC: CS0 off, CS1 on */
           m.write(0x60002018u, 4, user) &&
           m.write(0x60002020u, 4, (15u << 28) | command) &&   /* 16-bit command phase */
           m.write(0x60002004u, 4, address) &&
           m.write(0x60002024u, 4, mosi_bits ? mosi_bits - 1 : 0) &&
           m.write(0x60002028u, 4, miso_bits ? miso_bits - 1 : 0) &&
           m.write(0x60002000u, 4, 1u << 18);                  /* CMD: USR */
}

bool test_s3_board_peripherals()
{
    EspMachine m(esp::CHIP_ESP32S3);
    S3_CHECK(m.set_psram_size(0x800000));
    Bytes code;
    emit24(code, 0xffff06u); /* J . (offset -4) */
    code.resize(16, '\0');
    S3_CHECK(load_s3_program(m, code, 0x40374000u));
    u32 v = 0;

    /* I2C: nothing on the bus NACKs the address; an attached target ACKs it. */
    S3_CHECK(i2c_probe(m, 0x20, v) && (v & (1u << 10)) && !(v & (1u << 7)));
    S3_CHECK(m.read(0x600c2190u, 4, v, false) && (v & (1u << (42 - 32))) != 0);
    S3_CHECK(m.read(0x60013008u, 4, v, false) && (v & 1u)); /* SR.RESP_REC: NACK */
    OneTarget target(0x20);
    S3_CHECK(m.set_i2c_bus(0, &target));
    S3_CHECK(i2c_probe(m, 0x20, v) && !(v & (1u << 10)) && (v & (1u << 7)));
    S3_CHECK(i2c_probe(m, 0x51, v) && (v & (1u << 10)));
    S3_CHECK(m.write(0x60013004u, 4, 1u << 10)); /* FSM_RST after the NACK */
    S3_CHECK(m.write(0x60013080u, 4, (9u << 1) | 1u) && m.read(0x60013080u, 4, v, false) && !(v & 1u));
    S3_CHECK(m.set_i2c_bus(0, 0));

    /* Octal PSRAM on SPI1 CS1: mode registers (AP Memory, 64 Mbit) and a
     * sync write/read round trip, as ESP-IDF's esp_psram_impl_octal.c does. */
    const u32 CMD = 1u << 31, ADDR = 1u << 30, MISO = 1u << 28, MOSI = 1u << 27;
    S3_CHECK(spimem1_user(m, CMD | ADDR | MISO, 0x4040u, 1u, 0, 16));
    S3_CHECK(m.read(0x60002058u, 4, v, false) && (v & 0xffu) == 0x0du && ((v >> 8) & 7u) == 3u);
    S3_CHECK(m.write(0x60002058u, 4, 0x5a6b7c8du));
    S3_CHECK(spimem1_user(m, CMD | ADDR | MOSI, 0x8080u, 0x100u, 32, 0));
    S3_CHECK(m.write(0x60002058u, 4, 0u));
    S3_CHECK(spimem1_user(m, CMD | ADDR | MISO, 0x0000u, 0x100u, 0, 32));
    S3_CHECK(m.read(0x60002058u, 4, v, false) && v == 0x5a6b7c8du);
    S3_CHECK(m.write(0x60002058u, 4, 0x02u)); /* MR0 write: read latency field */
    S3_CHECK(spimem1_user(m, CMD | ADDR | MOSI, 0xc0c0u, 0u, 16, 0));
    S3_CHECK(spimem1_user(m, CMD | ADDR | MISO, 0x4040u, 0u, 0, 16));
    S3_CHECK(m.read(0x60002058u, 4, v, false) && (v & 0xffffu) == 0x0d02u);
    S3_CHECK(m.write(0x60002034u, 4, 2u)); /* back to CS0 */

    /* TWAI: a transmit request completes against the quiet acknowledging node. */
    S3_CHECK(m.write(0x6002b000u, 4, 0u));          /* operating mode */
    S3_CHECK(m.write(0x6002b010u, 4, 2u));          /* TI enabled */
    S3_CHECK(m.write(0x6002b040u, 4, 0x02u));       /* standard frame, DLC 2 */
    S3_CHECK(m.write(0x6002b044u, 4, 0x24u) && m.write(0x6002b048u, 4, 0x20u));
    S3_CHECK(m.write(0x6002b04cu, 4, 0x11u) && m.write(0x6002b050u, 4, 0x22u));
    S3_CHECK(m.write(0x6002b004u, 4, 1u));          /* TR */
    S3_CHECK(m.read(0x600c2190u, 4, v, false) && (v & (1u << (37 - 32))) != 0);
    S3_CHECK(m.read(0x6002b008u, 4, v, false) && (v & 0x0cu) == 0x0cu); /* TBS | TCS */
    S3_CHECK(m.read(0x6002b00cu, 4, v, false) && (v & 2u));            /* TI, read clears */
    S3_CHECK(m.read(0x6002b00cu, 4, v, false) && !(v & 2u));
    S3_CHECK(m.write(0x6002b004u, 4, 1u | (1u << 4))); /* self reception */
    S3_CHECK(m.read(0x6002b074u, 4, v, false) && v == 1u);
    S3_CHECK(m.read(0x6002b044u, 4, v, false) && v == 0x24u);
    S3_CHECK(m.write(0x6002b004u, 4, 1u << 2) && m.read(0x6002b074u, 4, v, false) && v == 0u);

    /* UART line input: one character time per byte at the configured rate. */
    S3_CHECK(m.write(0x60010078u, 4, (1u << 20)));  /* SCLK = APB, divider 1 */
    S3_CHECK(m.write(0x60010014u, 4, 694u));         /* 80 MHz / 694 = 115.3 kBd */
    m.receive_uart_line(1, Bytes("ABCD"));
    S3_CHECK(m.read(0x6001001cu, 4, v, false) && (v & 0x3ffu) == 0u);
    for (unsigned i = 0; i < 10000; ++i) m.step();  /* 125 us at 80 MHz: one character */
    S3_CHECK(m.read(0x6001001cu, 4, v, false) && (v & 0x3ffu) == 1u);
    for (unsigned i = 0; i < 40000; ++i) m.step();
    S3_CHECK(m.read(0x6001001cu, 4, v, false) && (v & 0x3ffu) == 4u);
    S3_CHECK(m.read(0x60010000u, 4, v, false) && v == 'A');

    /* USB Serial/JTAG: an attached host raises SOF every millisecond. */
    S3_CHECK(m.write(0x60038014u, 4, 2u));
    S3_CHECK(m.read(0x60038008u, 4, v, false) && !(v & 2u));
    for (unsigned i = 0; i < 90000; ++i) m.step();
    S3_CHECK(m.read(0x60038008u, 4, v, false) && (v & 2u));
    return true;
}

Bytes hci(const char *hex)
{
    Bytes out;
    for (const char *p = hex; p[0] && p[1]; p += 2) {
        unsigned v = 0;
        sscanf(p, "%2x", &v);
        out += (char)v;
    }
    return out;
}

bool test_ble_hci_model()
{
    EspBleHci c;
    std::string error;
    c.host_packet(hci("01030c00"));                             /* Reset */
    S3_CHECK(c.pop_to_host() == hci("040e0401030c00"));
    c.host_packet(hci("01022000"));                             /* LE Read Buffer Size */
    S3_CHECK(c.pop_to_host() == hci("040e07010220" "00fb000c"));
    S3_CHECK(!c.connect(Bytes(), error));                       /* not advertising */
    c.host_packet(hci("010620" "0f" "a000a000" "000000" "000000000000" "0700")); /* adv params, ADV_IND */
    c.host_packet(hci("010820" "20" "03020106") + Bytes(28, (char)0));      /* adv data: flags */
    c.host_packet(hci("010a200101"));                           /* adv enable */
    while (c.host_pending()) c.pop_to_host();
    S3_CHECK(c.advertising() && !c.peer_events.empty());
    S3_CHECK(c.peer_events.back().find("\"enabled\":true") != std::string::npos);
    S3_CHECK(c.peer_events.back().find("\"data\":\"020106\"") != std::string::npos);
    c.peer_events.clear();
    S3_CHECK(c.connect(Bytes("\x02\x00\x00\x00\x00\x09", 6), error));
    S3_CHECK(!c.advertising() && c.connected());
    const Bytes conn = c.pop_to_host(); /* LE Connection Complete, peripheral role */
    S3_CHECK(conn.size() == 22 && (u8)conn[1] == 0x3e && conn[3] == 0x01 && conn[4] == 0 && conn[7] == 1);
    S3_CHECK(c.send_l2cap(4, hci("021700"), error));            /* ATT Exchange MTU from the central */
    S3_CHECK(c.pop_to_host() == hci("02" "0120" "0700" "0300" "0400" "021700"));
    c.host_packet(hci("02" "0100" "0700" "0300" "0400" "03f700")); /* host's MTU response */
    S3_CHECK(c.pop_to_host() == hci("0413050101000100"));      /* Number Of Completed Packets */
    S3_CHECK(c.peer_events.back() == "{\"ev\":\"l2cap\",\"cid\":4,\"data\":\"03f700\"}");
    c.host_packet(hci("01060403" "010016"));                    /* Disconnect */
    S3_CHECK(c.pop_to_host() == hci("040f0400010604"));
    S3_CHECK(c.pop_to_host() == hci("04050400010016") && !c.connected());
    c.host_packet(hci("01ffff00"));                             /* unknown command */
    S3_CHECK(c.pop_to_host() == hci("040e0401ffff00"));        /* vendor OGF: success */
    c.host_packet(hci("01fe0300"));                             /* unknown non-vendor */
    S3_CHECK(c.pop_to_host() == hci("040e0401fe0301"));
    return true;
}

Bytes unhex(const char *hex)
{
    Bytes out;
    for (const char *p = hex; p[0] && p[1]; p += 2) {
        unsigned v = 0;
        sscanf(p, "%2x", &v);
        out += (char)v;
    }
    return out;
}

/* Program one eFuse block the way ESP-IDF's efuse_hal_program does. */
bool efuse_burn(EspMachine &m, unsigned block, const u32 *data, unsigned words)
{
    for (unsigned i = 0; i < 8; ++i)
        if (!m.write(0x60007000u + i * 4u, 4, i < words ? data[i] : 0u)) return false;
    return m.write(0x600071ccu, 4, 0x5a5au) && m.write(0x600071d4u, 4, 2u | (block << 2)) &&
           m.write(0x600071ccu, 4, 0x5aa5u) && m.write(0x600071d4u, 4, 1u);
}

bool test_efuse_and_flash_encryption()
{
    /* XTS-AES as espsecure.py encrypt_flash_data --aes_xts computes it. */
    Bytes key256, key128, plain(128, '\0'), out(128, '\0'), back(128, '\0');
    for (unsigned i = 0; i < 64; ++i) key256 += (char)i;
    for (unsigned i = 32; i < 64; ++i) key128 += (char)i;
    for (unsigned i = 0; i < 128; ++i) plain[i] = (char)((i * 7 + 3) & 0xff);
    Esp32s3FlashCrypt x;
    x.set_key(key256);
    x.encrypt(0x1080u, (const u8 *)plain.data(), (u8 *)&out[0], 128);
    S3_CHECK(out == unhex("bac566a7dba808d489a5e4b7defb95d56e5f93c4305e348cd735e3b1ae169628"
                          "fecc7776f39c272ed65b0868ebf97b702fbe50720a56b428bd2b335a4386a8a3"
                          "981dbc8764c9f5ee1511f5b2a5a0744e86aa597e82b5b168e13ff44ddba81df1"
                          "ab5c53adb4a3ed71e9e0de896d7fb208b74ac8d4eed65d03cd5c92e0290732da"));
    x.decrypt(0x1080u, (const u8 *)out.data(), (u8 *)&back[0], 128);
    S3_CHECK(back == plain);
    Bytes part(32, '\0'); /* a 32-byte write inside the unit gives the same bytes */
    x.encrypt(0x10c0u, (const u8 *)plain.data() + 0x40, (u8 *)&part[0], 32);
    S3_CHECK(part == out.substr(0x40, 32));
    x.set_key(key128);
    x.encrypt(0x20000u, (const u8 *)plain.data(), (u8 *)&out[0], 128);
    S3_CHECK(out.substr(0, 16) == unhex("e887389c040d1e6b6b56eba9bed389d9"));

    EspMachine m(esp::CHIP_ESP32S3);
    Bytes code;
    emit24(code, 0xffff06u); /* J . */
    code.resize(16, '\0');
    S3_CHECK(load_s3_program(m, code, 0x40374000u));
    u32 v = 0;

    /* eFuse: program ORs bits, READ publishes them, RD_DIS hides key blocks
     * from software, WR_DIS freezes a block. */
    const u32 user[8] = {0x11111111u, 0x22222222u, 0, 0, 0, 0, 0, 0x80000001u};
    S3_CHECK(efuse_burn(m, 3, user, 8));
    S3_CHECK(m.read(0x6000707cu, 4, v, false) && v == 0x11111111u);
    S3_CHECK(m.read(0x60007098u, 4, v, false) && v == 0x80000001u);
    S3_CHECK(m.read(0x6000707du, 1, v, false) && v == 0x11u);         /* byte loads */
    const u32 more[8] = {0x00000006u, 0, 0, 0, 0, 0, 0, 0};
    S3_CHECK(efuse_burn(m, 3, more, 8));
    S3_CHECK(m.read(0x6000707cu, 4, v, false) && v == 0x11111117u);   /* 1s stay 1 */
    const u32 protect[6] = {1u << 22, 0, 0, 0, 0, 0};                 /* WR_DIS.BLOCK_USR_DATA */
    S3_CHECK(efuse_burn(m, 0, protect, 6));
    S3_CHECK(efuse_burn(m, 3, user + 1, 7));
    S3_CHECK(m.read(0x6000707cu, 4, v, false) && v == 0x11111117u);
    S3_CHECK(m.read(0x600071d8u, 4, v, false) && (v & 3u) == 3u);     /* READ_DONE | PGM_DONE */

    /* Keys: the block holds the key file reversed (espefuse burn_key). */
    u32 k1[8], k2[8];
    for (unsigned i = 0; i < 8; ++i) {
        k1[i] = k2[i] = 0;
        for (unsigned b = 0; b < 4; ++b) {
            k1[i] |= (u32)(u8)key256[31 - (i * 4 + b)] << (8 * b);
            k2[i] |= (u32)(u8)key256[63 - (i * 4 + b)] << (8 * b);
        }
    }
    S3_CHECK(efuse_burn(m, 4, k1, 8) && efuse_burn(m, 5, k2, 8));
    const u32 purposes[6] = {0, 0x3u /* RD_DIS KEY0, KEY1 */, (2u << 24) | (3u << 28), 0, 0, 0};
    S3_CHECK(efuse_burn(m, 0, purposes, 6));
    S3_CHECK(m.read(0x6000709cu, 4, v, false) && v == 0u);            /* read-protected */
    S3_CHECK(m.efuse_summary().find("KEY_PURPOSE=2,3,0") != std::string::npos);

    /* The manual encryption engine and the page program it feeds, as the ROM
     * esp_rom_spiflash_write_encrypted drives them. */
    const u32 base = 0x30000u;
    S3_CHECK(m.write(0x60002000u, 4, 1u << 30) && m.write(0x60002004u, 4, base) && m.write(0x60002000u, 4, 1u << 24));
    S3_CHECK(m.write(0x600c004cu, 4, 9u));
    for (unsigned chunk = 0; chunk < 128; chunk += 64) {
        S3_CHECK(m.write(0x600cc044u, 4, 0u) && m.write(0x600cc040u, 4, 2u));
        for (unsigned i = 0; i < 64; i += 4) {
            u32 w = 0;
            for (unsigned b = 0; b < 4; ++b) w |= (u32)(u8)plain[chunk + i + b] << (8 * b);
            S3_CHECK(m.write(0x600cc000u + i, 4, w));
        }
        S3_CHECK(m.write(0x600cc048u, 4, base + chunk) && m.write(0x600cc04cu, 4, 1u));
        S3_CHECK(m.read(0x600cc058u, 4, v, false) && v == 2u);
        S3_CHECK(m.write(0x600cc050u, 4, 1u) && m.read(0x600cc058u, 4, v, false) && v == 3u);
        S3_CHECK(m.write(0x60002000u, 4, 1u << 30) && m.write(0x60002000u, 4, 1u << 25)); /* WREN, PP */
        S3_CHECK(m.write(0x600cc054u, 4, 1u) && m.read(0x600cc058u, 4, v, false) && v == 0u);
    }
    Bytes expect(128, '\0');
    Esp32s3FlashCrypt reference;
    reference.set_key(key256);
    reference.encrypt(base, (const u8 *)plain.data(), (u8 *)&expect[0], 128);
    S3_CHECK(m.flash().substr(base, 128) == expect);

    /* Cache reads decrypt once SPI_BOOT_CRYPT_CNT has an odd bit count. */
    S3_CHECK(m.write(0x600c5000u + 0x3c * 4, 4, base >> 16));         /* DBUS page 0x3c -> flash 0x30000 */
    S3_CHECK(m.read(0x3c3c0000u, 4, v, false) && v == (u32)((u8)expect[0] | ((u8)expect[1] << 8) |
                                                            ((u8)expect[2] << 16) | ((u8)expect[3] << 24)));
    const u32 crypt[6] = {0, 0, 1u << 18, 0, 0, 0};
    S3_CHECK(efuse_burn(m, 0, crypt, 6));
    S3_CHECK(m.efuse_summary().find("flash encryption on") != std::string::npos);
    S3_CHECK(m.read(0x3c3c0000u, 4, v, false) && v == 0x18110a03u);    /* plain[0..3] */
    S3_CHECK(m.read(0x3c3c007eu, 2, v, false) && v == (u32)((u8)plain[126] | ((u8)plain[127] << 8)));
    /* A raw SPI read still returns ciphertext. */
    S3_CHECK(m.write(0x60002034u, 4, 2u) && m.write(0x60002004u, 4, base | (4u << 24)) && m.write(0x60002000u, 4, 1u << 31));
    S3_CHECK(m.read(0x60002058u, 4, v, false) && (v & 0xffu) == (u8)expect[0]);
    /* Image round trip. */
    const Bytes image = m.efuse_image();
    EspMachine other(esp::CHIP_ESP32S3);
    S3_CHECK(load_s3_program(other, code, 0x40374000u) && other.set_efuse_image(image));
    S3_CHECK(other.efuse_summary() == m.efuse_summary());
    S3_CHECK(!other.set_efuse_image(Bytes(10, '\0')));

    /* A power-on through the mask ROM (--rom-boot): both cores start at the
     * reset vector with a POWERON cause, the burned eFuses and the encrypted
     * flash stay as they are. Only the S3 implements it. */
    std::string err;
    EspMachine esp32(esp::CHIP_ESP32);
    S3_CHECK(!esp32.power_on_from_rom(m.flash(), &err) && !err.empty());
    RomSegment rom;
    rom.address = rom.physical_address = 0x40000400u;
    rom.executable = true;
    rom.data = unhex("06ffff"); /* J . */
    S3_CHECK(other.power_on_from_rom(m.flash(), &err));
    S3_CHECK(other.load_rom(std::vector<RomSegment>(1, rom), &err)); /* after, as load() */
    S3_CHECK(other.cpu(0).pc() == 0x40000400u && other.cpu(1).pc() == 0x40000400u);
    S3_CHECK(other.run(8) == XTENSA_OK);
    S3_CHECK(other.cpu(0).pc() == 0x40000400u && other.cpu(0).instructions() > 0);
    S3_CHECK(other.read(0x60008038u, 4, v, false) && (v & 0xfffu) == 0x041u);
    S3_CHECK(other.efuse_summary() == m.efuse_summary());
    S3_CHECK(other.flash().substr(base, 128) == expect);
    return true;
}

static void put_le32(Bytes &b, size_t at, u32 v)
{
    for (unsigned i = 0; i < 4; ++i) b[at + i] = (char)(v >> (8 * i));
}

/* --pc-profile names a sampled PC after the function holding it: inside the
 * function's size, or up to the next symbol when the ELF gives no size. Data
 * objects never name code, and a PC past the last function stays unnamed. */
static bool test_elf_function_labels()
{
    static const char names[] = "\0sized\0unsized\0table\0local\0after";
    const u32 entries[][4] = { /* name, value, size, info */
        {1, 0x100, 8, 0x12},  /* GLOBAL FUNC */
        {7, 0x200, 0, 0x12},  /* GLOBAL FUNC, no size */
        {15, 0x180, 4, 0x11}, /* GLOBAL OBJECT */
        {21, 0x300, 16, 0x02},/* LOCAL FUNC */
        {27, 0x400, 0, 0x10}, /* GLOBAL NOTYPE: an address, not a function */
    };
    const size_t n = sizeof(entries) / sizeof(entries[0]);
    const size_t sym = 52, str = sym + 16 * (n + 1), sh = (str + sizeof(names) + 3) & ~3u;
    Bytes elf(sh + 3 * 40, '\0');
    elf.replace(0, 6, "\x7f" "ELF\x01\x01", 6);
    put_le32(elf, 0x20, (u32)sh);
    elf[0x2e] = 40;
    elf[0x30] = 3;
    for (size_t i = 0; i < n; ++i)
        for (unsigned f = 0; f < 3; ++f) put_le32(elf, sym + 16 * (i + 1) + 4 * f, entries[i][f]);
    for (size_t i = 0; i < n; ++i) elf[sym + 16 * (i + 1) + 12] = (char)entries[i][3];
    elf.replace(str, sizeof(names), names, sizeof(names));
    put_le32(elf, sh + 40 + 4, 2);  /* SHT_SYMTAB */
    put_le32(elf, sh + 40 + 0x10, (u32)sym);
    put_le32(elf, sh + 40 + 0x14, (u32)(16 * (n + 1)));
    put_le32(elf, sh + 40 + 0x18, 2);
    put_le32(elf, sh + 40 + 0x24, 16);
    put_le32(elf, sh + 80 + 4, 3);  /* SHT_STRTAB */
    put_le32(elf, sh + 80 + 0x10, (u32)str);
    put_le32(elf, sh + 80 + 0x14, (u32)sizeof(names));

    std::vector<ElfFunction> fns;
    std::string err;
    S3_CHECK(read_elf_functions(elf, fns, &err));
    S3_CHECK(fns.size() == 3 && fns[0].name == "sized" && fns[0].size == 8 && fns[1].name == "unsized" &&
             fns[1].size == 0 && fns[2].name == "local" && fns[2].address == 0x300u);
    S3_CHECK(function_at(fns, 0x100u) == "sized" && function_at(fns, 0x107u) == "sized");
    S3_CHECK(function_at(fns, 0x108u).empty());        /* past its 8 bytes */
    S3_CHECK(function_at(fns, 0x181u).empty());        /* a data object is not code */
    S3_CHECK(function_at(fns, 0x2ffu) == "unsized");   /* runs up to the next function */
    S3_CHECK(function_at(fns, 0x30fu) == "local" && function_at(fns, 0x310u).empty());
    S3_CHECK(function_at(fns, 0x0ffu).empty() && function_at(fns, 0x400u).empty());
    S3_CHECK(!read_elf_functions(Bytes("not an elf"), fns, &err) && !err.empty());

    /* The entry size is the file's to claim. One that is wider than the table ends the walk
     * after the first entry; it must not carry the 32-bit position round to the file's start,
     * nor past its end. An entry size too small to hold a symbol is refused. */
    static const u32 strides[] = {0xfffffff0u, 0xffffffffu, 0x80000000u, 17u, 4096u};
    for (size_t i = 0; i < sizeof(strides) / sizeof(strides[0]); ++i) {
        Bytes wide = elf;
        put_le32(wide, sh + 40 + 0x24, strides[i]);
        S3_CHECK(read_elf_functions(wide, fns, &err));
        S3_CHECK(strides[i] == 17u ? fns.size() <= 3 : fns.empty()); /* entry 0 is the null symbol */
    }
    Bytes narrow = elf;
    put_le32(narrow, sh + 40 + 0x24, 8);
    S3_CHECK(!read_elf_functions(narrow, fns, &err) && err.find("symbol table") != std::string::npos);
    return true;
}

int esp32s3_tests()
{
    s3_checks = 0;
    if (!test_loader_and_memory() ||
        !test_temperature_sensor_register() ||
        !test_clock_rounding_and_frequency_changes() ||
        !test_lx7_configid_and_systimer_waiti() ||
        !test_spimem_sha_gpio_uart_and_dualcore() ||
        !test_wifi_dma_wpa2_and_radio() ||
        !test_rsa_register_reset() ||
        !test_usb_serial_host_keeps_unread_bytes() ||
        !test_uart0_fifo_reaches_console() ||
        !test_backend_console_input_and_output() ||
        !test_aes_sha_and_rsa_accelerators() ||
        !test_s3_board_peripherals() ||
        !test_ble_hci_model() ||
        !test_efuse_and_flash_encryption() ||
        !test_elf_function_labels())
        return -1;
    return s3_checks;
}
