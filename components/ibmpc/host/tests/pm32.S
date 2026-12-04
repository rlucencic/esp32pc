/* The 386's 32-bit protected mode (the AT with PC_CPU=386): 32-bit code
 * and a 32-bit stack on flat 4 GB segments, #GP's error code through a 386
 * interrupt gate, LAR and LSL on a page-granular segment, a big
 * expand-down segment, ring 3 by IRETD with the TSS's I/O bitmap, a 386
 * call gate copying doublewords, a 386 trap gate's frame, a task switch
 * between 386 TSSs (JMP, CALL and IRETD), then real mode again by clearing
 * PE from a 16-bit segment, FS keeping its 4 GB limit ("unreal").
 * Each result line: what ran, the values, OK or BAD.
 */
#include "boot.h"

#define CODE32  0x08
#define DATA32  0x10
#define CODE16  0x18
#define DATA16  0x20
#define CODE3   0x28
#define DATA3   0x30
#define GATE32  0x38            /* a 386 call gate from ring 3: two doublewords */
#define TSSA    0x40
#define TSSB    0x48
#define BIGDN   0x50            /* expand-down, B: 1000h-FFFFFFFFh */
#define GATEB   0x58            /* back to ring 0 */

/* A 386 descriptor: base, limit (20 bits), access, flags (G D/B in 8, 4) */
#define DESC32(base, limit, access, flags) \
    .word ((limit) & 0xFFFF), ((base) & 0xFFFF); \
    .byte (((base) >> 16) & 0xFF), (access), ((((limit) >> 16) & 0x0F) | ((flags) << 4)), (((base) >> 24) & 0xFF)
#define GATE32D(off, sel, count, access) \
    .word ((off) & 0xFFFF), (sel); .byte (count), (access); .word (((off) >> 16) & 0xFFFF)

/* A test whose instruction may fault: the handler skips it */
#define TRY(n)  movw $(n##_e - n##_s), A(skip); movw $0xFFFF, A(last_vec); movw $0xFFFF, A(last_err); n##_s:
#define DONE(n, slot) n##_e: movw A(last_vec), %ax; movw %ax, A(slot); movw A(last_err), %ax; movw %ax, A(slot) + 2

main:
    movw $A(t_title), %si
    call print
    call newline
    movw %sp, A(saved_sp)
    movw $0x5678, 0x600                 /* (real mode: linear 600h) */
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

/* ---- 32-bit protected mode, ring 0 ---- */

.code32
pm32:
    movw $DATA32, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %ss
    movl $A(stack0_top), %esp

    movl $0x12345678, %eax              /* 32-bit registers, a 4-byte push */
    movl %eax, A(r_32)
    movl %esp, %ebx
    pushl %eax
    subl %esp, %ebx
    popl %eax
    movw %bx, A(r_32) + 4
    movl %esp, %ebx                     /* 66h: a 2-byte push */
    pushw %ax
    subl %esp, %ebx
    popw %ax
    movw %bx, A(r_32) + 6

    movl $0xCAFEBABE, 0x100600          /* above 1 MB through the flat DS */
    movl 0x100600, %eax
    movl %eax, A(r_flat)
    movw 0x600, %ax
    movw %ax, A(r_flat) + 4

    movw $0x1000, %ax                   /* #GP(1000h): beyond the GDT */
    TRY(t_gp) movw %ax, %es
    DONE(t_gp, r_gp)
    movw $DATA32, %ax
    movw %ax, %es

    movl $DATA32, %ebx                  /* LAR, LSL (32 bits) on a G segment */
    larl %ebx, %eax
    movl %eax, A(r_lar)
    lsll %ebx, %eax
    movl %eax, A(r_lar) + 4

    movw $BIGDN, %ax                    /* expand-down, B: 0FFFh no, 101000h yes */
    movw %ax, %fs
    TRY(t_dn1) movb %fs:0x0FFF, %al
    DONE(t_dn1, r_dn)
    TRY(t_dn2) movb %fs:0x101000, %al
    DONE(t_dn2, r_dn + 4)

    movw $TSSA, %ax                     /* the task register */
    ltr %ax

    /* ---- Ring 3 by IRETD ---- */
    movl %esp, A(saved_esp0)
    pushl $(DATA3 | 3)
    pushl $A(stack3_top)
    pushfl
    pushl $(CODE3 | 3)
    pushl $A(ring3)
    iretl

ring3:
    movw $(DATA3 | 3), %ax
    movw %ax, %ds
    movw %ax, %es
    movw %cs, %ax
    andw $3, %ax
    movw %ax, A(r_r3)
    TRY(t_io80) inb $0x80, %al          /* the bitmap allows port 80h */
    DONE(t_io80, r_r3 + 2)
    TRY(t_io60) inb $0x60, %al          /* and not 60h */
    DONE(t_io60, r_r3 + 6)

    movl %esp, %esi                     /* a 386 call gate to ring 0, two doublewords */
    pushl $0x11111111
    pushl $0x22222222
    lcall $(GATE32 | 3), $0
    subl %esp, %esi
    movl %esi, A(r_gate) + 12           /* (0: the RET also dropped them here) */

    int $0x30                           /* a 386 trap gate for ring 3 */
    lcall $(GATEB | 3), $0              /* back to ring 0 */

gate_target:                            /* EIP, CS, the doublewords, ESP, SS */
    movl 8(%esp), %eax
    movl %eax, %ss:A(r_gate)
    movl 12(%esp), %eax
    movl %eax, %ss:A(r_gate) + 4
    movw %cs, %ax
    andw $3, %ax
    movw %ax, %ss:A(r_gate) + 8
    movw 20(%esp), %ax                  /* the caller's SS */
    movw %ax, %ss:A(r_gate) + 10
    lret $8

int30:                                  /* EIP, CS, EFLAGS, ESP, SS: 32 bits each */
    pushl %eax
    movw %cs, %ax
    andw $3, %ax
    movw %ax, %ss:A(r_int)
    movw 20(%esp), %ax                  /* the interrupted SS */
    movw %ax, %ss:A(r_int) + 2
    popl %eax
    iretl

back0:
    movw $DATA32, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %ss
    movl A(saved_esp0), %esp

    /* ---- Tasks: 386 TSSs ---- */
    ljmp $TSSB, $0                      /* B, back by its JMP */
    lcall $TSSB, $0                     /* B nested, back by its IRETD */
    int $0x31                           /* B through a task gate */
    movw A(tss_b), %ax                  /* its back link */
    movw %ax, A(r_task) + 8

    /* ---- Real mode again: PE cleared from a 16-bit segment ---- */
    movw $DATA32, %ax                   /* FS keeps its 4 GB limit */
    movw %ax, %fs
    ljmp $CODE16, $A(pm16)

task_b:
    movl %eax, A(r_task)                /* EAX from its TSS */
    movw %fs, %ax
    movw %ax, A(r_task) + 4
    ljmp $TSSA, $0
    pushfl                              /* by A's CALL: NT set */
    popl %eax
    movw %ax, A(r_task) + 6
    iretl
    iretl                               /* by INT 31h */

/* ---- Exceptions: the vector, the error code; past the instruction ---- */

#define EXC(n)  e##n: pushl %eax; movb $n, %al; jmp exc_plain
#define EXCE(n) e##n: pushl %eax; movb $n, %al; jmp exc_err
EXC(0)
EXC(1)
EXC(2)
EXC(3)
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

exc_plain:                              /* EAX, EIP, CS, EFLAGS... */
    movb %al, %ss:A(last_vec)
    movb $0, %ss:A(last_vec) + 1
    movw $0xEEEE, %ss:A(last_err)
    movzwl %ss:A(skip), %eax
    addl %eax, 4(%esp)
    popl %eax
    iretl

exc_err:                                /* EAX, the error code, EIP, CS... */
    movb %al, %ss:A(last_vec)
    movb $0, %ss:A(last_vec) + 1
    movl 4(%esp), %eax
    movw %ax, %ss:A(last_err)
    movzwl %ss:A(skip), %eax
    addl %eax, 8(%esp)
    popl %eax
    addl $4, %esp
    iretl

/* ---- 16-bit protected mode, then real mode ---- */

.code16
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
    movl $0x100600, %ebx                /* "unreal": FS's limit 4 GB still */
    movl %fs:(%ebx), %eax
    movl %eax, A(r_unreal)
    movw %fs, %ax
    movw %ax, A(r_unreal) + 4
    xorw %ax, %ax
    movw %ax, %fs

    /* ---- The results ---- */
    movw $A(checks), %bx
1:  movw (%bx), %si
    orw %si, %si
    jz 9f
    call print
    movw 2(%bx), %di                    /* the value's address */
    movw 4(%bx), %cx                    /* words */
    movw 6(%bx), %dx                    /* the expected values' address */
    movb $1, %ah                        /* (all the same so far) */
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
    CHECK(t_32, r_32, 4, x_32)
    CHECK(t_flat, r_flat, 3, x_flat)
    CHECK(t_gpl, r_gp, 2, x_gp)
    CHECK(t_lar, r_lar, 4, x_lar)
    CHECK(t_dn, r_dn, 4, x_dn)
    CHECK(t_r3, r_r3, 5, x_r3)
    CHECK(t_gate, r_gate, 8, x_gate)
    CHECK(t_int, r_int, 2, x_int)
    CHECK(t_task, r_task, 5, x_task)
    CHECK(t_unreal, r_unreal, 3, x_unreal)
    .word 0

t_title:  .asciz "386 protected mode"
t_32:     .asciz "32-bit EAX, PUSH, PUSH 66h:"
t_flat:   .asciz "flat 100600h, 600h:"
t_gpl:    .asciz "386 gate's #GP (13, 1000h):"
t_lar:    .asciz "LAR, LSL on a G segment:"
t_dn:     .asciz "big expand-down 0FFFh, 101000h:"
t_r3:     .asciz "ring 3: CPL, IN 80h, IN 60h:"
t_gate:   .asciz "386 call gate: 2 dwords, CPL, SS, ESP:"
t_int:    .asciz "386 trap gate: CPL, SS:"
t_task:   .asciz "386 TSS: EAX, FS, NT, link:"
t_unreal: .asciz "PE off: FS:100600h, FS:"
t_ok:     .asciz " OK"
t_bad:    .asciz " BAD"

/* (the expected values, in the results' order) */
x_32:     .word 0x5678, 0x1234, 4, 2
x_flat:   .word 0xBABE, 0xCAFE, 0x5678
x_gp:     .word 13, 0x1000
x_lar:    .word 0x9300, 0x00CF, 0xFFFF, 0xFFFF
x_dn:     .word 13, 0, 0xFFFF, 0xFFFF
x_r3:     .word 3, 0xFFFF, 0xFFFF, 13, 0
x_gate:   .word 0x2222, 0x2222, 0x1111, 0x1111, 0, DATA3 | 3, 0, 0
x_int:    .word 0, DATA3 | 3
x_task:   .word 0xB0B0, 0xB0B0, DATA32, 0x4002, TSSA
x_unreal: .word 0xBABE, 0xCAFE, DATA32

/* (the results) */
r_32:     .word 0, 0, 0, 0
r_flat:   .word 0, 0, 0
r_gp:     .word 0, 0
r_lar:    .word 0, 0, 0, 0
r_dn:     .word 0, 0, 0, 0
r_r3:     .word 0, 0, 0, 0, 0
r_gate:   .word 0, 0, 0, 0, 0, 0, 0, 0
r_int:    .word 0, 0
r_task:   .word 0, 0, 0, 0, 0
r_unreal: .word 0, 0, 0
skip:     .word 0
last_vec: .word 0
last_err: .word 0
saved_sp: .word 0
saved_esp0: .long 0

    .balign 8
gdt:
    DESC32(0, 0, 0, 0)
    DESC32(0, 0xFFFFF, 0x9A, 0xC)               /* CODE32: 4 GB, 32-bit */
    DESC32(0, 0xFFFFF, 0x92, 0xC)               /* DATA32: 4 GB, B */
    DESC32(0, 0xFFFF, 0x9A, 0)                  /* CODE16 */
    DESC32(0, 0xFFFF, 0x92, 0)                  /* DATA16 */
    DESC32(0, 0xFFFFF, 0xFA, 0xC)               /* CODE3 */
    DESC32(0, 0xFFFFF, 0xF2, 0xC)               /* DATA3 */
    GATE32D(A(gate_target), CODE32, 2, 0xEC)    /* GATE32: DPL 3 */
    DESC32(A(tss_a), tss_a_end - tss_a - 1, 0x89, 0)    /* TSSA (386) */
    DESC32(A(tss_b), 0x67, 0x89, 0)             /* TSSB (386) */
    DESC32(0, 0x00FFF, 0x96, 0x4)               /* BIGDN: expand-down, B */
    GATE32D(A(back0), CODE32, 0, 0xEC)          /* GATEB */
gdt_end:

#define IGATE(n)    GATE32D(A(e##n), CODE32, 0, 0x8E)
idt:
    IGATE(0)
    IGATE(1)
    IGATE(2)
    IGATE(3)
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
    .fill (0x30 - 18) * 8, 1, 0
    GATE32D(A(int30), CODE32, 0, 0xEF)          /* 30h: a 386 trap gate, DPL 3 */
    .word 0, TSSB; .byte 0, 0x85; .word 0       /* 31h: a task gate */
idt_end:

gdtr:   .word gdt_end - gdt - 1; .long A(gdt)
idtr:   .word idt_end - idt - 1; .long A(idt)
idtr0:  .word 0x3FF; .long 0

/* 386 TSSs: A with ring 0's stack and an I/O bitmap (ports 0-3FFh, all but
 * 80h denied), B with its own registers
 */
    .balign 4
tss_a:
    .long 0                                     /* back link */
    .long A(stack0_top), DATA32                 /* ESP0, SS0 */
    .fill 0x66 - 12, 1, 0
    .word 0x68                                  /* the I/O bitmap's offset */
    .fill 0x10, 1, 0xFF                         /* ports 00-7Fh */
    .byte 0xFE                                  /* 80h allowed, 81h-87h not */
    .fill 0x80 - 0x11, 1, 0xFF
    .byte 0xFF                                  /* (the end) */
tss_a_end:

tss_b:
    .long 0                                     /* back link */
    .fill 0x18, 1, 0                            /* ESP0-SS2 */
    .long 0                                     /* CR3 */
    .long A(task_b), 0x0002                     /* EIP, EFLAGS */
    .long 0xB0B0B0B0, 0, 0, 0                   /* EAX ECX EDX EBX */
    .long A(stack_b_top), 0, 0, 0               /* ESP EBP ESI EDI */
    .long DATA32, CODE32, DATA32, DATA32        /* ES CS SS DS */
    .long DATA32, 0                             /* FS GS */
    .long 0                                     /* LDT */
    .word 0, 0x68                               /* T, the I/O bitmap (none) */

    .fill 256, 1, 0
stack_b_top:
    .fill 256, 1, 0
stack3_top:
    .fill 512, 1, 0
stack0_top:
