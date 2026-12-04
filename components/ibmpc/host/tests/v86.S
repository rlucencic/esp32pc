/* The 386's virtual-8086 mode (the AT with PC_CPU=386): a 32-bit monitor
 * with paging on (the first 4 MB to themselves but 60000h, moved to 70000h,
 * and 61000h, not present) enters V86 by IRETD with IOPL 0 and an I/O
 * bitmap. In V86: a segment load as real mode's, CLI, PUSHF and INT n
 * faulting (IOPL 0), the bitmap's ports, HLT and ARPL, INT 3 to the monitor
 * (VM in the pushed EFLAGS, the segments pushed and nulled), and paging at
 * ring 3 (a moved page, #PF with the U bit). Then out of V86 through the
 * monitor and real mode again. Each line: what ran, the values, OK or BAD.
 */
#include "boot.h"

#define CODE32  0x08
#define DATA32  0x10
#define CODE16  0x18
#define DATA16  0x20
#define TSSA    0x28

#define PD      0x20000
#define PT0     0x21000

#define DESC32(base, limit, access, flags) \
    .word ((limit) & 0xFFFF), ((base) & 0xFFFF); \
    .byte (((base) >> 16) & 0xFF), (access), ((((limit) >> 16) & 0x0F) | ((flags) << 4)), (((base) >> 24) & 0xFF)
#define GATE32D(off, sel, count, access) \
    .word ((off) & 0xFFFF), (sel); .byte (count), (access); .word (((off) >> 16) & 0xFFFF)

/* In V86 (ES 0): a test whose instruction may fault, the monitor skips it */
#define TRY(n)  movw $(n##_e - n##_s), %es:A(skip); movw $0xFFFF, %es:A(last_vec); movw $0xFFFF, %es:A(last_err); n##_s:
#define DONE(n, slot) n##_e: movw %es:A(last_vec), %ax; movw %ax, %es:A(slot); movw %es:A(last_err), %ax; movw %ax, %es:A(slot) + 2

main:
    movw $A(t_title), %si
    call print
    call newline
    movw %sp, A(saved_sp)
    call kbc_wait                       /* the A20 gate open */
    movb $0xD1, %al
    outb %al, $0x64
    call kbc_wait
    movb $0xDF, %al
    outb %al, $0x60
    call kbc_wait
    cli
    lgdt A(gdtr)
    lidt A(idtr)
    movl %cr0, %eax
    orb $1, %al
    movl %eax, %cr0
    ljmpl $CODE32, $A(pm32)

kbc_wait:
    inb $0x64, %al
    testb $2, %al
    jnz kbc_wait
    ret

/* ---- The monitor: ring 0, 32 bits ---- */

.code32
pm32:
    movw $DATA32, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %ss
    movl $A(stack0_top), %esp

    cld                                 /* the tables: 0-4 MB to themselves */
    movl $PD, %edi
    movl $(2 * 1024), %ecx
    xorl %eax, %eax
    rep stosl
    movl $(PT0 | 7), PD
    movl $PT0, %edi
    movl $7, %eax
    movl $1024, %ecx
1:  stosl
    addl $0x1000, %eax
    loop 1b
    movl $(0x70000 | 7), PT0 + 0x60 * 4 /* 60000h: moved to 70000h */
    movl $0, PT0 + 0x61 * 4             /* 61000h: not present */
    movw $0xCAFE, 0x70000
    movl $PD, %eax
    movl %eax, %cr3
    movl %cr0, %eax
    orl $0x80000000, %eax
    movl %eax, %cr0

    movw $TSSA, %ax
    ltr %ax
    movl %esp, A(saved_esp0)
    pushl $0                            /* GS FS DS ES: V86's */
    pushl $0
    pushl $0
    pushl $0
    pushl $0                            /* SS:ESP */
    pushl $A(v86_stack)
    pushl $0x00020002                   /* EFLAGS: VM, IOPL 0 */
    pushl $0                            /* CS:EIP */
    pushl $A(v86)
    iretl

after_v86:                              /* (the monitor left V86 for good) */
    movw $DATA32, %ax
    movw %ax, %ds
    movw %ax, %es
    movl A(saved_esp0), %esp
    movw 0x12340, %ax                   /* what V86 wrote at 1234:0 */
    movw %ax, A(r_seg) + 2
    movl %cr0, %eax                     /* paging off, then real mode */
    andl $0x7FFFFFFF, %eax
    movl %eax, %cr0
    ljmp $CODE16, $A(pm16)

