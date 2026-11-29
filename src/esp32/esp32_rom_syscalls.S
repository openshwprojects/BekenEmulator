/* Self-authored windowed-ABI bridge for non-reentrant libc entry points.
 * The dispatcher supplies the corresponding _xxx_r ROM address in a5.
 * Both __getreent and the syscall execute the firmware's current callbacks;
 * no host filesystem operation or synthetic descriptor is involved.
 * Regenerate with xtensa-esp32-elf-as, ld -Ttext=0x40000240, objcopy -O binary.
 */
    .section .text
    .align 4
.Lgetreent:
    .word 0x4000be8c
    .global esp32_syscall_bridge
esp32_syscall_bridge:
    entry a1,32
    l32r a8,.Lgetreent
    callx8 a8
    mov a11,a2
    mov a12,a3
    mov a13,a4
    mov a8,a5
    callx8 a8
    mov a2,a10
    retw.n
