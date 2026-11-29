/* Self-authored ROM compatibility bridges. Xtensa call0 ABI.
 * Rebuild the bytes in esp8266_rom_phy.h with the PlatformIO LX106 tools:
 * xtensa-lx106-elf-gcc -Os -std=gnu99 -ffreestanding -fno-builtin
 *     -mtext-section-literals -nostdlib -Wl,-Ttext=0x40010000 -Wl,--entry=read_mask
 *     src/esp8266/esp8266_rom_i2c.S src/esp8266/esp8266_rom_calibration.c
 *     -o build/esp8266-i2c-mask.elf
 * xtensa-lx106-elf-objcopy -O binary -j .text build/esp8266-i2c-mask.elf
 *     build/esp8266-i2c-mask.bin
 */
.section .text,"ax"
.balign 4
phy_pointer:
    .word 0x3fffc730
.global read_mask
read_mask:
    addi a1, a1, -16
    s32i a0, a1, 0
    s32i a5, a1, 4
    s32i a6, a1, 8
    l32r a0, phy_pointer
    l32i a0, a0, 0
    l32i a0, a0, 144
    callx0 a0
    l32i a4, a1, 4
    l32i a5, a1, 8
    ssr a5
    sra a2, a2
    sub a4, a4, a5
    addi a4, a4, 1
    movi a3, 1
    ssl a4
    sll a3, a3
    addi a3, a3, -1
    and a2, a2, a3
    extui a2, a2, 0, 8
    l32i a0, a1, 0
    addi a1, a1, 16
    ret
.balign 4
.global write_mask
write_mask:
    addi a1, a1, -32
    s32i a0, a1, 0
    s32i a12, a1, 4
    s32i a13, a1, 8
    s32i a14, a1, 12
    s32i a5, a1, 16
    s32i a6, a1, 20
    s32i a7, a1, 24
    mov a12, a2
    mov a13, a3
    mov a14, a4
    l32r a0, phy_pointer
    l32i a0, a0, 0
    l32i a0, a0, 144
    callx0 a0
    l32i a4, a1, 16
    l32i a5, a1, 20
    l32i a6, a1, 24
    sub a4, a4, a5
    addi a4, a4, 1
    movi a3, 1
    ssl a4
    sll a3, a3
    addi a3, a3, -1
    ssl a5
    sll a3, a3
    sll a6, a6
    movi a4, -1
    xor a3, a3, a4
    and a5, a2, a3
    or a5, a5, a6
    extui a5, a5, 0, 8
    mov a2, a12
    mov a3, a13
    mov a4, a14
    l32r a0, phy_pointer
    l32i a0, a0, 0
    l32i a0, a0, 152
    callx0 a0
    l32i a0, a1, 0
    l32i a12, a1, 4
    l32i a13, a1, 8
    l32i a14, a1, 12
    addi a1, a1, 32
    ret
.balign 4
.global pbus_tx_off
pbus_tx_off:
    /* Each callback may replace the table, so resolve it at every call. */
    addi a1, a1, -16
    s32i a0, a1, 0
    l32r a0, phy_pointer
    l32i a0, a0, 0
    l32i a0, a0, 172
    movi a2, 6
    movi a3, 1
    movi a4, 0
    callx0 a0
    l32r a0, phy_pointer
    l32i a0, a0, 0
    l32i a0, a0, 172
    movi a2, 1
    movi a3, 1
    movi a4, 12
    callx0 a0
    l32r a0, phy_pointer
    l32i a0, a0, 0
    l32i a0, a0, 172
    movi a2, 2
    movi a3, 1
    movi a4, 0
    callx0 a0
    l32i a0, a1, 0
    addi a1, a1, 16
    ret
