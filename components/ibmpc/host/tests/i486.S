/* The 486 (the AT with PC_CPU=486dx2, 486 or 486sx; PC_FPU=1 but on the
 * SX: the #MF line needs the FPU; not for a 386, which stops at the first
 * of the 486's instructions): how a program tells it
 * (EFLAGS' AC, ID), CR0 (ET set, the BIOS's CD and NW cleared; NW without
 * CD #GP(0); NE WP AM kept), BSWAP, XADD (memory and registers), CMPXCHG
 * (equal, then not), CPUID's leaves 0 and 1, INVLPG (a PTE changed: the
 * TLB's old page until INVLPG), WP (ring 0 writes a read-only page, then
 * #PF(3) with WP), INVD and WBINVD at ring 0 and #GP at ring 3, #MF at
 * FWAIT after an unmasked division by zero while NE is set, the alignment
 * check at ring 3 (#AC(0) for a misaligned doubleword with AM and AC set,
 * none aligned or with AC clear). Without ID (the DX, the SX) CPUID is
 * expected to be #UD. Each result line: what ran, the values, OK or BAD.
 */
#include "boot.h"

#define CODE32  0x08
#define DATA32  0x10
#define CODE16  0x18
#define DATA16  0x20
#define CODE3   0x28
#define DATA3   0x30
#define TSSA    0x38
#define GATEB   0x40            /* back to ring 0 */

#define PD      0x20000         /* the page directory */
#define PT0     0x21000         /* 0-4 MB, to themselves */
#define PT1     0x22000         /* 4-8 MB: the test pages */

#define DESC32(base, limit, access, flags) \
    .word ((limit) & 0xFFFF), ((base) & 0xFFFF); \
    .byte (((base) >> 16) & 0xFF), (access), ((((limit) >> 16) & 0x0F) | ((flags) << 4)), (((base) >> 24) & 0xFF)
#define GATE32D(off, sel, count, access) \
    .word ((off) & 0xFFFF), (sel); .byte (count), (access); .word (((off) >> 16) & 0xFFFF)

/* A test whose instruction may fault: the handler skips it */
#define TRY(n)  movw $(n##_e - n##_s), A(skip); movw $0xFFFF, A(last_vec); movw $0xFFFF, A(last_err); n##_s:
#define DONE(n, slot) n##_e: movw A(last_vec), %ax; movw %ax, A(slot); movw A(last_err), %ax; movw %ax, A(slot) + 2

/* EFLAGS bit `bit` toggled and read back: 1 if it changed */
#define TOGGLES(bit, slot) \
    pushfl; popl %eax; movl %eax, %ecx; xorl $(1 << (bit)), %eax; pushl %eax; popfl; \
    pushfl; popl %eax; pushl %ecx; popfl; xorl %ecx, %eax; shrl $(bit), %eax; andl $1, %eax; movw %ax, A(slot)

main:
    movw $A(t_title), %si
    call print
    call newline
    movw %sp, A(saved_sp)

    /* Windows 95 probes INT 68h during startup. Check for a null
     * vector before calling so a missing handler reports BAD. */
    movw 0x68 * 4, %ax
    orw 0x68 * 4 + 2, %ax
    jz 1f
    movw $0x4F95, %ax
    int $0x68
    movw %ax, A(r_probe)
1:

    TOGGLES(18, r_det)                  /* AC: the 486 */
    TOGGLES(21, r_det + 2)              /* ID: CPUID */
    cmpw $0, A(r_det) + 2
    jnz 1f
    movw $0, A(x_det) + 2               /* (no ID: no CPUID, #UD) */
    movw $6, A(x_cpuid)
    movw $0xEEEE, A(x_cpuid) + 2
    movw $0, A(x_cpuid) + 4
    movw $0, A(x_cpuid) + 6
    movw $0, A(x_cpuid) + 8
    movw $0, A(x_cpuid) + 10
    movw $6, A(x_cr4)
    movw $0xEEEE, A(x_cr4) + 2
    movw $0, A(x_cr4) + 4
    movw $6, A(x_cr4) + 6
    movw $0xEEEE, A(x_cr4) + 8
    movw $0, A(x_cr4) + 10
1:  movl %cr0, %eax                     /* ET set, CD and NW cleared by the BIOS */
    movl %eax, %ebx
    andl $0x10, %eax
    movw %ax, A(r_cr0)
    shrl $16, %ebx
    andw $0x6000, %bx
    movw %bx, A(r_cr0) + 2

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

