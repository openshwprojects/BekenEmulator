/* Compile the installed Arduino ESP8266 SPI driver unchanged. Pin setup is
 * explicit because this freestanding fixture has no Arduino runtime. No
 * external slave is attached, so every sampled MISO bit must be high. */
#include <SPI.h>

static void output(const char *text)
{
    while(*text)U0F=(unsigned char)*text++;
}

static void failure()
{
    output("PIO ESP8266 HSPI FAIL\r\n");
    for(;;)__asm__ volatile("waiti 15");
}

static void check_transfers(SPIClass &spi)
{
    const unsigned char modes[]={SPI_MODE0,SPI_MODE1,SPI_MODE2,SPI_MODE3};
    for(unsigned mode=0;mode<4;++mode)for(unsigned lsb=0;lsb<2;++lsb) {
        spi.setDataMode(modes[mode]);spi.setBitOrder(lsb?LSBFIRST:MSBFIRST);
        if(spi.transfer(0x96)!=0xff || spi.transfer16(0x1296)!=0xffff)failure();
        unsigned long tx[16],rx[16];
        for(unsigned i=0;i<16;++i){tx[i]=0x12345678u+i;rx[i]=0;}
        spi.transferBytes((const unsigned char *)tx,(unsigned char *)rx,64);
        for(unsigned i=0;i<16;++i)if(rx[i]!=0xffffffffu)failure();
        if((SPI1CMD&SPIBUSY) || !(SPI1S&SPISTRIS))failure();
        SPI1S&=~SPISTRIS;
        if(SPI1S&SPISTRIS)failure();
    }
}

extern "C" void fixture_main()
{
    // HSPI SPI1 stays separate from cache/flash SPI0. Configure the four
    // normal mux signals and use the same USER setting as SPIClass::begin.
    GPMUX=0;
    GPF12=(GPF12&~(7u<<4));GPF13=(GPF13&~(7u<<4));
    GPF14=(GPF14&~(7u<<4));GPF15=(GPF15&~(7u<<4));
    SPI1C=0;SPI1C1=0;SPI1C2=0;SPI1P=6;SPI1S=0;
    SPI1U=SPIUMOSI|SPIUDUPLEX|SPIUSSE;
    SPIClass spi;spi.setClockDivider(0x3043); // APB80MHz /4
    check_transfers(spi);
    output("PIO ESP8266 HSPI Arduino PASS\r\n");
    for(;;) {
        check_transfers(spi);
        ((void (*)(unsigned))0x40002ecc)(1000);
    }
}