/* Exceptions (the frame: [error code] EIP CS EFLAGS ESP SS ES DS FS GS):
 * the vector, the error code, CR2, past the instruction; once V86 has
 * set `done`, a #GP leaves it
 */
#define EXC(n)  e##n: pushl %eax; movb $n, %al; jmp exc_plain
#define EXCE(n) e##n: pushl %eax; movb $n, %al; jmp exc_err
EXC(0)
EXC(1)
EXC(2)
EXC(4)
EXC(5)
EXC(6)
EXC(7)
EXCE(8)
EXC(9)
EXCE(10)
EXCE(11)
EXCE(12)
EXCE(13)
EXCE(14)
EXC(15)
EXC(16)
EXCE(17)

exc_plain:
    movb %al, %ss:A(last_vec)
    movb $0, %ss:A(last_vec) + 1
    movw $0xEEEE, %ss:A(last_err)
    movzwl %ss:A(skip), %eax
    addl %eax, 4(%esp)
    popl %eax
    iretl

exc_err:
    cmpw $1, %ss:A(done)
    je after_v86
    movb %al, %ss:A(last_vec)
    movb $0, %ss:A(last_vec) + 1
    movl %cr2, %eax
    movl %eax, %ss:A(last_cr2)
    movl 4(%esp), %eax
    movw %ax, %ss:A(last_err)
    movzwl %ss:A(skip), %eax
    addl %eax, 8(%esp)
    popl %eax
    addl $4, %esp
    iretl

e3:                                     /* INT 3 from V86: VM, its DS, DS here */
    pushl %eax
    movl 12(%esp), %eax                 /* the EFLAGS pushed */
    shrl $17, %eax
    andl $1, %eax
    movw %ax, %ss:A(r_int3)
    movw 28(%esp), %ax                  /* the V86 DS pushed */
    movw %ax, %ss:A(r_int3) + 2
    movw %ds, %ax                       /* nulled here */
    movw %ax, %ss:A(r_int3) + 4
    popl %eax
    iretl

/* ---- V86 ---- */

.code16
v86:
    xorw %ax, %ax
    movw %ax, %es                       /* (the results through ES 0) */
    movw $0x1234, %ax                   /* a segment as real mode's */
    movw %ax, %ds
    movw %ds, %ax
    movw %ax, %es:A(r_seg)
    movw $0xBEEF, (0)

    TRY(t_cli) cli                      /* IOPL 0: CLI, PUSHF, INT n fault */
    DONE(t_cli, r_iopl)
    TRY(t_pushf) pushf
    DONE(t_pushf, r_iopl + 4)
    TRY(t_int) int $0x30
    DONE(t_int, r_iopl + 8)

    TRY(t_in80) inb $0x80, %al          /* the bitmap: 80h yes, 60h no */
    DONE(t_in80, r_io)
    TRY(t_in60) inb $0x60, %al
    DONE(t_in60, r_io + 4)

    TRY(t_hlt) hlt                      /* privileged: #GP; ARPL: #UD */
    DONE(t_hlt, r_priv)
    TRY(t_arpl) arpl %ax, %bx
    DONE(t_arpl, r_priv + 4)

    int $3                              /* to the monitor, through the IDT */

    movw $0x6000, %ax                   /* paging at ring 3: the moved page */
    movw %ax, %ds
    movw (0), %ax
    movw %ax, %es:A(r_pg)
    movw $0x6100, %ax                   /* not present: #PF(4) */
    movw %ax, %ds
    TRY(t_np) movw (0), %ax
    DONE(t_np, r_pg + 2)
    movl %es:A(last_cr2), %eax
    movl %eax, %es:A(r_pg) + 6

    movw $1, %es:A(done)                /* out: the monitor takes it from here */
    int $0x31

/* ---- Real mode again ---- */

pm16:
    movw $DATA16, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %ss
    lidt A(idtr0)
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

    movw $A(checks), %bx
1:  movw (%bx), %si
    orw %si, %si
    jz 9f
    call print
    movw 2(%bx), %di
    movw 4(%bx), %cx
    movw 6(%bx), %dx
    movb $1, %ah
    pushw %bx
2:  movw (%di), %bx
    pushw %ax
    movw %bx, %ax
    call space
    call hex16
    popw %ax
    pushw %si
    movw %dx, %si
    cmpw (%si), %bx
    popw %si
    je 3f
    movb $0, %ah
