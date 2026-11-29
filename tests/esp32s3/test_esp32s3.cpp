#include "esp/esp_machine.h"
#include "esp/esp_gpio.h"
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

    S3_CHECK(m.write(0x60013058u, 4, (3u << 11)));        /* I2C0 COMD0 = STOP */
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
} // namespace

int esp32s3_tests()
{
    s3_checks = 0;
    if (!test_loader_and_memory() ||
        !test_lx7_configid_and_systimer_waiti() ||
        !test_spimem_sha_gpio_uart_and_dualcore())
        return -1;
    return s3_checks;
}
