/* Real installed ESP-IDF5 SPI HAL, compiled with the PIO Xtensa toolchain.
 * No external slave is attached: MISO must remain high, without invented
 * sensor responses. Both SPI2/SPI3 must finish and acknowledge their IRQ. */
#include "hal/spi_ll.h"
#define REG(address) (*(volatile uint32_t *)(address))

static void puts_uart(const char *text)
{
    while(*text)REG(0x3ff40000u)=(unsigned char)*text++;
}

static unsigned sample(spi_dev_t *hw,unsigned mode,bool half)
{
    const spi_ll_clock_val_t clock=0x000070c7; // 80MHz APB /8
    spi_ll_master_init(hw);
    spi_ll_master_set_clock_by_reg(hw,&clock);
    spi_ll_master_set_mode(hw,mode);
    spi_ll_set_half_duplex(hw,half);
    spi_ll_set_tx_lsbfirst(hw,mode&1);
    spi_ll_set_rx_lsbfirst(hw,mode&1);
    spi_ll_set_command_bitlen(hw,half?12:0);
    spi_ll_set_addr_bitlen(hw,half?40:0);
    if(half) {
        spi_ll_set_command(hw,0xabc,12,mode&1);
        spi_ll_set_address(hw,0x123456789aULL,40,mode&1);
    }
    spi_ll_set_dummy(hw,half?3:0);
    spi_ll_master_set_cs_setup(hw,0);
    spi_ll_master_set_cs_hold(hw,0);
    spi_ll_enable_mosi(hw,true);
    spi_ll_enable_miso(hw,true);
    spi_ll_set_mosi_bitlen(hw,32);
    spi_ll_set_miso_bitlen(hw,32);
    hw->data_buf[0]=0x12345678;
    spi_ll_clear_int_stat(hw);
    spi_ll_enable_int(hw);
    spi_ll_user_start(hw);
    while(!spi_ll_usr_is_done(hw)) {}
    if(spi_ll_get_running_cmd(hw)!=0 || hw->data_buf[0]!=0xffffffffu)return 0;
    spi_ll_clear_int_stat(hw);
    return !spi_ll_usr_is_done(hw);
}

static unsigned validate(void)
{
    unsigned mode;
    for(mode=0;mode<4;++mode)
        if(!sample(&SPI2,mode,false) || !sample(&SPI3,mode,true))return 0;
    return 1;
}

void fixture_main(void)
{
    const int __DECLARE_RCC_ATOMIC_ENV=0;
    spi_ll_enable_bus_clock(SPI2_HOST,true);
    spi_ll_enable_bus_clock(SPI3_HOST,true);
    spi_ll_reset_register(SPI2_HOST);
    spi_ll_reset_register(SPI3_HOST);
    if(validate()) {
        puts_uart("PIO ESP32 SPI2+SPI3 SDK-HAL PASS\r\n");
        while(validate()) {
            volatile unsigned spin;
            for(spin=0;spin<200;++spin) {}
            ((void (*)(uint32_t))0x40008534u)(1000);
        }
    }
    puts_uart("PIO ESP32 SPI FAIL\r\n");
    for(;;)__asm__ volatile("waiti 0");
}
