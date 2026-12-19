#ifndef BK_ESP32S3_FLASH_CRYPT_H
#define BK_ESP32S3_FLASH_CRYPT_H

#include "common.h"
#include "crypto_prims.h"

/* ESP32-S3 flash encryption: XTS-AES over 128-byte data units, with the
 * conventions of espsecure.py encrypt_flash_data --aes_xts (each unit is
 * processed byte-reversed, tweak = the unit's flash address, little-endian,
 * in a 16-byte block). The key is 64 bytes (XTS-AES-256) or 32 bytes
 * (XTS-AES-128) as eFuse provides it.
 *
 * Two hardware paths use it:
 *  - the manual encryption engine at 0x600cc000 (AES_XTS_* registers in
 *    ESP-IDF hwcrypto_reg.h): software stores 16, 32 or 64 plaintext bytes,
 *    triggers, releases, and the next flash page program writes the
 *    ciphertext to the latched address;
 *  - cache reads of flash while SPI_BOOT_CRYPT_CNT enables encryption, which
 *    see the decrypted view kept here (decrypted lazily per data unit and
 *    invalidated when the flash or the key changes). */
class Esp32s3FlashCrypt {
public:
    Esp32s3FlashCrypt();
    void set_key(const Bytes &key); /* 32 or 64 bytes; anything else removes the key */
    bool has_key() const { return keyed_; }
    /* Whole 16-byte blocks inside one 128-byte unit (address 16-aligned). */
    void encrypt(u32 address, const u8 *in, u8 *out, unsigned length) const;
    void decrypt(u32 address, const u8 *in, u8 *out, unsigned length) const;

    void attach(const Bytes *flash); /* the raw flash the view decrypts */
    void invalidate(size_t from, size_t to);
    void invalidate_all();
    /* Decrypted bytes [physical, physical+length); 0 outside the flash. */
    const u8 *view(size_t physical, size_t length);

    void reset_engine();
    bool read(u32 offset, u32 &value) const;
    bool write(u32 offset, u32 value);
    /* A released result waits for the next page program. */
    bool released() const { return state_ == 3; }
    u32 released_address() const { return cipher_address_; }
    const Bytes &released_data() const { return cipher_; }

private:
    Aes data_key_, tweak_key_;
    bool keyed_;
    const Bytes *flash_;
    Bytes plain_;
    std::vector<u8> valid_;
    u8 buffer_[64];
    u32 size_, destination_, address_, state_, cipher_address_;
    Bytes cipher_;
    void crypt(u32 address, const u8 *in, u8 *out, unsigned length, bool decrypting) const;
};

#endif
