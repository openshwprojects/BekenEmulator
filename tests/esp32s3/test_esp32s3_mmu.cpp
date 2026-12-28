#include "esp/esp_machine.h"
#include <stdio.h>

namespace {
unsigned checks;
#define CHECK(c) do { ++checks; if (!(c)) { printf("[FAIL] esp32s3_mmu:%d: %s\n", __LINE__, #c); return false; } } while (0)

bool mappings_and_controls()
{
    EspMachine m(esp::CHIP_ESP32S3);
    CHECK(m.set_psram_size(0x200000));
    u32 v = 0, opcode = 0, failed = 0;
    unsigned length = 0;
    /* An absent entry can become present after the failed access cached it. */
    CHECK(!m.read(0x3c000000u, 4, v, false));
    CHECK(m.write(0x600c5000u, 4, 0x8000u));
    CHECK(m.write(0x600c5004u, 4, 0x8001u));
    CHECK(m.write(0x3c000000u, 4, 0x00112233u));
    CHECK(m.write(0x3c010000u, 4, 0x00445566u));
    CHECK(m.fetch_instruction(0x42000000u, opcode, length, failed) && opcode == 0x112233u && length == 3u);
    CHECK(m.read(0x3c000000u, 4, v, false) && v == 0x00112233u);
    /* Shared table remaps both aliases immediately, including a warm fetch. */
    CHECK(m.write(0x600c5000u, 4, 0x8001u));
    CHECK(m.fetch_instruction(0x42000000u, opcode, length, failed) && opcode == 0x445566u);
    CHECK(m.read(0x3c000000u, 4, v, false) && v == 0x00445566u);
    CHECK(m.write(0x600c5000u, 4, 0x4000u));
    CHECK(!m.fetch_instruction(0x42000000u, opcode, length, failed));
    CHECK(!m.read(0x3c000000u, 4, v, false));
    CHECK(m.write(0x600c5000u, 4, 0x8001u));

    CHECK(m.write(0x600c4060u, 4, 0u));
    CHECK(!m.fetch_instruction(0x42000000u, opcode, length, failed));
    CHECK(m.read(0x3c000000u, 4, v, false) && v == 0x00445566u);
    CHECK(m.write(0x600c4060u, 4, 1u));
    CHECK(m.write(0x600c4000u, 4, 0u));
    CHECK(!m.read(0x3c000000u, 4, v, false));
    CHECK(!m.write(0x3c000000u, 4, 0u));
    CHECK(m.fetch_instruction(0x42000000u, opcode, length, failed) && opcode == 0x445566u);
    CHECK(m.write(0x600c4000u, 4, 1u));
    CHECK(m.read(0x3c000000u, 4, v, false) && v == 0x00445566u);

    /* Resizing replaces the backing allocation without changing mappings. */
    CHECK(m.set_psram_size(0x400000));
    CHECK(m.write(0x3c000000u, 4, 0x00778899u));
    CHECK(m.fetch_instruction(0x42000000u, opcode, length, failed) && opcode == 0x8899u && length == 2u);
    CHECK(m.set_psram_size(0));
    CHECK(!m.fetch_instruction(0x42000000u, opcode, length, failed));
    CHECK(!m.read(0x3c000000u, 4, v, false));
    return true;
}

bool boundaries()
{
    EspMachine m(esp::CHIP_ESP32S3);
    CHECK(m.set_psram_size(0x200000));
    CHECK(m.write(0x600c5000u, 4, 0x8000u));
    CHECK(m.write(0x600c5004u, 4, 0x8002u));
    CHECK(m.write(0x3c00fffeu, 2, 0x55aau));
    CHECK(m.write(0x3c010000u, 2, 0x7766u));
    u32 v = 0, opcode = 0, failed = 0;
    unsigned length = 0;
    CHECK(m.read(0x3c00fffeu, 4, v, false) && v == 0x776655aau);
    CHECK(m.fetch_instruction(0x4200ffffu, opcode, length, failed) && opcode == 0x776655u && length == 3u);
    CHECK(m.write(0x600c5004u, 4, 0x4000u));
    CHECK(!m.fetch_instruction(0x4200ffffu, opcode, length, failed) && failed == 0x42010000u);
    CHECK(!m.read(0x3c00fffeu, 4, v, false) && v == 0x55aau);
    CHECK(!m.write(0x3c00fffeu, 4, 0u));
    CHECK(m.read(0x3c00fffeu, 2, v, false) && v == 0x55aau);
    CHECK(m.write(0x600c5004u, 4, 0x8020u)); /* First page beyond 2 MiB. */
    CHECK(!m.read(0x3c010000u, 4, v, false));
    CHECK(!m.fetch_instruction(0x42010000u, opcode, length, failed));
    CHECK(m.write(0x600c57fcu, 4, 0x8000u));
    CHECK(!m.read(0x3dfffffeu, 4, v, false));
    CHECK(!m.write(0x3dfffffeu, 4, 0u));
    return true;
}

bool load_image(EspMachine &m, unsigned physical_page, u32 data)
{
    esp::FlashImage layout;
    layout.chip = esp::CHIP_ESP32S3;
    layout.app_index = 0;
    esp::Image image;
    image.chip = esp::CHIP_ESP32S3;
    image.entry_point = 0x42000020u;
    esp::Segment segment;
    segment.address = image.entry_point;
    segment.file_offset = physical_page * 0x10000u + 0x20u;
    segment.mapped = true;
    segment.data.resize(4);
    wr32le(&segment.data[0], data);
    image.segments.push_back(segment);
    layout.images.push_back(image);
    Bytes flash((physical_page + 1u) * 0x10000u, '\xff');
    flash.replace(segment.file_offset, segment.data.size(), segment.data);
    return m.load(flash, layout, false);
}

bool load_and_reset()
{
    EspMachine m(esp::CHIP_ESP32S3);
    CHECK(m.set_psram_size(0x200000));
    CHECK(load_image(m, 1u, 0x11223344u));
    u32 v = 0, opcode = 0, failed = 0;
    unsigned length = 0;
    CHECK(m.read(0x3c000020u, 4, v, false) && v == 0x11223344u);
    CHECK(m.fetch_instruction(0x42000020u, opcode, length, failed) && opcode == 0x223344u);
    CHECK(m.write(0x600c4000u, 4, 0u));
    CHECK(m.write(0x600c4060u, 4, 0u));
    CHECK(!m.fetch_instruction(0x42000020u, opcode, length, failed));
    CHECK(load_image(m, 2u, 0xa1b2c3d4u));
    CHECK(m.read(0x3c000020u, 4, v, false) && v == 0xa1b2c3d4u);
    CHECK(m.fetch_instruction(0x42000020u, opcode, length, failed) && opcode == 0xb2c3d4u);

    CHECK(m.write(0x600c5000u, 4, 0x8000u));
    CHECK(m.write(0x3c000020u, 4, 0x55667788u));
    CHECK(m.fetch_instruction(0x42000020u, opcode, length, failed) && opcode == 0x7788u);
    CHECK(m.write(0x60008000u, 4, 0x20u)); /* CPU-only reset retains MMU. */
    CHECK(m.step() == XTENSA_OK);
    CHECK(m.read(0x3c000020u, 4, v, false) && v == 0x55667788u);
    CHECK(m.write(0x60008000u, 4, 0x80000000u)); /* Digital reset clears MMU. */
    CHECK(m.step() == XTENSA_OK);
    CHECK(!m.read(0x3c000020u, 4, v, false));
    /* Existing mapped image fallback remains available with no table entry. */
    CHECK(m.read(0x42000020u, 4, v, false) && v == 0xa1b2c3d4u);
    CHECK(m.step() == XTENSA_OK); /* Boot reload populates the table again. */
    CHECK(m.read(0x3c000020u, 4, v, false) && v == 0xa1b2c3d4u);
    return true;
}

bool internal_sram()
{
    EspMachine m(esp::CHIP_ESP32S3);
    u32 v = 0, opcode = 0, failed = 0;
    unsigned length = 0;
    CHECK(m.write(0x3fc88023u, 4, 0x89abcdefu));
    const u32 expected[] = {0u, 0xefu, 0xcdefu, 0xabcdefu, 0x89abcdefu};
    for (unsigned size = 1; size <= 4; ++size) {
        CHECK(m.read(0x3fc88023u, size, v, false) && v == expected[size]);
        CHECK(m.read(0x40378023u, size, v, false) && v == expected[size]);
        CHECK(m.read(0x40378023u, size, v, true) && v == expected[size]);
        CHECK(!m.read(0x3fc88023u, size, v, true));
    }
    CHECK(m.write(0x40378024u, 1, 0x12u));
    CHECK(m.write(0x40378025u, 2, 0x3456u));
    CHECK(m.read(0x3fc88023u, 4, v, false) && v == 0x345612efu);
    CHECK(!m.write(0x3fc88023u, 3, 0u));
    CHECK(!m.read(0x3fc88023u, 0, v, false));
    CHECK(!m.read(0x40378023u, 5, v, false));
    CHECK(m.read(0x3fc88023u, 4, v, false) && v == 0x345612efu);

    /* SRAM0/SRAM1 is contiguous; SRAM2 has only the DRAM alias. */
    CHECK(m.write(0x40377ffeu, 4, 0x44332211u));
    CHECK(m.read(0x3fc88000u, 2, v, false) && v == 0x4433u);
    CHECK(m.write(0x3fcefffeu, 4, 0x88776655u));
    CHECK(m.read(0x403dfffeu, 2, v, false) && v == 0x6655u);
    CHECK(m.read(0x3fcf0000u, 2, v, false) && v == 0x8877u);
    CHECK(!m.read(0x403dfffeu, 3, v, false));
    CHECK(!m.write(0x403dfffeu, 4, 0u));
    CHECK(m.read(0x3fcefffeu, 4, v, false) && v == 0x88776655u);
    CHECK(!m.read(0x403e0000u, 1, v, false));
    CHECK(!m.write(0x403e0000u, 1, 0u));
    CHECK(m.write(0x3fcffffeu, 2, 0xbbaau));
    CHECK(!m.read(0x3fcffffeu, 3, v, false));
    CHECK(!m.write(0x3fcffffeu, 4, 0u));
    CHECK(m.read(0x3fcffffeu, 2, v, false) && v == 0xbbaau);
    CHECK(!m.read(0x3fc87fffu, 2, v, false));
    CHECK(!m.read(0x4036ffffu, 2, v, false));
    CHECK(!m.read(0x3fd00000u, 1, v, false));

    /* Fetches observe self-modifying writes through either alias immediately. */
    CHECK(m.write(0x40378040u, 4, 0x00112233u));
    CHECK(m.fetch_instruction(0x40378040u, opcode, length, failed) && opcode == 0x112233u && length == 3u);
    CHECK(m.write(0x3fc88040u, 4, 0x00445566u));
    CHECK(m.fetch_instruction(0x40378040u, opcode, length, failed) && opcode == 0x445566u && length == 3u);
    CHECK(!m.fetch_instruction(0x3fc88040u, opcode, length, failed) && failed == 0x3fc88040u);
    CHECK(m.write(0x403dfffeu, 2, 0xf03du)); /* Two-byte instruction at IRAM end. */
    CHECK(m.fetch_instruction(0x403dfffeu, opcode, length, failed) && opcode == 0xf03du && length == 2u);
    CHECK(m.write(0x403dfffeu, 2, 0x2233u)); /* Three-byte instruction crosses gap. */
    CHECK(!m.fetch_instruction(0x403dfffeu, opcode, length, failed) && failed == 0x403e0000u);

    RomSegment rom;
    rom.address = rom.physical_address = 0x40001000u;
    rom.executable = true;
    rom.data.assign(4, '\0');
    CHECK(m.load_rom(std::vector<RomSegment>(1, rom)));
    CHECK(m.read(0x3fc88023u, 4, v, false) && v == 0x345612efu);
    CHECK(m.fetch_instruction(0x40378040u, opcode, length, failed) && opcode == 0x445566u);
    CHECK(m.write(0x60008000u, 4, 0x80000000u));
    CHECK(m.step() == XTENSA_OK);
    CHECK(m.read(0x3fc88023u, 4, v, false) && v == 0x345612efu);
    CHECK(load_image(m, 1u, 0x11223344u));
    CHECK(m.read(0x3fc88023u, 4, v, false) && v == 0u);
    CHECK(m.write(0x3fc88023u, 4, 0x12345678u));
    CHECK(m.read(0x40378023u, 4, v, false) && v == 0x12345678u);
    return true;
}
}

int esp32s3_mmu_tests()
{
    checks = 0;
    if (!mappings_and_controls() || !boundaries() || !load_and_reset() || !internal_sram()) return -1;
    printf("[PASS] esp32s3_mmu: %u checks\n", checks);
    return int(checks);
}
