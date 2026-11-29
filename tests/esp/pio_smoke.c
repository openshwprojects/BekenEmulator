/* Freestanding firmware built with PlatformIO's real Xtensa compilers.
 * This exercises guest UART RX/TX, the legacy FRC2 timer and GPIO13 -> GPIO15.
 * It is a hardware smoke test, not an Arduino/ESP-IDF or radio acceptance test.
 * Register definitions match Espressif's ESP8266 and classic ESP32 SDK headers. */
typedef unsigned int uint32_t;
#define REG(address) (*(volatile uint32_t *)(address))
#ifdef FIXTURE_ESP32
#define UART_BASE 0x3ff40000u
#define GPIO_INPUT_GET 0x40009b88u
#define GPIO_OUTPUT_SET 0x40009b24u
#define BUTTON_MUX 0x3ff49038u
#define RELAY_MUX 0x3ff4903cu
#define TIMER_BASE 0x3ff47000u
#define DELAY_US 0x40008534u
#define BUTTON_CONFIG 0x2300u /* GPIO mux, input-enable, pull-up */
#define RELAY_CONFIG 0x2000u
#define READY "PIO ESP32 timer+uart+gpio ready\r\n"
#else
#define UART_BASE 0x60000000u
#define GPIO_INPUT_GET 0x40004cf0u
#define GPIO_OUTPUT_SET 0x40004cd0u
#define BUTTON_MUX 0x60000808u
#define RELAY_MUX 0x60000810u
#define TIMER_BASE 0x60000600u
#define DELAY_US 0x40002eccu
#define BUTTON_CONFIG 0xb0u /* GPIO function 3, pull-up */
#define RELAY_CONFIG 0x30u
#define READY "PIO ESP8266 timer+uart+gpio ready\r\n"
#endif
#define BUTTON (1u << 13)
#define RELAY (1u << 15)

static void uart_puts(const char *text)
{
    while (*text) REG(UART_BASE) = (unsigned char)*text++;
}

static void delay_us(uint32_t microseconds)
{
    ((void (*)(uint32_t))DELAY_US)(microseconds);
}

static void relay_set(unsigned high)
{
    /* Compile these silicon ROM calls with the target's native ABI:
     * ESP8266 call0 and classic ESP32 windowed argument/return registers. */
    ((void (*)(uint32_t,uint32_t,uint32_t,uint32_t))GPIO_OUTPUT_SET)
        (high ? RELAY : 0, high ? 0 : RELAY, RELAY, BUTTON);
}

void fixture_main(void)
{
    unsigned pressed = 0, relay_high = 0, command_length = 0, matched = 1;
    const char *command = "status";
    uint32_t before;
    relay_set(0);
    REG(BUTTON_MUX) = BUTTON_CONFIG;
    REG(RELAY_MUX) = RELAY_CONFIG;
#ifdef FIXTURE_ESP32
    /* RTC-capable pads share physical pull controls with the digital mux. */
    REG(0x3ff484a4u) = (REG(0x3ff484a4u) & ~((1u << 28) | (1u << 19) | (1u << 31))) | (1u << 27);
    REG(0x3ff484a0u) &= ~((1u << 19) | (1u << 31));
    REG(0x3ff4456cu) = 256; /* GPIO_FUNC15_OUT_SEL = SIG_GPIO_OUT_IDX */
#endif
    REG(TIMER_BASE + 0x20) = 0;
    REG(TIMER_BASE + 0x30) = 0xffffffffu;
    REG(TIMER_BASE + 0x28) = 0x80;
    before = REG(TIMER_BASE + 0x24);
    delay_us(1000);
    if ((uint32_t)(REG(TIMER_BASE + 0x24) - before) < 80000u) {
        uart_puts("FAIL timer does not advance\r\n");
        for (;;) {}
    }
    uart_puts(READY);
    for (;;) {
        unsigned now_pressed = !(((uint32_t (*)(void))GPIO_INPUT_GET)() & BUTTON);
        if (now_pressed && !pressed) {
            relay_high ^= 1;
            relay_set(relay_high);
            uart_puts("GPIO13 pressed: relay toggled\r\n");
        }
        pressed = now_pressed;
        while (REG(UART_BASE + 0x1c) & 255u) {
            unsigned c = REG(UART_BASE) & 255u;
            if (c == '\r' || c == '\n') {
                if (matched && command_length == 6) uart_puts(READY);
                command_length = 0; matched = 1;
            } else {
                if (command_length >= 6 || c != (unsigned)command[command_length]) matched = 0;
                if (command_length < 7) ++command_length;
            }
        }
        /* Keep running real instructions between delayed polls. The ROM delay
         * is the documented silicon ABI; HLE or supplied ROM can implement it. */
        { volatile unsigned i; for (i = 0; i < 200; ++i) {} }
        delay_us(1000);
    }
}