.balign 4
rf_base: .word 0x60009a00
pbus_base: .word 0x60000200
workmode_mask: .word 0xf7ffffff
.global pbus_workmode
pbus_workmode:
    addi a1, a1, -16
    s32i a0, a1, 0
    movi a7, -2
    l32r a3, rf_base
    l32r a6, pbus_base
    memw
    l32i a5, a6, 0x394
    and a5, a5, a7
    memw
    s32i a5, a6, 0x394
    l32r a4, workmode_mask
    memw
    l32i a2, a3, 0x108
    and a2, a2, a4
    memw
    s32i a2, a3, 0x108
    l32r a0, phy_pointer
    l32i a0, a0, 0
    l32i a0, a0, 120
    callx0 a0
    l32i a0, a1, 0
    addi a1, a1, 16
    ret

/* Fixed silicon analog initialization sequences; all writes still pass
 * through the SDK-patchable I2C callback in the guest PHY table. */
.balign 4
rx_config:
    .byte 0x61,1,8,0x11, 0x61,1,6,0x15, 0x61,1,7,0x51
    .byte 0x64,0,4,0x79, 0x64,0,7,0x7b
tx_config:
    .byte 0x6b,2,1,0x68, 0x6b,2,2,0x0f, 0x6b,2,3,0xa8
    .byte 0x6b,2,4,0x06, 0x6b,2,5,0x08, 0x6b,2,6,0xb8
    .byte 0x6b,2,7,0x5b, 0x6b,2,8,0x04, 0x6b,2,9,0x00
    .byte 0x6b,2,10,0x74, 0x6b,2,11,0x07
rfpll_config:
    .byte 0x62,1,10,0xa6, 0x62,1,10,0xa7, 0x62,1,10,0xa5
    .byte 0x63,0,1,0xf3, 0x62,1,11,0xc0
rx_config_pointer: .word rx_config
tx_config_pointer: .word tx_config
rfpll_config_pointer: .word rfpll_config
.global chip_v5_rx_init
chip_v5_rx_init:
    l32r a2,rx_config_pointer
    movi a3,5
    j analog_sequence
.global chip_v5_tx_init
chip_v5_tx_init:
    l32r a2,tx_config_pointer
    movi a3,11
    j analog_sequence
.global rfpll_reset
rfpll_reset:
    l32r a2,rfpll_config_pointer
    movi a3,5
analog_sequence:
    addi a1,a1,-16
    s32i a0,a1,0
    s32i a12,a1,4
    s32i a13,a1,8
    mov a12,a2
    mov a13,a3
analog_next:
    l8ui a2,a12,0
    l8ui a3,a12,1
    l8ui a4,a12,2
    l8ui a5,a12,3
    l32r a0,phy_pointer
    l32i a0,a0,0
    l32i a0,a0,152
    callx0 a0
    addi a12,a12,4
    addi a13,a13,-1
    bnez a13,analog_next
    l32i a0,a1,0
    l32i a12,a1,4
    l32i a13,a1,8
    addi a1,a1,16
    ret

/* RF PLL startup writes through the SDK-patchable analog callback. */
.align 4
rfpll_init_config:
    .byte 0x62,1,0,0x5f, 0x62,1,0,0x7f, 0x62,1,0,0x3f
rfpll_init_pointer: .word rfpll_init_config
.global rfpll_init
rfpll_init:
    l32r a2,rfpll_init_pointer
    movi a3,3
    j analog_sequence

/* The SDK supplies three synthesizer coefficients in guest memory. Read each
 * immediately before its callback, as the native wrapper does. */
.global rfpll_setfreq
rfpll_setfreq:
    addi a1,a1,-16
    s32i a0,a1,0
    s32i a12,a1,4
    s32i a13,a1,8
    mov a12,a2
    movi a13,3
    movi a2,0x63
    movi a3,0
    movi a4,0
    movi a5,7
    l32r a0,phy_pointer
    l32i a0,a0,0
    l32i a0,a0,152
    callx0 a0
