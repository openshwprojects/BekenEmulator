#ifndef BK_ESP32S3_CRYPTO_H
#define BK_ESP32S3_CRYPTO_H

#include "arch/xtensa/xtensa_cpu.h"
#include "esp32s3/esp32s3_interrupts.h"

/* ESP32-S3 hardware cryptographic accelerators and shared crypto GDMA path:
 * - AES-128/192/256 (0x6003a000..0x6003a0bc, PIO + GDMA PERI_SEL=6, IRQ 77)
 * - SHA-1/224/256/384/512/512_t (0x6003b000..0x6003b0fc, PIO + GDMA PERI_SEL=7, IRQ 78)
 * - RSA / MPI up to 4096 bits (0x6003c000..0x6003c830, MODEXP / MOD_MULT / MULT, IRQ 76) */
namespace esp32s3_crypto {
typedef std::map<u32, u32> Registers;

bool handles(u32 address);
bool read(const Registers &regs, u32 address, u32 &value);
bool write(XtensaBus &bus, Registers &regs, Esp32s3Interrupts &irq,
           u32 address, u32 value, std::string &diag);

void reset_aes(Registers &regs, Esp32s3Interrupts &irq);
void reset_sha(Registers &regs, Esp32s3Interrupts &irq);
void reset_rsa(Registers &regs, Esp32s3Interrupts &irq);

/* Record active GDMA descriptor chain head when IN_LINK / OUT_LINK starts.
 * Returns true if the channel is attached to AES (6) or SHA (7), deferring
 * descriptor completion until the crypto peripheral triggers the transfer. */
bool gdma_link_start(Registers &regs, unsigned channel, bool is_rx, u32 desc);
}

#endif
