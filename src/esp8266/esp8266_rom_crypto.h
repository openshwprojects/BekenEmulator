#ifndef BK_ESP8266_ROM_CRYPTO_H
#define BK_ESP8266_ROM_CRYPTO_H
#include "arch/xtensa/xtensa_cpu.h"

/* ESP8266 mask-ROM wpa_supplicant crypto ABI, from eagle.rom.addr.v6.ld:
 * SHA1, HMAC-SHA1, PBKDF2, MD5 vectors and HMAC-MD5, AES key unwrap, AES-128
 * (rijndael-alg-fst.c's schedule, round keys as native words) and RC4.
 * All streaming state lives in the caller's 92-byte context; these helpers
 * keep no host state.
 * args[6] is the CALL0 stack argument used only by sha1_prf. Checked memory
 * excludes MMIO, bounds individual buffers to16MiB and bounds PBKDF2 work
 * to16Mi block iterations. Native execution remains available for callers
 * outside these accelerated-call limits. */
namespace esp8266_rom_crypto {
bool call(XtensaBus &bus,u32 entry,const u32 args[7],u32 &result,std::string *error=0);
/* aes_decrypt_init keeps its schedule in this ROM-owned buffer. */
const u32 AES_DECRYPT_BUFFER=0x3fffea80u;
/* AES tables the ROM fills in its data RAM at reset (Te0, rcons, Td0, Td4s),
 * which the SDK's own AES code reads too. */
const u32 TE0=0x3fffccf0u,RCONS=0x3fffd0f0u,TD0=0x3fffd100u,TD4S=0x3fffd500u;
/* Fill them in internal DRAM, whose image starts at 0x3ffe8000. */
void initialize(Bytes &dram);
}
#endif