rfpll_freq_next:
    movi a2,0x63
    movi a3,0
    mov a4,a13
    l8ui a5,a12,0
    l32r a0,phy_pointer
    l32i a0,a0,0
    l32i a0,a0,152
    callx0 a0
    addi a12,a12,1
    addi a13,a13,1
    blti a13,6,rfpll_freq_next
    movi a2,0x63
    movi a3,0
    movi a4,0
    movi a5,23
    l32r a0,phy_pointer
    l32i a0,a0,0
    l32i a0,a0,152
    callx0 a0
    l32i a0,a1,0
    l32i a12,a1,4
    l32i a13,a1,8
    addi a1,a1,16
    ret

/* rom_sar_init40006738 sets the SAR clock latch before two masked writes. */
.balign 4
sar_base: .word 0x60000600
sar_enable: .word 0x02000000
.global sar_init
sar_init:
    addi a1,a1,-16
    s32i a0,a1,0
    l32r a8,sar_base
    l32r a9,sar_enable
    memw
    l32i a10,a8,0x110
    or a10,a10,a9
    memw
    s32i a10,a8,0x110
    movi a2,0x6c
    movi a3,2
    movi a4,0
    movi a5,4
    movi a6,4
    movi a7,1
    l32r a0,phy_pointer
    l32i a0,a0,0
    l32i a0,a0,156
    callx0 a0
    movi a2,0x6c
    movi a3,2
    movi a4,1
    movi a5,1
    movi a6,0
    movi a7,2
    l32r a0,phy_pointer
    l32i a0,a0,0
    l32i a0,a0,156
    callx0 a0
    l32i a0,a1,0
    addi a1,a1,16
    ret

/* PBUS power and mode wrappers retain the writable PHY callback chain.
 * The input gain belongs to the caller, so save it across callbacks. */
.macro phy_call offset
    l32r a0,phy_pointer
    l32i a0,a0,0
    l32i a0,a0,\offset
    callx0 a0
.endm
.macro pbus_write block,reg,data
    movi a2,\block
    movi a3,\reg
    movi a4,\data
    phy_call 172
.endm
.balign 4
.global pbus_rx_off
pbus_rx_off:
    addi a1,a1,-16
    s32i a0,a1,0
    mov a4,a2
    movi a2,2
    movi a3,1
    phy_call 172
    pbus_write 3,1,0
    pbus_write 3,2,0
    l32i a0,a1,0
    addi a1,a1,16
    ret
.balign 4
.global pbus_rx_on
pbus_rx_on:
    addi a1,a1,-16
    s32i a0,a1,0
    pbus_write 2,1,0x184
    pbus_write 3,2,6
    l32i a0,a1,0
    addi a1,a1,16
    ret
.balign 4
.global pbus_tx_on
pbus_tx_on:
    movi a3,95
    j pbus_tx_enable
.global pbus_tx_on_low
pbus_tx_on_low:
    movi a3,0
pbus_tx_enable:
    addi a1,a1,-16
    s32i a0,a1,0
    s32i a2,a1,4
    s32i a3,a1,8
    pbus_write 2,1,1
    movi a2,7
    movi a3,1
    l32i a4,a1,8
    phy_call 172
    movi a2,0
    movi a3,1
    l32i a4,a1,4
    phy_call 172
    pbus_write 1,1,127
    pbus_write 6,1,127
    l32i a0,a1,0
    addi a1,a1,16
    ret
.balign 4
.global pbus_enter_debugmode
pbus_enter_debugmode:
    addi a1,a1,-16
    s32i a0,a1,0
    s32i a2,a1,4
    phy_call 160
    movi a2,1
    phy_call 192
    l32i a2,a1,4
    phy_call 208
    l32i a0,a1,0
    addi a1,a1,16
    ret
.balign 4
.global pbus_exit_debugmode
pbus_exit_debugmode:
    addi a1,a1,-16
    s32i a0,a1,0
    phy_call 200
    phy_call 196
    phy_call 188
    l32i a0,a1,0
    addi a1,a1,16
    ret
