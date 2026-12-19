#ifndef BK_ESP32S3_EFUSE_H
#define BK_ESP32S3_EFUSE_H

#include "common.h"

/* ESP32-S3 eFuse controller (ESP-IDF components/soc/esp32s3/include/soc/
 * efuse_reg.h, efuse/esp32s3/esp_efuse_table.csv).
 *
 * Eleven blocks of one-time-programmable bits: BLOCK0 (6 words: WR_DIS and
 * the five "repeat" system words), BLOCK1 (6 words: MAC, chip data), BLOCK2
 * to BLOCK10 (8 words; BLOCK4..9 are KEY0..KEY5). A PGM command with the
 * program op code ORs PGM_DATA into the selected block; bits never return to
 * 0. A READ command loads the blocks into the RD_* registers, which is what
 * software and the hardware consumers see. Write protection (WR_DIS) is
 * applied per key, user and system-data block; read protection (RD_DIS)
 * hides BLOCK4..10 from software reads but not from the flash-encryption
 * engine. Reed-Solomon check values are accepted and not verified, and no
 * coding errors are reported. */
class Esp32s3Efuse {
public:
    enum { BLOCKS = 11, WORDS = 8, IMAGE_BYTES = BLOCKS * WORDS * 4 };
    enum KeyPurpose { USER = 0, XTS_AES_256_KEY_1 = 2, XTS_AES_256_KEY_2 = 3, XTS_AES_128_KEY = 4,
                      SECURE_BOOT_DIGEST0 = 9, SECURE_BOOT_DIGEST1 = 10, SECURE_BOOT_DIGEST2 = 11 };
    Esp32s3Efuse();
    void factory_reset();      /* a new chip: MAC and calibration data, nothing else burned */
    void load();               /* chip reset: the controller loads every block */
    bool read(u32 offset, u32 &value) const;
    bool write(u32 offset, u32 value);
    bool interrupt() const { return (raw_ & int_ena_) != 0; }
    /* True once after a READ command changed what the hardware uses. */
    bool take_changed() { const bool c = changed_; changed_ = false; return c; }

    /* Loaded values as the hardware consumes them (read protection ignored). */
    u32 field(unsigned block, unsigned bit, unsigned width) const;
    bool flash_encryption() const;      /* SPI_BOOT_CRYPT_CNT has an odd number of bits */
    bool secure_boot() const { return field(0, 116, 1) != 0; }
    unsigned key_purpose(unsigned key) const;
    /* The XTS-AES key in the byte order espsecure uses for a key file:
     * 64 bytes for XTS_AES_256_KEY_1 + _2, 32 for XTS_AES_128_KEY. Empty when
     * no key block has an XTS purpose. */
    Bytes xts_key() const;

    /* Raw burned bits, BLOCK0..10, 8 little-endian words each (BLOCK0 and
     * BLOCK1 use the first 6). For persisting a chip across emulator runs. */
    Bytes image() const;
    bool set_image(const Bytes &image);

private:
    u32 blocks_[BLOCKS][WORDS];
    u32 loaded_[BLOCKS][WORDS];
    u32 pgm_[WORDS], check_[3];
    u32 clk_, conf_, dac_, rd_tim_, wr_tim1_, wr_tim2_, raw_, int_ena_;
    bool changed_;
    static unsigned words(unsigned block) { return block <= 1 ? 6u : 8u; }
    bool block_write_protected(unsigned block) const;
    void program(unsigned block);
};

#endif
