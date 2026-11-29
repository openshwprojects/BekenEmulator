#ifndef BK_ESP8266_ROM_CRYPTO_H
#define BK_ESP8266_ROM_CRYPTO_H
#include "arch/xtensa/xtensa_cpu.h"

/* ESP8266 mask-ROM SHA1 ABI, from eagle.rom.addr.v6.ld. All streaming state
 * lives in the caller's 92-byte context; these helpers keep no host state.
 * args[6] is the CALL0 stack argument used only by sha1_prf. Checked memory
 * excludes MMIO, bounds individual buffers to16MiB and bounds PBKDF2 work
 * to16Mi block iterations. Native execution remains available for callers
 * outside these accelerated-call limits. */
namespace esp8266_rom_crypto {
bool call(XtensaBus &bus,u32 entry,const u32 args[7],u32 &result,std::string *error=0);
}
#endif