.balign 4
mac_base: .word 0x3ff20a00
debug_flag: .word 0x08000000
delay_entry: .word 0x40002ecc
.global pbus_debugmode
pbus_debugmode:
    addi a1,a1,-16
    s32i a0,a1,0
    l32r a2,pbus_base
    memw
    l32i a2,a2,0x394
    bbsi a2,0,pbus_debug_latch
    l32r a6,mac_base
    memw
    l32i a6,a6,0x270
    bbci a6,1,pbus_debug_latch
    phy_call 116
    movi a2,5
    l32r a0,delay_entry
    callx0 a0
pbus_debug_poll:
    movi a2,2
    movi a3,1
    phy_call 176
    movi a3,0x184
    bnall a2,a3,pbus_debug_poll
    movi a2,3
    movi a3,2
    phy_call 176
    movi a3,6
    and a2,a2,a3
    bnei a2,6,pbus_debug_poll
pbus_debug_latch:
    l32r a9,debug_flag
    l32r a8,rf_base
    memw
    l32i a7,a8,0x108
    or a7,a7,a9
    memw
    s32i a7,a8,0x108
    l32r a5,pbus_base
    memw
    l32i a4,a5,0x394
    movi a6,1
    or a4,a4,a6
    memw
    s32i a4,a5,0x394
    l32i a0,a1,0
    addi a1,a1,16
    ret

.balign 4
power_sar_base: .word 0x60000a00
power_route_mask0: .word 0xffdfffff
power_route_mask1: .word 0xff7fffff
.global en_pwdet
en_pwdet:
    addi a1,a1,-16
    s32i a0,a1,0
    s32i a2,a1,4
    phy_call 76
    l32r a2,power_sar_base
    l32r a6,power_route_mask0
    memw
    l32i a5,a2,0x35c
    and a5,a5,a6
    memw
    s32i a5,a2,0x35c
    l32r a4,power_route_mask1
    memw
    l32i a3,a2,0x35c
    and a3,a3,a4
    memw
    s32i a3,a2,0x35c
    l32i a8,a1,4
    beqz a8,power_disable
    bnei a8,1,power_done
    memw
    l32i a7,a2,0x350
    movi a8,1
    or a7,a7,a8
    j power_write
power_disable:
    memw
    l32i a7,a2,0x350
    movi a8,-2
    and a7,a7,a8
power_write:
    memw
    s32i a7,a2,0x350
power_done:
    l32i a0,a1,0
    addi a1,a1,16
    ret

/* ROM tone setup accepts six register arguments and three stack arguments.
 * Keep the caller's stack fields and SDK-patched TX clock callback visible. */
.balign 4
tone_preserve: .word 0xf0000000
tone3_preserve: .word 0xe0000000
tone_disable: .word 0xfffbffff
.global start_tx_tone
start_tx_tone:
    addi a1,a1,-32
    s32i a0,a1,0
    s32i a2,a1,4
    s32i a3,a1,8
    s32i a4,a1,12
    s32i a5,a1,16
    s32i a6,a1,20
    s32i a7,a1,24
    movi a2,1
    phy_call 60
    l32r a8,pbus_base
    l32r a9,tone_preserve
    movi a10,256
    l32i a2,a1,4
    beqz a2,tone_second
    l32i a3,a1,8
    l32i a4,a1,12
    sub a4,a10,a4
    extui a4,a4,0,8
    slli a4,a4,10
    or a3,a3,a4
    slli a4,a2,18
    or a3,a3,a4
    memw
    l32i a5,a8,0x3b8
    and a5,a5,a9
    or a5,a5,a3
    memw
    s32i a5,a8,0x3b8
tone_second:
    l32i a2,a1,16
    beqz a2,tone_third
    l32i a3,a1,20
    l32i a4,a1,24
    sub a4,a10,a4
    extui a4,a4,0,8
    slli a4,a4,10
    or a3,a3,a4
    slli a4,a2,18
    or a3,a3,a4
    memw
    l32i a5,a8,0x3bc
    and a5,a5,a9
    or a5,a5,a3
    memw
    s32i a5,a8,0x3bc