3:  addw $2, %di
    addw $2, %dx
    loop 2b
    popw %bx
    movw $A(t_ok), %si
    orb %ah, %ah
    jnz 4f
    movw $A(t_bad), %si
4:  call print
    call newline
    addw $8, %bx
    jmp 1b
9:  hlt
    jmp 9b

space:
    pushw %ax
    pushw %bx
    movw $0x0E20, %ax
    movw $0x0007, %bx
    int $0x10
    popw %bx
    popw %ax
    ret

#define CHECK(label, value, n, expect) .word A(label), A(value), n, A(expect)
checks:
    CHECK(t_segl, r_seg, 2, x_seg)
    CHECK(t_iopl, r_iopl, 6, x_iopl)
    CHECK(t_io, r_io, 4, x_io)
    CHECK(t_priv, r_priv, 4, x_priv)
    CHECK(t_int3, r_int3, 3, x_int3)
    CHECK(t_pg, r_pg, 5, x_pg)
    .word 0

t_title:  .asciz "386 V86 mode"
t_segl:   .asciz "V86 DS, at 1234:0:"
t_iopl:   .asciz "IOPL 0: CLI, PUSHF, INT 30h:"
t_io:     .asciz "bitmap: IN 80h, IN 60h:"
t_priv:   .asciz "HLT (13), ARPL (6):"
t_int3:   .asciz "INT 3: VM, DS pushed, DS there:"
t_pg:     .asciz "paged: 6000:0, 6100:0 (14, 4), CR2:"
t_ok:     .asciz " OK"
t_bad:    .asciz " BAD"

x_seg:    .word 0x1234, 0xBEEF
x_iopl:   .word 13, 0, 13, 0, 13, 0
x_io:     .word 0xFFFF, 0xFFFF, 13, 0
x_priv:   .word 13, 0, 6, 0xEEEE
x_int3:   .word 1, 0x1234, 0
x_pg:     .word 0xCAFE, 14, 4, 0x1000, 0x0006

r_seg:    .word 0, 0
r_iopl:   .word 0, 0, 0, 0, 0, 0
r_io:     .word 0, 0, 0, 0
r_priv:   .word 0, 0, 0, 0
r_int3:   .word 0, 0, 0
r_pg:     .word 0, 0, 0, 0, 0
skip:     .word 0
last_vec: .word 0
last_err: .word 0
last_cr2: .long 0
done:     .word 0
saved_sp: .word 0
saved_esp0: .long 0

    .balign 8
gdt:
    DESC32(0, 0, 0, 0)
    DESC32(0, 0xFFFFF, 0x9A, 0xC)               /* CODE32 */
    DESC32(0, 0xFFFFF, 0x92, 0xC)               /* DATA32 */
    DESC32(0, 0xFFFF, 0x9A, 0)                  /* CODE16 */
    DESC32(0, 0xFFFF, 0x92, 0)                  /* DATA16 */
    DESC32(A(tss_a), tss_a_end - tss_a - 1, 0x89, 0)    /* TSSA */
gdt_end:

#define IGATE(n)    GATE32D(A(e##n), CODE32, 0, 0x8E)
idt:
    IGATE(0)
    IGATE(1)
    IGATE(2)
    GATE32D(A(e3), CODE32, 0, 0xEE)             /* INT 3: DPL 3 (V86 may) */
    IGATE(4)
    IGATE(5)
    IGATE(6)
    IGATE(7)
    IGATE(8)
    IGATE(9)
    IGATE(10)
    IGATE(11)
    IGATE(12)
    IGATE(13)
    IGATE(14)
    IGATE(15)
    IGATE(16)
    IGATE(17)
idt_end:

gdtr:   .word gdt_end - gdt - 1; .long A(gdt)
idtr:   .word idt_end - idt - 1; .long A(idt)
idtr0:  .word 0x3FF; .long 0

    .balign 4
tss_a:
    .long 0
    .long A(stack0_top), DATA32                 /* ESP0, SS0 */
    .fill 0x66 - 12, 1, 0
    .word 0x68                                  /* the I/O bitmap */
    .fill 0x10, 1, 0xFF                         /* ports 00-7Fh */
    .byte 0xFE                                  /* 80h allowed */
    .fill 0x80 - 0x11, 1, 0xFF
    .byte 0xFF
tss_a_end:

    .fill 256, 1, 0
v86_stack:
    .fill 512, 1, 0
stack0_top:
