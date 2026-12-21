/* The 386's address bus (the AT with PC_CPU=386 or 386sx), from a flat
 * 4 GB segment: FFFFFFF0h (where the reset begins) and the top 64 KB of 4
 * GB read the BIOS; 16 MB + 600h is the bus on a 386DX (FFh, its writes
 * gone; or memory, with more than 15 MB extended) and 600h again on a
 * 386SX (24 bits); the A20 gate closed folds
 * 100700h onto 700h, also through a page mapped to 100000h (the gate is on
 * the physical address), and opened again doesn't. The first line says
 * which bus it found; each other line: the value, what it should be, OK
 * or BAD; at the end the number of BADs.
 */
#include "boot.h"

#define CODE32  0x08
#define DATA32  0x10
#define CODE16  0x18
#define DATA16  0x20

#define PD      0x20000
#define PT0     0x21000
#define PT1     0x22000

#define DESC32(base, limit, access, flags) \
    .word ((limit) & 0xFFFF), ((base) & 0xFFFF); \
    .byte (((base) >> 16) & 0xFF), (access), ((((limit) >> 16) & 0x0F) | ((flags) << 4)), (((base) >> 24) & 0xFF)

main:
    movw $A(t_title), %si
    call print
    call newline
    movw %sp, A(saved_sp)
    call kbc_wait16                     /* the A20 gate open */
    movb $0xD1, %al
    outb %al, $0x64
    call kbc_wait16
    movb $0xDF, %al
    outb %al, $0x60
    call kbc_wait16
    cli
    lgdt A(gdtr)
    movl %cr0, %eax
    orb $1, %al
    movl %eax, %cr0
    ljmpl $CODE32, $A(pm32)

kbc_wait16:
    inb $0x64, %al
    testb $2, %al
    jnz kbc_wait16
    ret

.code32
pm32:
    movw $DATA32, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %ss
    movl $A(stack_top), %esp

    /* 16 MB + 600h: the bus (DX) or 600h (SX), read and written */
    movl $0x5A5A1234, 0x600
    movl 0x1000600, %eax
    movl %eax, A(r_hi)
    movl $0xDEADBEEF, 0x1000600
    movl 0x1000600, %eax
    movl %eax, A(r_hi2)
    movl 0x600, %eax
    movl %eax, A(r_lo)

    /* the reset's bytes and the top 64 KB: the BIOS (F0000h) */
    movl 0xFFFFFFF0, %eax
    xorl 0xFFFF0, %eax
    movl %eax, A(r_top)
    movl 0xFFFF8000, %eax
    xorl 0xF8000, %eax
    movl %eax, A(r_rom)

    /* the A20 gate closed: 100700h is 700h */
    movb $0xDD, %ah
    call a20
    movl $0x11111111, 0x100700
    movl 0x700, %eax
    movl %eax, A(r_off)

    /* ... through a page: linear 400000h at physical 100000h */
    cld
    movl $PD, %edi
    movl $(3 * 1024), %ecx
    xorl %eax, %eax
    rep stosl
    movl $(PT0 | 3), PD
    movl $(PT1 | 3), PD + 4
    movl $PT0, %edi
    movl $3, %eax
    movl $1024, %ecx
1:  stosl
    addl $0x1000, %eax
    loop 1b
    movl $(0x100000 | 3), PT1
    movl $PD, %eax
    movl %eax, %cr3
    movl %cr0, %eax
    orl $0x80000000, %eax
    movl %eax, %cr0
    jmp 1f
1:  movl 0x400700, %eax                 /* 100700h: 700h */
    movl %eax, A(r_pg)
    movl $0x33333333, 0x400704          /* 100704h: 704h */
    movl %cr0, %eax
    andl $0x7FFFFFFF, %eax
    movl %eax, %cr0
    jmp 1f
1:  movl 0x704, %eax
    movl %eax, A(r_pg2)

    /* the gate open: 100700h its own */
    movb $0xDF, %ah
    call a20
    movl $0x22222222, 0x100700
    movl 0x700, %eax
    movl %eax, A(r_on)

    ljmp $CODE16, $A(pm16)

/* The 8042's output port: AH */
a20:
1:  inb $0x64, %al
    testb $2, %al
    jnz 1b
    movb $0xD1, %al
    outb %al, $0x64
1:  inb $0x64, %al
    testb $2, %al
    jnz 1b
    movb %ah, %al
    outb %al, $0x60
1:  inb $0x64, %al
    testb $2, %al
    jnz 1b
    ret