tone_third:
    l8ui a2,a1,32
    beqz a2,tone_return
    l16si a3,a1,36
    l8ui a4,a1,40
    sub a4,a10,a4
    extui a4,a4,0,8
    slli a4,a4,10
    or a3,a3,a4
    slli a4,a2,18
    or a3,a3,a4
    slli a4,a2,28
    or a3,a3,a4
    l32r a9,tone3_preserve
    memw
    l32i a5,a8,0x3c4
    and a5,a5,a9
    or a5,a5,a3
    memw
    s32i a5,a8,0x3c4
tone_return:
    l32i a0,a1,0
    addi a1,a1,32
    ret
.balign 4
.global stop_tx_tone
stop_tx_tone:
    addi a1,a1,-16
    s32i a0,a1,0
    l32r a8,pbus_base
    l32r a9,tone_disable
    beqi a2,1,tone_stop_first
    beqi a2,2,tone_stop_second
    beqi a2,3,tone_stop_third
    memw
    l32i a3,a8,0x3b8
    and a3,a3,a9
    memw
    s32i a3,a8,0x3b8
    memw
    l32i a3,a8,0x3bc
    and a3,a3,a9
    memw
    s32i a3,a8,0x3bc
tone_stop_third:
    memw
    l32i a3,a8,0x3c4
    and a3,a3,a9
    memw
    s32i a3,a8,0x3c4
    j tone_stop_clock
tone_stop_first:
    memw
    l32i a3,a8,0x3b8
    and a3,a3,a9
    memw
    s32i a3,a8,0x3b8
    j tone_stop_clock
tone_stop_second:
    memw
    l32i a3,a8,0x3bc
    and a3,a3,a9
    memw
    s32i a3,a8,0x3bc
tone_stop_clock:
    movi a2,0
    phy_call 60
    l32i a0,a1,0
    addi a1,a1,16
    ret
.balign 4
.global set_txclk_en,set_rxclk_en
set_txclk_en:
    movi a8,6
    movi a9,0
    j set_phy_clock
set_rxclk_en:
    movi a8,5
    movi a9,1
set_phy_clock:
    addi a1,a1,-16
    s32i a0,a1,0
    s32i a2,a1,4
    s32i a9,a1,8
    mov a7,a2
    movi a2,0x77
    movi a3,0
    movi a4,28
    mov a5,a8
    mov a6,a8
    phy_call 156
    l32i a7,a1,4
    l32i a5,a1,8
    mov a6,a5
    movi a2,0x7c
    movi a3,1
    movi a4,21
    phy_call 156
    l32i a0,a1,0
    addi a1,a1,16
    ret

.balign 4
.global get_power_db
get_power_db:
    addi a1,a1,-16
    s32i a0,a1,12
    s32i a2,a1,4
    mov a2,a1
    addi a3,a1,2
    phy_call 36
    l16si a2,a1,0
    movi a3,3
    phy_call 56
    s32i a2,a1,8
    l16si a2,a1,2
    movi a3,3
    phy_call 56
    l32i a3,a1,8
    sub a3,a3,a2
    l32i a2,a1,4
    add a2,a2,a3
    slli a2,a2,16
    srai a2,a2,16
    l32i a0,a1,12
    addi a1,a1,16
    ret
.balign 4
.global get_fm_sar_dout
get_fm_sar_dout:
    addi a1,a1,-32
    s32i a0,a1,16
    s32i a2,a1,24
    s32i a3,a1,28
    l32r a8,power_sar_base
    movi a4,-3
    memw
    l32i a5,a8,0x350
    and a5,a5,a4
    memw
    s32i a5,a8,0x350
    memw
    l32i a5,a8,0x350
    movi a4,2
    or a5,a5,a4
    memw
    s32i a5,a8,0x350
    movi a2,25
    l32r a0,delay_entry
    callx0 a0
    l32r a8,power_sar_base
    movi a3,0
fm_sar_sample:
    addx4 a4,a3,a8
    memw
    l32i a4,a4,0x380
    extui a4,a4,0,12
    neg a4,a4
    addmi a4,a4,0x800
    addx2 a5,a3,a1
    s16i a4,a5,0
    addi a3,a3,1
    bnei a3,8,fm_sar_sample
    l16ui a3,a1,2
    l16ui a4,a1,4
    l16ui a5,a1,6
    add a3,a3,a4
    add a3,a3,a5
    l16ui a6,a1,12
    l16ui a7,a1,14
    add a6,a6,a7
    addx2 a6,a6,a6
    subx2 a3,a3,a6
    l32i a2,a1,24
    s16i a3,a2,0
    l16ui a3,a1,8
    l16ui a4,a1,10
    add a3,a3,a4
    addx2 a3,a3,a3
    sub a3,a3,a6
    l32i a4,a1,28
    s16i a3,a4,0
    l32i a0,a1,16
    addi a1,a1,32
    ret

.balign 4
signed_divide: .word 0x4000dc88
.global txtone_linear_pwr
txtone_linear_pwr:
    addi a1,a1,-32
    s32i a0,a1,4
    s32i a12,a1,8
    s32i a13,a1,12
    s32i a14,a1,16
    s32i a15,a1,20
    mov a14,a2
    mov a15,a3
    movi a12,0
    beqz a14,linear_power_return
    movi a13,0
linear_power_sample:
    mov a2,a1
    addi a3,a1,2
    phy_call 36
    l16si a2,a1,0
    l16si a3,a1,2
    ssl a15
    sll a2,a2
    movi a4,1
    moveqz a3,a4,a3
    s16i a3,a1,2
    l32r a0,signed_divide
    callx0 a0
    add a12,a12,a2
    slli a12,a12,16
    srai a12,a12,16
    addi a13,a13,1
    extui a13,a13,0,8
    bne a14,a13,linear_power_sample
linear_power_return:
    mov a2,a12
    l32i a0,a1,4
    l32i a12,a1,8
    l32i a13,a1,12
    l32i a14,a1,16
    l32i a15,a1,20
    addi a1,a1,32
    ret
.balign 4
.global rfcal_txiq_set_reg
rfcal_txiq_set_reg:
    addi a1,a1,-32
    s32i a0,a1,0
    s32i a12,a1,4
    s32i a13,a1,8
    s32i a14,a1,12
    s32i a15,a1,16
    mov a13,a3
    mov a14,a4
    movi a5,31
    movi a6,15
    movnez a5,a6,a13
    movi a15,0
    bnez a14,iq_trim_sign_magnitude
    bge a5,a2,iq_trim_lower
    mov a2,a5
iq_trim_lower:
    neg a6,a5
    bge a2,a6,iq_trim_signed
    mov a2,a6
iq_trim_signed:
    slli a12,a2,24
    srai a12,a12,24
    j iq_trim_amplitude
iq_trim_sign_magnitude:
    mov a12,a2
    bgez a2,iq_trim_limit
    movi a15,1
    neg a12,a2
    slli a12,a12,24
    srai a12,a12,24
iq_trim_limit:
    bge a5,a12,iq_trim_limited
    mov a12,a5
iq_trim_limited:
    slli a12,a12,24
    srai a12,a12,24
    movi a2,0x77
    movi a3,0
    movi a4,15
    movi a5,6
    beqz a13,iq_trim_polarity
    movi a4,16
    movi a5,0
iq_trim_polarity:
    mov a6,a5
    mov a7,a15
    phy_call 156
iq_trim_amplitude:
    movi a2,0x77
    movi a3,0
    movi a4,17
    movi a5,5
    movi a6,0
    extui a7,a12,0,6
    beqz a13,iq_trim_write
    movi a4,16
    movi a5,7
    movi a6,3
    extui a7,a12,0,5
iq_trim_write:
    phy_call 156
    mov a2,a12
    bnone a15,a14,iq_trim_return
    neg a2,a12
    slli a2,a2,24
    srai a2,a2,24
iq_trim_return:
    l32i a0,a1,0
    l32i a12,a1,4
    l32i a13,a1,8
    l32i a14,a1,12
    l32i a15,a1,16
    addi a1,a1,32
    ret
