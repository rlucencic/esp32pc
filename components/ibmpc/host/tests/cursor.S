/* The VGA BIOS's cursor emulation: INT 10h AH=01h's shapes moved from the
 * CGA's 8-line cell onto mode 3's 16 lines while 40:87 bit 0 is clear, the
 * CRTC's 0Ah/0Bh read back through its ports (the VGA only: the EGA's are
 * write-only). Each line: what was set, the CRTC's lines, OK or BAD.
 *   - mode 3: AH=03h's CX 0607h (the shape as given), the CRTC 0D0Eh
 *   - 0607h to 0D0Eh (the underline), 0007h to 000Fh (a block), 0407h to
 *     080Fh (a half block), 0507h to 0C0Eh (3 lines), 0D0Eh stays, 0102h
 *     (the top half), 2000h (off) and 0706h (start below the end) as given
 *   - AH=12h BL=34h AL=1 turns it off: 0607h as given; a mode set keeps it
 *     off (AH=03h then the lines, 0D0Eh); AL=0 on again: 0607h to 0D0Eh
 *   - mode 3 in 200 lines (AH=12h BL=30h AL=0): 8-line cells, the CRTC
 *     0607h after the mode set and after AH=01h 0607h (then 400 lines again)
 * The mode sets after the first keep the screen (mode 83h) and the place.
 */
#include "boot.h"

#define SHAPE(set, want) \
    movw $set, %cx; \
    movw $want, %bp; \
    call shape

main:
    movw $0x1A00, %ax
    int $0x10
    cmpb $0x1A, %al
    je 1f
    movw $A(t_novga), %si
    call print
    call newline
    jmp done

1:  movw $0x0003, %ax
    int $0x10
    movw $A(t_mode), %si
    call print
    call mode_check
    cmpw $0x0607, %cx
    jne 2f
    cmpw $0x0D0E, %ax
2:  call okbad

    SHAPE(0x0607, 0x0D0E)
    SHAPE(0x0007, 0x000F)
    SHAPE(0x0407, 0x080F)
    SHAPE(0x0507, 0x0C0E)
    SHAPE(0x0D0E, 0x0D0E)
    SHAPE(0x0102, 0x0102)
    SHAPE(0x2000, 0x2000)
    SHAPE(0x0706, 0x0706)

    movw $A(t_off), %si
    call print
    movw $0x1201, %ax
    movb $0x34, %bl
    int $0x10
    xorb %ah, %ah
    call hex16
    cmpb $0x12, %al
    call okbad
    SHAPE(0x0607, 0x0607)

    call remode
    movw $A(t_mode_off), %si
    call print
    call mode_check
    cmpw $0x0D0E, %cx
    jne 2f
    cmpw $0x0D0E, %ax
2:  call okbad

    movw $A(t_on), %si
    call print
    movw $0x1200, %ax
    movb $0x34, %bl
    int $0x10
    xorb %ah, %ah
    call hex16
    cmpb $0x12, %al
    call okbad
    SHAPE(0x0607, 0x0D0E)

    movw $0x1200, %ax                   /* 200 lines */
    movb $0x30, %bl
    int $0x10
    call remode
    movw $A(t_mode_200), %si
    call print
    call mode_check
    cmpw $0x0607, %cx
    jne 2f
    cmpw $0x0607, %ax
2:  call okbad
    SHAPE(0x0607, 0x0607)
    movw $0x1202, %ax                   /* 400 lines again */
    movb $0x30, %bl
    int $0x10
    call remode

done:
1:  hlt
    jmp 1b

/* Mode 3 again, the screen and the place kept */
remode:
    movb $3, %ah
    xorb %bh, %bh
    int $0x10
    pushw %dx
    movw $0x0083, %ax
    int $0x10
    popw %dx
    movb $2, %ah
    xorb %bh, %bh
    int $0x10
    ret

/* AH=03h's CX and the CRTC's lines printed; CX and AX (the lines) kept */
mode_check:
    movb $3, %ah
    xorb %bh, %bh
    int $0x10
    movw %cx, %ax
    call hex16
    movw $A(t_crtc), %si
    call print
    call crtc_lines
    call hex16
    ret

/* AH=01h with CX, the CRTC's lines against BP */
shape:
    movw $A(t_set), %si
    call print
    movw %cx, %ax
    call hex16
    movb $1, %ah
    int $0x10
    movw $A(t_arrow), %si
    call print
    call crtc_lines
    call hex16
    cmpw %bp, %ax
    call okbad
    ret

/* AX: the CRTC's 0Ah (high) and 0Bh (low) */
crtc_lines:
    pushw %dx
    movw $0x3D4, %dx
    movb $0x0A, %al
    outb %al, %dx
    incw %dx
    inb %dx, %al
    movb %al, %ah
    decw %dx
    movb $0x0B, %al
    outb %al, %dx
    incw %dx
    inb %dx, %al
    popw %dx
    ret

/* " OK" if ZF, else " BAD", and a new line */
okbad:
    pushw %si
    movw $A(t_ok), %si
    je 1f
    movw $A(t_bad), %si
1:  call print
    call newline
    popw %si
    ret

t_novga:    .asciz "not a VGA: its CRTC's cursor lines can't be read"
t_mode:     .asciz "mode 3: AH=03h "
t_mode_off: .asciz "mode 3, emulation off: AH=03h "
t_mode_200: .asciz "mode 3 in 200 lines: AH=03h "
t_crtc:     .asciz ", the CRTC "
t_set:      .asciz "AH=01h "
t_arrow:    .asciz " -> "
t_off:      .asciz "emulation off (AH=12h BL=34h AL=1): "
t_on:       .asciz "emulation on (AL=0): "
t_ok:       .asciz " OK"
t_bad:      .asciz " BAD"
