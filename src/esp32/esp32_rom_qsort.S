/* Self-authored windowed-ABI Shellsort for built-in ESP32 ROM qsort.
 * Executes the guest's comparator callback natively via callx8 for arbitrary
 * element sizes and counts without heap allocation or host callback emulation.
 * Regenerate with xtensa-esp32-elf-gcc -Os -fno-builtin -ffreestanding
 * -nostdlib -Wl,-e,esp32_rom_qsort,-Ttext=0x40000280 and objcopy -O binary.
 */
    .text
    .align 4
    .global esp32_rom_qsort
    .type esp32_rom_qsort, @function
esp32_rom_qsort:
    entry   sp, 64
    s32i.n  a2, sp, 8
    s32i.n  a3, sp, 0
    movi.n  a2, 1
    movi.n  a3, 0
    s32i.n  a5, sp, 4
    moveqz  a3, a2, a4
    extui   a5, a3, 0, 8
    bnez.n  a3, .Ldone
    l32i.n  a3, sp, 4
    movnez  a2, a5, a3
    bnez.n  a2, .Ldone
    l32i.n  a6, sp, 0
    srli    a2, a6, 1
    j       .Lgap
.Linner:
    sub     a13, a13, a2
    l32i.n  a8, sp, 4
    s32i.n  a12, sp, 12
    s32i.n  a13, sp, 16
    mov.n   a11, a7
    mov.n   a10, a6
    callx8  a8
    l32i.n  a12, sp, 12
    l32i.n  a13, sp, 16
    bgei    a10, 1, .Lswap
.Lnext_i:
    addi.n  a3, a3, 1
    add.n   a5, a5, a4
    j       .Louter
.Lswap:
    mov.n   a8, a4
    movi.n  a10, 1
    movi.n  a9, 0
    moveqz  a8, a10, a4
    loop    a8, .Lswap_end
    add.n   a10, a7, a9
    add.n   a11, a6, a9
    l8ui    a15, a10, 0
    l8ui    a14, a11, 0
    s8i     a15, a11, 0
    s8i     a14, a10, 0
    addi.n  a9, a9, 1
.Lswap_end:
    sub     a6, a6, a12
    sub     a7, a7, a12
.Lcheck_j:
    bgeu    a13, a2, .Linner
    j       .Lnext_i
.Louter:
    l32i.n  a6, sp, 0
    bgeu    a3, a6, .Lshrink
    add.n   a7, a12, a5
    mov.n   a6, a5
    mov.n   a13, a3
    j       .Lcheck_j
.Lshrink:
    srli    a2, a2, 1
.Lgap:
    beqz.n  a2, .Ldone
    l32i.n  a5, sp, 8
    mull    a12, a2, a4
    mov.n   a3, a2
    j       .Louter
.Ldone:
    retw.n
