#include "esp32s3/esp32s3_tsf.h"
#include "esp/esp_machine.h"
#include <stdio.h>

namespace {
unsigned checks;
#define CHECK(c) do { ++checks; if (!(c)) { printf("[FAIL] esp32s3_tsf:%d: %s\n", __LINE__, #c); return false; } } while (0)

bool timers()
{
    esp32s3_tsf::Registers r;
    u32 v = 0;
    u64 deadline = 0;
    CHECK(!esp32s3_tsf::next_event(r, deadline));
    /* Driver programs target first, then interrupt mask, then enable. */
    CHECK(esp32s3_tsf::write(r, 0x60035060u, 200u, 100u));
    CHECK(esp32s3_tsf::write(r, 0x6003505cu, 0xc0000000u, 100u));
    CHECK(esp32s3_tsf::next_event(r, deadline) && deadline == 200u);
    esp32s3_tsf::advance(r, 199u);
    CHECK(esp32s3_tsf::read(r, 0x60035118u, 199u, v) && v == 0);
    esp32s3_tsf::advance(r, 200u);
    CHECK(esp32s3_tsf::read(r, 0x60035118u, 200u, v) && v == 0x100u);
    CHECK(!esp32s3_tsf::interrupt_pending(r));
    CHECK(!esp32s3_tsf::next_event(r, deadline));
    CHECK(esp32s3_tsf::write(r, 0x60035110u, 0x100u, 210u));
    CHECK(esp32s3_tsf::interrupt_pending(r));
    CHECK(esp32s3_tsf::write(r, 0x6003511cu, 0x80u, 210u));
    CHECK(esp32s3_tsf::interrupt_pending(r));
    CHECK(esp32s3_tsf::write(r, 0x6003511cu, 0x100u, 210u));
    CHECK(!esp32s3_tsf::interrupt_pending(r));
    CHECK(esp32s3_tsf::read(r, 0x6003511cu, 210u, v) && v == 0);
    /* W1C does not repeatedly retrigger a completed comparator. */
    esp32s3_tsf::advance(r, 100000u);
    CHECK(!esp32s3_tsf::interrupt_pending(r));

    r.clear();
    for (unsigned i = 0; i < 4u; ++i) {
        CHECK(esp32s3_tsf::write(r, 0x60035060u + 8u * i, 300u + 10u * i, 100u));
        CHECK(esp32s3_tsf::write(r, 0x6003505cu + 8u * i, 0x80000000u, 100u));
    }
    CHECK(esp32s3_tsf::write(r, 0x60035110u, 0x1e0u, 100u));
    esp32s3_tsf::advance(r, 320u);
    CHECK(esp32s3_tsf::read(r, 0x60035118u, 320u, v) && v == 0x1c0u);
    CHECK(esp32s3_tsf::next_event(r, deadline) && deadline == 330u);
    CHECK(esp32s3_tsf::write(r, 0x60035074u, 0u, 325u));
    CHECK(!esp32s3_tsf::next_event(r, deadline));
    CHECK(esp32s3_tsf::write(r, 0x6003511cu, 0x1e0u, 325u));
    esp32s3_tsf::advance(r, 100000u);
    CHECK(!esp32s3_tsf::interrupt_pending(r));

    r.clear();
    CHECK(esp32s3_tsf::write(r, 0x60035060u, 8u, 0xfffffff8ull));
    CHECK(esp32s3_tsf::write(r, 0x6003505cu, 0x80000000u, 0xfffffff8ull));
    CHECK(esp32s3_tsf::next_event(r, deadline) && deadline == 0x100000008ull);
    esp32s3_tsf::advance(r, deadline - 1u);
    CHECK(esp32s3_tsf::read(r, 0x60035118u, deadline - 1u, v) && v == 0);
    esp32s3_tsf::advance(r, deadline);
    CHECK(esp32s3_tsf::read(r, 0x60035118u, deadline, v) && v == 0x100u);
    return true;
}

bool timer_rearm_and_counter_reload()
{
    esp32s3_tsf::Registers r;
    u64 deadline = 0;
    u32 status = 0;

    /* A new target rearms an expired timer while its enable bit stays set. */
    CHECK(esp32s3_tsf::write(r, 0x60035060u, 200u, 100u));
    CHECK(esp32s3_tsf::write(r, 0x60035110u, 0x100u, 100u));
    CHECK(esp32s3_tsf::write(r, 0x6003505cu, 0x80000000u, 100u));
    esp32s3_tsf::advance(r, 200u);
    CHECK(esp32s3_tsf::interrupt_pending(r));
    CHECK(!esp32s3_tsf::next_event(r, deadline));
    CHECK(esp32s3_tsf::write(r, 0x6003511cu, 0x100u, 210u));
    CHECK(esp32s3_tsf::write(r, 0x60035060u, 300u, 220u));
    CHECK(esp32s3_tsf::next_event(r, deadline) && deadline == 300u);
    CHECK(esp32s3_tsf::read(r, 0x60035118u, 299u, status) && status == 0);
    esp32s3_tsf::advance(r, 300u);
    CHECK(esp32s3_tsf::interrupt_pending(r));
    CHECK(!esp32s3_tsf::next_event(r, deadline));

    r.clear();
    /* Disabling cancels delivery; re-enabling keeps the programmed target. */
    CHECK(esp32s3_tsf::write(r, 0x60035060u, 500u, 100u));
    CHECK(esp32s3_tsf::write(r, 0x60035110u, 0x100u, 100u));
    CHECK(esp32s3_tsf::write(r, 0x6003505cu, 0x80000000u, 100u));
    CHECK(esp32s3_tsf::write(r, 0x6003505cu, 0u, 200u));
    CHECK(!esp32s3_tsf::next_event(r, deadline));
    esp32s3_tsf::advance(r, 250u);
    CHECK(!esp32s3_tsf::interrupt_pending(r));
    CHECK(esp32s3_tsf::write(r, 0x6003505cu, 0x80000000u, 300u));
    CHECK(esp32s3_tsf::next_event(r, deadline) && deadline == 500u);
    CHECK(esp32s3_tsf::read(r, 0x60035118u, 499u, status) && status == 0);
    esp32s3_tsf::advance(r, 500u);
    CHECK(esp32s3_tsf::interrupt_pending(r));

    r.clear();
    /* GP timer 0 compares station counter 0, including an explicit TSF load.
     * At host time 200 the counter becomes 900, so target 1000 is due at 300. */
    CHECK(esp32s3_tsf::write(r, 0x60035060u, 1000u, 100u));
    CHECK(esp32s3_tsf::write(r, 0x60035110u, 0x100u, 100u));
    CHECK(esp32s3_tsf::write(r, 0x6003505cu, 0x80000000u, 100u));
    CHECK(esp32s3_tsf::next_event(r, deadline) && deadline == 1000u);
    CHECK(esp32s3_tsf::write(r, 0x60035010u, 900u, 200u));
    CHECK(esp32s3_tsf::write(r, 0x60035014u, 0u, 200u));
    CHECK(esp32s3_tsf::write(r, 0x6003500cu, 0x10u, 200u));
    CHECK(esp32s3_tsf::next_event(r, deadline) && deadline == 300u);
    CHECK(esp32s3_tsf::read(r, 0x60035118u, 299u, status) && status == 0);
    esp32s3_tsf::advance(r, 300u);
    CHECK(esp32s3_tsf::interrupt_pending(r));
    CHECK(!esp32s3_tsf::next_event(r, deadline));
    return true;
}

bool counter_latch()
{
    esp32s3_tsf::Registers r;
    u32 low = 0, high = 0;
    CHECK(esp32s3_tsf::write(r, 0x6003500cu, 1u, 0x123456789ull));
    CHECK(esp32s3_tsf::read(r, 0x60035018u, 0x234567890ull, low));
    CHECK(esp32s3_tsf::read(r, 0x6003501cu, 0x234567890ull, high));
    CHECK(low == 0x23456789u && high == 1u);
    CHECK(esp32s3_tsf::write(r, 0x6003500cu, 0u, 0x234567890ull));
    CHECK(esp32s3_tsf::write(r, 0x60035010u, 1000u, 0x234567890ull));
    CHECK(esp32s3_tsf::write(r, 0x60035014u, 0u, 0x234567890ull));
    CHECK(esp32s3_tsf::write(r, 0x6003500cu, 16u, 0x234567890ull));
    CHECK(esp32s3_tsf::write(r, 0x6003500cu, 1u, 0x23456789aull));
    CHECK(esp32s3_tsf::read(r, 0x60035018u, 0x23456789aull, low) && low == 1010u);
    CHECK(esp32s3_tsf::read(r, 0x6003501cu, 0x23456789aull, high) && high == 0u);
    return true;
}

void emit(Bytes &code, u32 instruction)
{
    code += char(instruction); code += char(instruction >> 8); code += char(instruction >> 16);
}

bool waiti_wakeup()
{
    /* The timer must wake a stopped guest through interrupt source 2;
     * the guest ISR itself acknowledges it and writes the UART marker. */
    Bytes code;
    emit(code, 0x007000u); // WAITI 0
    code.resize(0x300, '\0');
    emit(code, 0x54a022u); // MOVI a2, 'T'
    emit(code, 0x006322u); // S32I a2, a3, 0 (USB UART)
    emit(code, 0x00a122u); // MOVI a2, 0x100
    emit(code, 0x006422u); // S32I a2, a4, 0 (W1C)
    emit(code, 0x00a022u); // MOVI a2, 0
    emit(code, 0x13e420u); // WSR a2, INTENABLE
    emit(code, 0x007000u); // WAITI 0

    esp::Image image;
    image.chip = esp::CHIP_ESP32S3;
    image.entry_point = 0x40374000u;
    image.checksum_valid = true;
    esp::Segment segment;
    segment.address = image.entry_point;
    segment.data = code;
    image.segments.push_back(segment);
    esp::FlashImage layout;
    layout.chip = image.chip;
    layout.app_index = layout.boot_index = 0;
    layout.images.push_back(image);
    EspMachine machine(image.chip);
    std::string error;
    CHECK(machine.load(Bytes(0x40000, '\xff'), layout, false, &error));
    machine.cpu().set_special(231u, 0x40374000u); // VECBASE
    machine.cpu().set_special(230u, 0u); // PS
    machine.cpu().set_special(228u, 1u << 9); // INTENABLE
    machine.cpu().set_reg(3, 0x60038000u);
    machine.cpu().set_reg(4, 0x6003511cu);
    CHECK(machine.write(0x600c2008u, 4, 9u));
    CHECK(machine.write(0x60035060u, 4, 500u));
    CHECK(machine.write(0x60035110u, 4, 0x100u));
    CHECK(machine.write(0x6003505cu, 4, 0x80000000u));
    CHECK(machine.run(32) == XTENSA_WAIT);
    CHECK(machine.uart() == "T");
    CHECK(machine.elapsed_us() >= 500u && machine.elapsed_us() < 510u);
    u32 pending = 0;
    CHECK(machine.read(0x600c218cu, 4, pending, false) && !(pending & 4u));
    return true;
}
}

int esp32s3_tsf_tests()
{
    checks = 0;
    if (!timers() || !timer_rearm_and_counter_reload() || !counter_latch() || !waiti_wakeup()) return -1;
    printf("[PASS] esp32s3_tsf: %u checks\n", checks);
    return int(checks);
}