.code32
pm32:
    movw $DATA32, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %ss
    movl $A(stack0_top), %esp

    /* ---- CR0 ---- */
    movl %cr0, %eax
    movl %eax, %ebx
    orl $0x20000000, %eax               /* NW without CD: #GP(0) */
    TRY(t_nw) movl %eax, %cr0
    DONE(t_nw, r_cr0 + 4)
    movl %ebx, %eax
    orl $0x00050020, %eax               /* NE WP AM: kept */
    movl %eax, %cr0
    movl %cr0, %eax
    andl $0x00050020, %eax
    movl %eax, A(r_cr0) + 8
    movl %ebx, %cr0

    /* ---- BSWAP, XADD, CMPXCHG ---- */
    movl $0x12345678, %eax
    bswap %eax
    movl %eax, A(r_bswap)
    movl $7, A(m_x)
    movl $5, %eax
    xaddl %eax, A(m_x)                  /* the memory 12, EAX 7 */
    movw A(m_x), %bx
    movw %bx, A(r_xadd)
    movw %ax, A(r_xadd) + 2
    movl $3, %ebx
    movl $4, %ecx
    xaddl %ecx, %ebx                    /* EBX 7, ECX 3 */
    movw %bx, A(r_xadd) + 4
    movw %cx, A(r_xadd) + 6
    movl $7, A(m_x)
    movl $7, %eax
    movl $9, %ebx
    cmpxchgl %ebx, A(m_x)               /* equal: the memory 9, ZF */
    setz %dl
    movw A(m_x), %ax
    movw %ax, A(r_cmpx)
    movb %dl, A(r_cmpx) + 2
    movb $0, A(r_cmpx) + 3
    movl $1, %eax
    cmpxchgl %ebx, A(m_x)               /* not: EAX the memory's 9, no ZF */
    setz %dl
    movw %ax, A(r_cmpx) + 4
    movb %dl, A(r_cmpx) + 6
    movb $0, A(r_cmpx) + 7

    /* ---- CPUID ---- */
    xorl %eax, %eax
    xorl %esi, %esi
    xorl %edi, %edi
    TRY(t_id0) cpuid                    /* (a #UD skips the moves too) */
    movl %eax, %esi
    movl %ebx, %edi
    DONE(t_id0, r_cpuid)
    movw %si, A(r_cpuid) + 4
    movw %di, A(r_cpuid) + 6
    movl $1, %eax
    xorl %esi, %esi
    xorl %edi, %edi
    TRY(t_id1) cpuid
    movl %eax, %esi
    movl %edx, %edi
    DONE(t_id1, r_tmp)
    movw %si, A(r_cpuid) + 8
    movw %di, A(r_cpuid) + 10

    /* ---- CR4 (on DX2 with CPUID/VME) ---- */
    xorl %esi, %esi
    TRY(t_cr4r) movl %cr4, %eax
    movl $3, %eax
    movl %eax, %cr4
    movl %cr4, %esi
    DONE(t_cr4r, r_cr4)
    movw %si, A(r_cr4) + 4
    movl $0x100, %eax                   /* reserved bit -> #GP(0) */
    TRY(t_cr4g) movl %eax, %cr4
    DONE(t_cr4g, r_cr4 + 6)
    xorl %eax, %eax
    TRY(t_cr4z) movl %eax, %cr4
    movl %cr4, %esi
    DONE(t_cr4z, r_tmp)
    movw %si, A(r_cr4) + 10

    /* ---- Paging: INVLPG, WP ---- */
    cld
    movl $PD, %edi
    movl $(3 * 1024), %ecx
    xorl %eax, %eax
    rep stosl
    movl $(PT0 | 7), PD
    movl $(PT1 | 7), PD + 4
    movl $PT0, %edi
    movl $7, %eax
    movl $1024, %ecx
1:  stosl
    addl $0x1000, %eax
    loop 1b
    movl $(0x30000 | 7), PT1 + 5 * 4    /* 405000h: at 30000h */
    movl $(0x32000 | 5), PT1 + 2 * 4    /* 402000h: user, read-only */
    movl $0x11111111, 0x30000
    movl $0x22222222, 0x31000
    movl $PD, %eax                      /* paging on */
    movl %eax, %cr3
    movl %cr0, %eax
    orl $0x80000000, %eax
    movl %eax, %cr0
    jmp 1f