.code16
pm16:
    movw $DATA16, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %ss
    movl %cr0, %eax
    andb $0xFE, %al
    movl %eax, %cr0
    ljmp $0, $A(rm_back)

rm_back:
    xorw %ax, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %ss
    movw A(saved_sp), %sp
    sti

    /* which bus: the SX's write to 16 MB + 600h lands on 600h; the DX's
       reads FFFFFFFFh there, or its memory past 16 MB (sdlpc's 31 and 63
       MB) what was written */
    movw $A(t_sx), %si
    movl $0x5A5A1234, A(x_hi)           /* the SX's values */
    movl $0xDEADBEEF, A(x_lo)
    cmpl $0xDEADBEEF, A(r_lo)
    je 1f
    movw $A(t_dx), %si
    movl $0xFFFFFFFF, A(x_hi)
    movl $0x5A5A1234, A(x_lo)
    cmpl $0xDEADBEEF, A(r_hi2)
    jne 1f
    movw $A(t_dxmem), %si
    movl A(r_hi), %eax                  /* (memory: what was there) */
    movl %eax, A(x_hi)
1:  call print
    call newline

    movw $A(checks), %bx
2:  movw (%bx), %si
    orw %si, %si
    jz 9f
    call print
    movw 2(%bx), %di
    movl (%di), %eax
    call hex32
    movb $0x0E, %ah
    movb $' ', %al
    pushw %bx
    movw $7, %bx
    int $0x10
    popw %bx
    movw 4(%bx), %di
    movl (%di), %eax
    call hex32
    movw 2(%bx), %di
    movl (%di), %eax
    movw 4(%bx), %di
    movw $A(s_ok), %si
    cmpl (%di), %eax
    je 3f
    movw $A(s_bad), %si
    incw A(bads)
3:  call print
    call newline
    addw $6, %bx
    jmp 2b
9:  movw $A(t_bads), %si
    call print
    movw A(bads), %ax
    call hex16
    call newline
4:  hlt
    jmp 4b

hex32:
    pushl %eax
    shrl $16, %eax
    call hex16
    popl %eax
    call hex16
    ret

#define CHECK(label, value, expect) .word A(label), A(value), A(expect)
checks:
    CHECK(t_hi, r_hi, x_hi)
    CHECK(t_lo, r_lo, x_lo)
    CHECK(t_top, r_top, x_zero)
    CHECK(t_rom, r_rom, x_zero)
    CHECK(t_off, r_off, x_ones)
    CHECK(t_pg, r_pg, x_ones)
    CHECK(t_pg2, r_pg2, x_threes)
    CHECK(t_on, r_on, x_ones)
    .word 0

t_title:    .asciz "386 address bus"
t_dx:       .asciz "32-bit bus (386DX)"
t_dxmem:    .asciz "32-bit bus (386DX), memory past 16 MB"
t_sx:       .asciz "24-bit bus (386SX)"
t_hi:       .asciz "16 MB + 600h: "
t_lo:       .asciz "600h after writing there: "
t_top:      .asciz "FFFFFFF0h xor FFFF0h: "
t_rom:      .asciz "FFFF8000h xor F8000h: "
t_off:      .asciz "A20 closed, 700h after 100700h: "
t_pg:       .asciz "paged to 100700h: "
t_pg2:      .asciz "704h after paged 100704h: "
t_on:       .asciz "A20 open, 700h after 100700h: "
t_bads:     .asciz "BADs: "
s_ok:       .asciz " OK"
s_bad:      .asciz " BAD"

    .balign 4
r_hi:       .long 0
r_lo:       .long 0
r_hi2:      .long 0
r_top:      .long 0
r_rom:      .long 0
r_off:      .long 0
r_pg:       .long 0
r_pg2:      .long 0
r_on:       .long 0
x_hi:       .long 0
x_lo:       .long 0
x_zero:     .long 0
x_ones:     .long 0x11111111
x_threes:   .long 0x33333333
bads:       .word 0
saved_sp:   .word 0

    .balign 8
gdt:
    DESC32(0, 0, 0, 0)
    DESC32(0, 0xFFFFF, 0x9A, 0xC)               /* CODE32 */
    DESC32(0, 0xFFFFF, 0x92, 0xC)               /* DATA32 */
    DESC32(0, 0xFFFF, 0x9A, 0)                  /* CODE16 */
    DESC32(0, 0xFFFF, 0x92, 0)                  /* DATA16 */
gdt_end:
gdtr:   .word gdt_end - gdt - 1; .long A(gdt)

    .fill 256, 1, 0
stack_top:
