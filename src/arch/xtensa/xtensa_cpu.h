/* Little-endian Xtensa interpreter shared by ESP8266 (LX106/call0) and
 * ESP32 (LX6/windowed). The bus owns memory and peripheral policy; the CPU
 * owns architectural state only. Unknown instructions stop at their PC.
 * Encodings: Espressif's Overview of Xtensa ISA, cross-checked against
 * the upstream QEMU Xtensa decoder (the overview contains errata).
 */
#ifndef BK_XTENSA_CPU_H
#define BK_XTENSA_CPU_H

#include "common.h"

class XtensaBus {
public:
    virtual ~XtensaBus() {}
    virtual bool read(u32 address, unsigned size, u32 &value, bool instruction) = 0;
    virtual bool write(u32 address, unsigned size, u32 value) = 0;
    /* A bus may fetch a whole instruction from contiguous executable memory.
     * The default preserves bytewise fault addresses at mapping boundaries. */
    virtual bool fetch_instruction(u32 address, u32 &opcode, unsigned &length, u32 &fault);
    virtual bool external_read(u32, u32 &) { return false; }
    virtual bool external_write(u32, u32) { return false; }
};

enum XtensaResult {
    XTENSA_OK = 0, XTENSA_WAIT, XTENSA_BREAK, XTENSA_INVALID,
    XTENSA_MEMORY_FAULT, XTENSA_EXCEPTION
};

enum XtensaSpecial {
    XT_SR_LBEG = 0, XT_SR_LEND = 1, XT_SR_LCOUNT = 2, XT_SR_SAR = 3,
    XT_SR_BR = 4, XT_SR_LITBASE = 5, XT_SR_SCOMPARE1 = 12,
    XT_SR_WINDOWBASE = 72, XT_SR_WINDOWSTART = 73,
    XT_SR_EPC1 = 177, XT_SR_DEPC = 192,
    XT_SR_INTERRUPT = 226, XT_SR_INTSET = 226, XT_SR_INTCLEAR = 227,
    XT_SR_INTENABLE = 228, XT_SR_PS = 230, XT_SR_VECBASE = 231,
    XT_SR_EXCCAUSE = 232, XT_SR_CCOUNT = 234, XT_SR_PRID = 235, XT_SR_EXCVADDR = 238
};

/* Window overflow check of an instruction that names registers up to a`highest`: the first n in
 * 1..highest/4 whose frame (windowbase+n) mod 16 is marked in windowstart, 0 when none is.
 * (XtensaCpu::check_window; pure, so its unit test can hold it to the frame-by-frame loop.)
 * One test for all the frames instead of a loop per frame: WINDOWSTART's 16 bits twice over,
 * shifted so frame windowbase+1 is bit 0 and masked to the frames asked about; the lowest bit set
 * is the n the frame-by-frame loop stops at. */
inline unsigned xtensa_window_overflow_frame(u32 windowstart, unsigned windowbase, unsigned highest) {
    const unsigned frames = highest / 4;
    if (!frames) return 0;
    const u32 ws = windowstart & 0xffffu;
    u32 ahead = (ws | (ws << 16)) >> ((windowbase + 1) & 15);
    ahead &= frames < 16 ? (1u << frames) - 1 : 0xffffu;
    if (!ahead) return 0;
    unsigned n = 1;
    while (!(ahead & 1u)) { ahead >>= 1; ++n; }
    return n;
}