1:
    movl 0x405000, %eax                 /* 30000h's */
    movl %eax, A(r_tlb)
    movl $(0x31000 | 7), PT1 + 5 * 4    /* moved: the TLB still has 30000h */
    movl 0x405000, %eax
    movl %eax, A(r_tlb) + 4
    invlpg 0x405000                     /* now 31000h */
    movl 0x405000, %eax
    movl %eax, A(r_tlb) + 8

    TRY(t_wp0) movl $0x33333333, 0x402000   /* WP clear: ring 0 writes a read-only page */
    DONE(t_wp0, r_wp)
    movl %cr0, %eax
    orl $0x00010000, %eax
    movl %eax, %cr0
    TRY(t_wp1) movl $0x44444444, 0x402000   /* WP set: #PF(3) */
    DONE(t_wp1, r_wp + 4)
    movl 0x32000, %eax
    movw %ax, A(r_wp) + 8
    movl %cr0, %eax
    andl $0xFFFEFFFF, %eax
    movl %eax, %cr0

    TRY(t_inv) invd                     /* ring 0: no fault */
    DONE(t_inv, r_cache)
    TRY(t_wbi) wbinvd
    DONE(t_wbi, r_cache + 4)

    /* ---- #MF: an unmasked division by zero, NE set ---- */
    movl %cr0, %eax
    orl $0x20, %eax
    movl %eax, %cr0
    fninit
    fldcw A(cw_zm)
    fld1
    fdivs A(zero32)                     /* the error pending */
    TRY(t_mf) fwait                     /* #MF here */
    DONE(t_mf, r_mf)
    fnclex
    fninit
    movl %cr0, %eax
    andl $0xFFFFFFDF, %eax
    movl %eax, %cr0

    /* ---- Ring 3: the alignment check ---- */
    movl %cr0, %eax
    orl $0x00040000, %eax               /* AM */
    movl %eax, %cr0
    movw $TSSA, %ax
    ltr %ax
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
    pushfl                              /* AC */
    orl $0x00040000, (%esp)
    popfl
    TRY(t_ac1) movl A(m_x) + 1, %eax    /* misaligned: #AC(0) */
    DONE(t_ac1, r_ac)
    TRY(t_ac2) movl A(m_x), %eax        /* aligned */
    DONE(t_ac2, r_ac + 4)
    pushfl
    andl $0xFFFBFFFF, (%esp)
    popfl
    TRY(t_ac3) movl A(m_x) + 1, %eax    /* AC clear */
    DONE(t_ac3, r_ac + 8)
    TRY(t_inv3) invd                    /* ring 3: #GP(0) */
    DONE(t_inv3, r_cache + 8)
    lcall $(GATEB | 3), $0

back0:
    movw $DATA32, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %ss
    movl A(saved_esp0), %esp
    movl %cr0, %eax                     /* AM and paging off, then real mode */
    andl $0x7FFBFFFF, %eax
    movl %eax, %cr0
    ljmp $CODE16, $A(pm16)

/* ---- Exceptions: the vector, the error code, CR2; past the instruction ---- */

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

exc_plain:
    movb %al, %ss:A(last_vec)
    movb $0, %ss:A(last_vec) + 1
    movw $0xEEEE, %ss:A(last_err)
    movzwl %ss:A(skip), %eax
    addl %eax, 4(%esp)
    popl %eax
    iretl

exc_err:
    movb %al, %ss:A(last_vec)
    movb $0, %ss:A(last_vec) + 1
    movl 4(%esp), %eax
    movw %ax, %ss:A(last_err)
    movzwl %ss:A(skip), %eax
    addl %eax, 8(%esp)
    popl %eax
    addl $4, %esp
    iretl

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

    /* ---- The results ---- */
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
    CHECK(t_probe, r_probe, 1, x_probe)
    CHECK(t_det, r_det, 2, x_det)
    CHECK(t_cr0, r_cr0, 6, x_cr0)
    CHECK(t_bswap, r_bswap, 2, x_bswap)
    CHECK(t_xadd, r_xadd, 4, x_xadd)
    CHECK(t_cmpx, r_cmpx, 4, x_cmpx)
    CHECK(t_cpuid, r_cpuid, 6, x_cpuid)
    CHECK(t_cr4, r_cr4, 6, x_cr4)
    CHECK(t_tlb, r_tlb, 6, x_tlb)
    CHECK(t_wp, r_wp, 5, x_wp)
    CHECK(t_cache, r_cache, 6, x_cache)
    CHECK(t_mf, r_mf, 2, x_mf)
    CHECK(t_ac, r_ac, 6, x_ac)
    .word 0

