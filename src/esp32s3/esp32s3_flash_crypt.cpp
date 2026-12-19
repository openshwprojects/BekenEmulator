#include "esp32s3/esp32s3_flash_crypt.h"
#include <string.h>

namespace {
const unsigned UNIT = 0x80;
const u32 PLAIN = 0x00, SIZE = 0x40, DESTINATION = 0x44, PHYSICAL_ADDR = 0x48, TRIGGER = 0x4c;
const u32 RELEASE = 0x50, DESTROY = 0x54, STATE = 0x58, DATE = 0x5c;

/* Multiply the tweak by alpha in GF(2^128), little-endian (IEEE 1619). */
void xts_double(u8 t[16])
{
    u8 carry = 0;
    for (unsigned i = 0; i < 16; ++i) {
        const u8 next = t[i] >> 7;
        t[i] = (u8)((t[i] << 1) | carry);
        carry = next;
    }
    if (carry) t[0] ^= 0x87;
}
}

Esp32s3FlashCrypt::Esp32s3FlashCrypt() : keyed_(false), flash_(0) { reset_engine(); }

void Esp32s3FlashCrypt::set_key(const Bytes &key)
{
    keyed_ = false;
    if (key.size() == 64) {
        keyed_ = data_key_.set_key(key.substr(0, 32)) && tweak_key_.set_key(key.substr(32, 32));
    } else if (key.size() == 32) {
        keyed_ = data_key_.set_key(key.substr(0, 16)) && tweak_key_.set_key(key.substr(16, 16));
    }
    invalidate_all();
}

void Esp32s3FlashCrypt::crypt(u32 address, const u8 *in, u8 *out, unsigned length, bool decrypting) const
{
    for (unsigned done = 0; done + 16 <= length; done += 16) {
        const u32 at = address + done;
        u8 tweak[16] = {0}, t[16];
        const u32 unit = at & ~(UNIT - 1);
        tweak[0] = (u8)unit; tweak[1] = (u8)(unit >> 8); tweak[2] = (u8)(unit >> 16); tweak[3] = (u8)(unit >> 24);
        tweak_key_.encrypt_block(tweak, t);
        /* The unit is processed reversed, so its last 16 bytes are block 0. */
        const unsigned block = 7 - (at & (UNIT - 1)) / 16;
        for (unsigned j = 0; j < block; ++j) xts_double(t);
        u8 x[16], y[16];
        for (unsigned i = 0; i < 16; ++i) x[i] = in[done + 15 - i] ^ t[i];
        if (decrypting) data_key_.decrypt_block(x, y);
        else data_key_.encrypt_block(x, y);
        for (unsigned i = 0; i < 16; ++i) out[done + 15 - i] = y[i] ^ t[i];
    }
}

void Esp32s3FlashCrypt::encrypt(u32 address, const u8 *in, u8 *out, unsigned length) const
{
    crypt(address, in, out, length, false);
}

void Esp32s3FlashCrypt::decrypt(u32 address, const u8 *in, u8 *out, unsigned length) const
{
    crypt(address, in, out, length, true);
}

void Esp32s3FlashCrypt::attach(const Bytes *flash)
{
    flash_ = flash;
    invalidate_all();
}

void Esp32s3FlashCrypt::invalidate_all()
{
    const size_t size = flash_ ? flash_->size() : 0;
    if (plain_.size() != size) plain_.assign(size, '\0');
    valid_.assign((size + UNIT - 1) / UNIT, 0);
}

void Esp32s3FlashCrypt::invalidate(size_t from, size_t to)
{
    for (size_t unit = from / UNIT; unit < valid_.size() && unit * UNIT < to; ++unit) valid_[unit] = 0;
}

const u8 *Esp32s3FlashCrypt::view(size_t physical, size_t length)
{
    if (!flash_ || !keyed_ || physical > flash_->size() || length > flash_->size() - physical) return 0;
    if (plain_.size() != flash_->size()) invalidate_all();
    for (size_t unit = physical / UNIT; unit * UNIT < physical + length; ++unit) {
        if (valid_[unit]) continue;
        const size_t base = unit * UNIT;
        const size_t length_here = flash_->size() - base < UNIT ? flash_->size() - base : UNIT;
        decrypt((u32)base, (const u8 *)flash_->data() + base, (u8 *)&plain_[base], (unsigned)(length_here & ~15u));
        valid_[unit] = 1;
    }
    return (const u8 *)plain_.data() + physical;
}

void Esp32s3FlashCrypt::reset_engine()
{
    memset(buffer_, 0, sizeof(buffer_));
    size_ = destination_ = address_ = state_ = cipher_address_ = 0;
    cipher_.clear();
}

bool Esp32s3FlashCrypt::read(u32 offset, u32 &value) const
{
    value = 0;
    if (offset & 3u) return true;
    if (offset < SIZE) {
        for (unsigned i = 0; i < 4; ++i) value |= (u32)buffer_[offset + i] << (8 * i);
        return true;
    }
    switch (offset) {
    case SIZE: value = size_; break;
    case DESTINATION: value = destination_; break;
    case PHYSICAL_ADDR: value = address_; break;
    case STATE: value = state_; break;
    case DATE: value = 0x20200111u; break;
    default: break;
    }
    return true;
}

bool Esp32s3FlashCrypt::write(u32 offset, u32 value)
{
    if (offset & 3u) return true;
    if (offset < SIZE) {
        for (unsigned i = 0; i < 4; ++i) buffer_[offset + i] = (u8)(value >> (8 * i));
        return true;
    }
    switch (offset) {
    case SIZE: size_ = value & 3u; break;
    case DESTINATION: destination_ = value & 1u; break;
    case PHYSICAL_ADDR: address_ = value & 0x3fffffffu; break;
    case TRIGGER:
        if (value & 1u) {
            /* 16, 32 or 64 bytes at the address, taken from the buffer at the
             * same offset inside the 64-byte window. */
            const unsigned length = 16u << (size_ > 2 ? 2 : size_);
            const u32 start = address_ & ~(length - 1);
            const unsigned offset_in = start & 63u;
            cipher_.assign(length, '\0');
            if (keyed_) encrypt(start, buffer_ + offset_in, (u8 *)&cipher_[0], length);
            else memcpy(&cipher_[0], buffer_ + offset_in, length);
            cipher_address_ = start;
            state_ = 2; /* done, not released */
        }
        break;
    case RELEASE:
        if ((value & 1u) && state_ == 2) state_ = 3;
        break;
    case DESTROY:
        if (value & 1u) {
            memset(buffer_, 0, sizeof(buffer_));
            cipher_.clear();
            state_ = 0;
        }
        break;
    default: break;
    }
    return true;
}