class XtensaCpu {
public:
    explicit XtensaCpu(XtensaBus &bus, bool windowed = false);
    void reset(u32 pc);
    void set_processor_id(u32 id) { processor_id_=id;sr_[XT_SR_PRID]=id; }
    void set_config_ids(u32 id0, u32 id1) { config_id0_=id0;config_id1_=id1;sr_[176]=id0;sr_[208]=id1; }
    XtensaResult step();
    XtensaResult run(u64 count);
    u32 reg(unsigned index) const;
    void set_reg(unsigned index, u32 value);
    u32 pc() const { return pc_; }
    void set_pc(u32 value) { pc_ = value; waiting_ = false; }
    u32 special(unsigned index) const { return sr_[index & 255]; }
    void set_special(unsigned index, u32 value);
    u32 user(unsigned index) const { return ur_[index & 255]; }
    void set_user(unsigned index, u32 value);
    u32 float_bits(unsigned index) const { return fr_[index & 15]; }
    void set_float_bits(unsigned index, u32 value) { fr_[index & 15] = value; }
    u64 instructions() const { return instructions_; }
    u32 fault_address() const { return fault_address_; }
    u32 last_instruction() const { return instruction_; }
    bool windowed() const { return windowed_; }
    /* ROM interception happens before the callee ENTRY instruction. */
    u32 rom_argument(unsigned index) const;
    void set_instruction_cycles(u32 cycles) { insn_cycles_ = cycles ? cycles : 1; }
    void rom_return(u32 value);
    unsigned pending_call_increment() const { return pending_call_; }
    /* Deliver an interrupt whose peripheral routing has been resolved by
     * the machine. Returns false if masked. level is 1..7. */
    bool interrupt(unsigned level, u32 vector);
    /* Explicitly deliver an architectural fault after the machine decides
     * it has a real handler. Missing devices and unsupported opcodes remain
     * inspectable stops and are never silently converted to guest success. */
    void enter_exception(unsigned cause, u32 address = 0, bool set_address = false);
    void set_irq(unsigned index, bool active = true);
    /* Both are asked for every instruction (and service_interrupts twice), and nearly always the
     * answer is "nothing": that answer stays inline, the rest is a call. */
    bool service_interrupts() {
        if (!(sr_[XT_SR_INTERRUPT] & (sr_[XT_SR_INTENABLE] | (1u << 14)))) return false;
        return service_pending_interrupts();
    }
    /* CCOUNT moves on; CCOMPARE0..2 (special registers 240-242) raise interrupts 6, 15 and 16 when
     * it passes them (only CCOMPARE0 on a core without the windowed option). */
    void advance_cycles(u32 cycles) {
        const u32 previous = sr_[XT_SR_CCOUNT];
        sr_[XT_SR_CCOUNT] = previous + cycles;
        u32 distance = sr_[240] - previous;
        if (distance && distance <= cycles) sr_[XT_SR_INTERRUPT] |= 1u << 6;
        if (!windowed_) return;
        distance = sr_[241] - previous;
        if (distance && distance <= cycles) sr_[XT_SR_INTERRUPT] |= 1u << 15;
        distance = sr_[242] - previous;
        if (distance && distance <= cycles) sr_[XT_SR_INTERRUPT] |= 1u << 16;
    }
    bool cycles_to_next_timer(u32 &cycles) const;
    bool waiting() const { return waiting_; }

private:
    XtensaBus &bus_;
    bool windowed_;
    bool waiting_;
    u32 ar_[64], sr_[256], ur_[256], fr_[16];
    u8 instruction_attr_[8], data_attr_[8];
    u32 pc_, instruction_, fault_address_, processor_id_, config_id0_, config_id1_;
    u64 instructions_;
    unsigned pending_call_;
    u32 insn_cycles_;
    XtensaResult data_read(u32 addr, unsigned size, u32 &value);
    XtensaResult data_write(u32 addr, unsigned size, u32 value);
    XtensaResult execute(u32 insn, unsigned length, u32 &next, bool &jump);
    void call(unsigned increment, u32 return_pc);
    XtensaResult retw(u32 &next);
    bool service_pending_interrupts();
    /* Before most instructions that write a register: with WOE set and EXCM clear (PS bits 18
     * and 4), a register beyond the live frame takes a window overflow exception first. */
    bool check_window(unsigned highest) {
        if (highest < 4 || !windowed_ || (sr_[XT_SR_PS] & 0x40010u) != 0x40000u) return true;
        const unsigned n = xtensa_window_overflow_frame(sr_[XT_SR_WINDOWSTART], sr_[XT_SR_WINDOWBASE], highest);
        return !n || window_overflow(n);
    }
    bool window_overflow(unsigned n);
    bool access_permitted(u32 addr, bool instruction, bool store);
    XtensaResult float_operation(u32 instruction, u32 &next, bool &jump);
};

#endif
