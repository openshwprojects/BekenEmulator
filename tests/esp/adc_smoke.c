/* Compiled with installed PlatformIO Xtensa toolchains. ESP32 calls the real
 * ESP-IDF5 low-level ADC driver inline functions; ESP8266 follows its SDK SAR
 * sequence and read_sar_dout correction. This freestanding fixture tests the
 * peripheral; app/RTOS/radio startup is outside its scope.
 * Inject GPIO34:550mV and GPIO4:550mV on ESP32 or TOUT:512 on ESP8266. */
#ifdef FIXTURE_ESP32
#include "hal/adc_ll.h"
#define UART_BASE 0x3ff40000u
#define DELAY_US 0x40008534u
#else
typedef unsigned int uint32_t;
#define UART_BASE 0x60000000u
#define DELAY_US 0x40002eccu
#endif
#define REG(address) (*(volatile uint32_t *)(address))

static void puts_uart(const char *text)
{
    while(*text)REG(UART_BASE)=(unsigned char)*text++;
}
static void hex_uart(unsigned value)
{
    const char *digits="0123456789abcdef";
    unsigned shift=16;
    while(shift) {shift-=4;REG(UART_BASE)=digits[(value>>shift)&15];}
}

#ifdef FIXTURE_ESP32
static unsigned adc_sample(adc_unit_t unit,adc_bitwidth_t bits,adc_atten_t atten)
{
    adc_oneshot_ll_set_output_bits(unit,bits);
    adc_oneshot_ll_set_atten(unit,unit==ADC_UNIT_1?ADC_CHANNEL_6:ADC_CHANNEL_0,atten);
    adc_oneshot_ll_start(unit);
    while(!adc_oneshot_ll_get_event(unit==ADC_UNIT_1?ADC_LL_EVENT_ADC1_ONESHOT_DONE:ADC_LL_EVENT_ADC2_ONESHOT_DONE)) {}
    return adc_oneshot_ll_get_raw_result(unit);
}
#else
static unsigned adc_sample(void)
{
    unsigned i,sum=0;
    REG(0x60000d50u)=0x1c;
    REG(0x60000d50u)=0x1e;
    while(REG(0x60000d50u)&0x07000000u) {}
    for(i=0;i<8;++i) {
        const unsigned raw=(~REG(0x60000d80u+4*i))&2047,low=raw&255;
        sum+=(raw&0x700)+((low>21?(low-21)*279:0)>>8);
    }
    /* test_tout's normalized hardware reading. NONOSSDK3.0.5's public
     * system_adc_read additionally applies12/11 and caps at1024. */
    return (sum+8)>>4;
}
#endif

void fixture_main(void)
{
    unsigned first,second,third,valid;
#ifdef FIXTURE_ESP32
    adc_ll_set_controller(ADC_UNIT_1,ADC_LL_CTRL_RTC);
    adc_ll_set_sar_clk_div(ADC_UNIT_1,ADC_LL_SAR_CLK_DIV_DEFAULT(ADC_UNIT_1));
    adc_oneshot_ll_output_invert(ADC_UNIT_1,ADC_LL_DATA_INVERT_DEFAULT(ADC_UNIT_1));
    adc_oneshot_ll_set_channel(ADC_UNIT_1,ADC_CHANNEL_6);
    adc_ll_amp_disable();
    first=adc_sample(ADC_UNIT_1,ADC_BITWIDTH_12,ADC_ATTEN_DB_0);
    second=adc_sample(ADC_UNIT_1,ADC_BITWIDTH_9,ADC_ATTEN_DB_0);
    third=adc_sample(ADC_UNIT_1,ADC_BITWIDTH_12,ADC_ATTEN_DB_12);
    puts_uart("ADC1 ESP32 SDK-HAL raw=");hex_uart(first);
    puts_uart(" nine=");hex_uart(second);puts_uart(" atten=");hex_uart(third);
    puts_uart("\r\n");
    valid=first==2048 && second==256 && third==578;
    adc_ll_set_controller(ADC_UNIT_2,ADC_LL_CTRL_RTC);
    adc_ll_set_sar_clk_div(ADC_UNIT_2,ADC_LL_SAR_CLK_DIV_DEFAULT(ADC_UNIT_2));
    adc_oneshot_ll_output_invert(ADC_UNIT_2,ADC_LL_DATA_INVERT_DEFAULT(ADC_UNIT_2));
    adc_oneshot_ll_set_channel(ADC_UNIT_2,ADC_CHANNEL_0);
    first=adc_sample(ADC_UNIT_2,ADC_BITWIDTH_12,ADC_ATTEN_DB_0);
    second=adc_sample(ADC_UNIT_2,ADC_BITWIDTH_9,ADC_ATTEN_DB_0);
    third=adc_sample(ADC_UNIT_2,ADC_BITWIDTH_12,ADC_ATTEN_DB_12);
    puts_uart("ADC2 ESP32 SDK-HAL raw=");hex_uart(first);
    puts_uart(" nine=");hex_uart(second);puts_uart(" atten=");hex_uart(third);
    puts_uart("\r\n");
    valid=valid && first==2048 && second==256 && third==578;
    puts_uart(valid?"PIO ESP32 ADC PASS\r\n":"PIO ESP32 ADC FAIL\r\n");
#else
    REG(0x60000d08u)=0x0120006c; // external SAR power
    REG(0x60000d08u)=0x0100096b; // external TOUT instead of VDD divider
    REG(0x60000d5cu)=0x00200000;
    first=adc_sample();second=adc_sample();third=adc_sample();
    puts_uart("ADC ESP8266 hardware raw=");hex_uart(first);
    puts_uart(" repeat=");hex_uart(second);puts_uart(" repeat=");hex_uart(third);
    puts_uart("\r\n");
    valid=first==512 && second==512 && third==512;
    puts_uart(valid?"PIO ESP8266 ADC PASS\r\n":"PIO ESP8266 ADC FAIL\r\n");
#endif
    while(valid) {
        volatile unsigned spin;
#ifdef FIXTURE_ESP32
        valid=adc_sample(ADC_UNIT_1,ADC_BITWIDTH_12,ADC_ATTEN_DB_0)==first &&
              adc_sample(ADC_UNIT_2,ADC_BITWIDTH_12,ADC_ATTEN_DB_0)==first;
#else
        valid=adc_sample()==first;
#endif
        if(!valid) {puts_uart("PIO ADC unstable conversion FAIL\r\n");break;}
        for(spin=0;spin<200;++spin) {}
        ((void (*)(uint32_t))DELAY_US)(1000);
    }
    for(;;)__asm__ volatile("waiti 0");
}