t_title:  .asciz "486"
t_probe:  .asciz "BIOS INT 68h:"
r_probe:  .word 0
x_probe:  .word 0x4F95
t_det:    .asciz "EFLAGS AC, ID toggle:"
t_cr0:    .asciz "CR0 ET, CD NW, NW alone (13, 0), NE WP AM:"
t_bswap:  .asciz "BSWAP:"
t_xadd:   .asciz "XADD m, EAX; EBX, ECX:"
t_cmpx:   .asciz "CMPXCHG equal: m, ZF; not: EAX, ZF:"
t_cpuid:  .asciz "CPUID 0: EAX, EBX; 1: EAX, EDX:"
t_cr4:    .asciz "CR4 VME|PVI, reserved (13, 0), clear:"
t_tlb:    .asciz "INVLPG: before, PTE changed, after:"
t_wp:     .asciz "WP clear, set (14, 3), the page:"
t_cache:  .asciz "INVD, WBINVD, INVD ring 3 (13, 0):"
t_mf:     .asciz "NE: FWAIT's #MF (16):"
t_ac:     .asciz "ring 3 AM: AC odd (17, 0), even, AC clear:"
t_ok:     .asciz " OK"
t_bad:    .asciz " BAD"

    .balign 4
x_det:    .word 1, 1
x_cr0:    .word 0x0010, 0, 13, 0, 0x0020, 0x0005
x_bswap:  .word 0x3412, 0x7856
x_xadd:   .word 12, 7, 7, 3
x_cmpx:   .word 9, 1, 9, 0
x_cpuid:  .word 0xFFFF, 0xFFFF, 1, 0x6547, 0x0435, 3
x_cr4:    .word 0xFFFF, 0xFFFF, 3, 13, 0, 0
x_tlb:    .word 0x1111, 0x1111, 0x1111, 0x1111, 0x2222, 0x2222
x_wp:     .word 0xFFFF, 0xFFFF, 14, 3, 0x3333
x_cache:  .word 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 13, 0
x_mf:     .word 16, 0xEEEE
x_ac:     .word 17, 0, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF

    .balign 4
r_det:    .word 0, 0
r_cr0:    .word 0, 0, 0, 0, 0, 0
r_bswap:  .word 0, 0
r_xadd:   .word 0, 0, 0, 0
r_cmpx:   .word 0, 0, 0, 0
r_cpuid:  .word 0, 0, 0, 0, 0, 0
r_cr4:    .word 0, 0, 0, 0, 0, 0
r_tlb:    .word 0, 0, 0, 0, 0, 0
r_wp:     .word 0, 0, 0, 0, 0, 0
r_cache:  .word 0, 0, 0, 0, 0, 0
r_mf:     .word 0, 0
r_ac:     .word 0, 0, 0, 0, 0, 0
r_tmp:    .word 0, 0
m_x:      .long 0, 0
zero32:   .long 0
cw_zm:    .word 0x037B                  /* all masked but ZM */
skip:     .word 0
last_vec: .word 0
last_err: .word 0
saved_sp: .word 0
    .balign 4
saved_esp0: .long 0

    .balign 8
gdt:
    DESC32(0, 0, 0, 0)
    DESC32(0, 0xFFFFF, 0x9A, 0xC)               /* CODE32 */
    DESC32(0, 0xFFFFF, 0x92, 0xC)               /* DATA32 */
    DESC32(0, 0xFFFF, 0x9A, 0)                  /* CODE16 */
    DESC32(0, 0xFFFF, 0x92, 0)                  /* DATA16 */
    DESC32(0, 0xFFFFF, 0xFA, 0xC)               /* CODE3 */
    DESC32(0, 0xFFFFF, 0xF2, 0xC)               /* DATA3 */
    DESC32(A(tss_a), 0x67, 0x89, 0)             /* TSSA */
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
idt_end:

gdtr:   .word gdt_end - gdt - 1; .long A(gdt)
idtr:   .word idt_end - idt - 1; .long A(idt)
idtr0:  .word 0x3FF; .long 0

    .balign 4
tss_a:
    .long 0
    .long A(stack0_top), DATA32                 /* ESP0, SS0 */
    .fill 0x66 - 12, 1, 0
    .word 0x68

    .balign 4
    .fill 256, 1, 0
stack3_top:
    .fill 512, 1, 0
stack0_top:
