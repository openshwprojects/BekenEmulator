/* Actual installed ESP-IDF SPI DMA LL and unchanged soc/lldesc.c. No
 * external slave is attached; received wire data must therefore be high. */
#include "hal/spi_ll.h"
#include "soc/lldesc.h"
#define REG(address) (*(volatile uint32_t *)(address))

static uint8_t tx[4100] __attribute__((aligned(4)));
static uint8_t rx[4104] __attribute__((aligned(4)));
static lldesc_t out[2],in[2];

static void puts_uart(const char *text)
{
    while(*text)REG(0x3ff40000u)=(unsigned char)*text++;
}

static unsigned sample(spi_dev_t *hw,unsigned channel,unsigned bytes,unsigned mode)
{
    unsigned i;
    const spi_ll_clock_val_t clock=0x3043; // 80MHz APB /4
    spi_ll_master_init(hw);
    spi_ll_master_set_clock_by_reg(hw,&clock);
    spi_ll_master_set_mode(hw,mode);
    spi_ll_set_half_duplex(hw,false);
    spi_ll_set_tx_lsbfirst(hw,mode&1);
    spi_ll_set_rx_lsbfirst(hw,mode&1);
    spi_ll_set_command_bitlen(hw,0);spi_ll_set_addr_bitlen(hw,0);spi_ll_set_dummy(hw,0);
    spi_ll_master_set_cs_setup(hw,0);spi_ll_master_set_cs_hold(hw,0);
    for(i=0;i<bytes;++i) {tx[i]=(uint8_t)(i*13+7);rx[i]=0x55;}
    for(;i<sizeof(rx);++i)rx[i]=0x55;
    lldesc_setup_link(in,rx,bytes,true);
    lldesc_setup_link(out,tx,bytes,false);
    // Same RX-first ordering as the real spi_master driver.
    spi_dma_ll_rx_reset(hw,channel);
    spi_ll_dma_rx_fifo_reset(hw);spi_ll_dma_rx_enable(hw,true);
    spi_dma_ll_rx_start(hw,channel,in);
    spi_dma_ll_tx_reset(hw,channel);
    spi_ll_dma_tx_fifo_reset(hw);spi_ll_dma_tx_enable(hw,true);
    spi_dma_ll_tx_start(hw,channel,out);
    spi_ll_enable_mosi(hw,true);spi_ll_enable_miso(hw,true);
    spi_ll_set_mosi_bitlen(hw,bytes*8);spi_ll_set_miso_bitlen(hw,bytes*8);
    hw->dma_int_clr.val=0x1ff;hw->dma_int_ena.val=0x1e8;
    spi_ll_clear_int_stat(hw);spi_ll_user_start(hw);
    while(!spi_ll_usr_is_done(hw)) {}
    for(i=0;i<bytes;++i)if(rx[i]!=255)return 0;
    if(rx[bytes]!=0x55 || lldesc_get_received_len(in,0)!=(int)bytes)return 0;
    if(in[0].owner || (bytes>4092 && in[1].owner))return 0;
    if((hw->dma_int_st.val&0x1e8)!=0x1e8)return 0;
    hw->dma_int_clr.val=0x1ff;
    if(hw->dma_int_st.val)return 0;
    spi_ll_clear_int_stat(hw);
    return !spi_ll_usr_is_done(hw);
}

static unsigned tx_only(spi_dev_t *hw,unsigned channel)
{
    lldesc_setup_link(out,tx,4,false);
    spi_dma_ll_rx_reset(hw,channel);
    // Classic ESP32 IDF intentionally starts a null RX link for TX-only
    // full duplex. No requested MISO payload may dereference that pointer.
    spi_dma_ll_rx_start(hw,channel,0);
    spi_dma_ll_tx_reset(hw,channel);spi_ll_dma_tx_fifo_reset(hw);
    spi_dma_ll_tx_start(hw,channel,out);
    spi_ll_enable_miso(hw,false);spi_ll_enable_mosi(hw,true);
    spi_ll_set_mosi_bitlen(hw,32);spi_ll_clear_int_stat(hw);
    spi_ll_user_start(hw);
    while(!spi_ll_usr_is_done(hw)) {}
    return !(hw->dma_int_raw.val&7);
}

void fixture_main(void)
{
    const int __DECLARE_RCC_ATOMIC_ENV=0;
    spi_ll_enable_bus_clock(SPI2_HOST,true);spi_ll_enable_bus_clock(SPI3_HOST,true);
    spi_dma_ll_enable_bus_clock(SPI2_HOST,true);spi_dma_ll_reset_register(SPI2_HOST);
    spi_ll_reset_register(SPI2_HOST);spi_ll_reset_register(SPI3_HOST);
    REG(0x3ff005a8u)=(1u<<2)|(2u<<4);
    if(sample(&SPI2,1,4100,0) && sample(&SPI3,2,4100,3) && tx_only(&SPI2,1)) {
        puts_uart("PIO ESP32 SPI DMA SDK PASS\r\n");
        while(sample(&SPI2,1,68,1) && sample(&SPI3,2,68,2))
            ((void (*)(uint32_t))0x40008534u)(1000);
    }
    puts_uart("PIO ESP32 SPI DMA FAIL\r\n");
    for(;;)__asm__ volatile("waiti 0");
}
