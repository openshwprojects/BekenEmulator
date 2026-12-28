#ifndef BK_ESP_WIFI_CRYPTO_H
#define BK_ESP_WIFI_CRYPTO_H
#include "common.h"

/* Classic Espressif MAC key RAM and CCMP/TKIP data path. This layer consumes
 * guest-programmed keys and IVs; firmware owns PN generation and replay
 * policy. TKIP currently requires a complete unfragmented MSDU; fragmented
 * MIC-bypass descriptors and Michael-error reporting are not modeled.
 * No host-side association or synthetic decryption status is used. */
namespace esp_wifi_crypto {
typedef std::map<u32,u32> Registers;
enum Chip { ESP32, ESP32S3, ESP8266 };
enum Failure { NONE, DISABLED, NO_KEY, AUTHENTICATION, BAD_ICV, BAD_MIC,
               INVALID_HEADER, UNSUPPORTED };
struct Key {
    bool valid;
    unsigned cipher,interface_id,key_id,match;
    Bytes address,temporal,receive_mic,transmit_mic;
    Key():valid(false),cipher(0),interface_id(0),key_id(0),match(0) {}
};
bool read_key(const Registers &,Chip,unsigned index,Key &);
/* Determine a transmit interface from the MAC transmitter address. */
bool transmit_interface(const Registers &,Chip,const Bytes &,unsigned &);
/* Structural validation before a key is selected; the selected key's cipher
 * controls actual authentication, so ambiguous IV bytes cannot change it. */
bool valid_protected_frame(const Bytes &);
/* Prepared TX has MAC + guest IV + plaintext + reserved MIC/trailer bytes
 * (8 for CCMP,12 for TKIP), and no FCS. Result length is unchanged. */
bool encrypt(const Registers &,Chip,unsigned interface_id,const Bytes &prepared,
             Bytes &wire,std::string *error=0);
/* RX preserves MAC,IV and trailers in DMA. Authenticated encrypted fields
 * become plaintext; the SDK decapsulator reads PN and strips IV/trailers.
 * DISABLED/NO_KEY/authentication failures are RF drops. INVALID_HEADER and
 * UNSUPPORTED identify unsupported host input or hardware-model paths.
 * BAD_ICV and BAD_MIC remain distinct for future guest error metadata. */
bool decrypt(const Registers &,Chip,unsigned interface_id,const Bytes &wire,
             Bytes &dma,std::string *error=0,Failure *failure=0);
}
#endif
