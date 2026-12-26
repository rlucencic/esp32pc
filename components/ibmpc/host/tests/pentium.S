/* Pentium P54C (PC_MACHINE=at PC_CPU=pentium PC_FPU=1):
 *  1. CPUID leaf 0 (EAX=1) & leaf 1 (EAX=0x052C, EDX=0x01BF)
 *  2. RDTSC advances monotonically
 *  3. WRMSR/RDMSR 0x10 (TSC) and 0x00 (MC_ADDR); invalid MSR -> #GP(0)
 *  4. CMPXCHG8B match (ZF=1, stores ECX:EBX) and mismatch (ZF=0, loads EDX:EAX)
 *  5. CR4.PSE 4 MB page mapping linear 0x00800000 -> physical 0x00000000
 *  6. CR4.TSD: RDTSC at CPL 3 raises #GP(0)
 */
#include "boot.h"

#define CODE32  0x08
#define DATA32  0x10
#define CODE16  0x18
#define DATA16  0x20
#define TSS32   0x28
#define CODE32U 0x33
#define DATA32U 0x3B
#define PD      0x20000

#define DESC32(base, limit, access, flags) \
    .word ((limit) & 0xFFFF), ((base) & 0xFFFF); \
    .byte (((base) >> 16) & 0xFF), (access), ((((limit) >> 16) & 0x0F) | ((flags) << 4)), (((base) >> 24) & 0xFF)

main:
    movw $A(t_title), %si
    call print
    call newline

    /* Prepare 32-bit TSS for ring 3 -> ring 0 #GP transition */
    movl $A(stack0_top), A(tss) + 4
    movw $DATA32, A(tss) + 8
    movw $A(tss), A(gdt) + TSS32 + 2

    /* IDT vector 13 (#GP) -> gp_handler */
    movw $A(gp_handler), A(idt) + 13 * 8
    movw $CODE32, A(idt) + 13 * 8 + 2
    movb $0, A(idt) + 13 * 8 + 4
    movb $0x8E, A(idt) + 13 * 8 + 5
    movw $0, A(idt) + 13 * 8 + 6

    movw %sp, A(saved_sp)
    cli
    lgdt A(gdtr)
    lidt A(idtr)
    movl %cr0, %eax
    orb $1, %al
    movl %eax, %cr0
    ljmpl $CODE32, $A(pm32)

.code32
pm32:
    movw $DATA32, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %ss
    movl $A(stack0_top), %esp
    movw $TSS32, %ax
    ltr %ax

    /* 1. CPUID leaf 0 & leaf 1 */
    xorl %eax, %eax
    cpuid
    movw %ax, A(r_cpuid0)
    movl $1, %eax
    cpuid
    movw %ax, A(r_cpuid1_eax)
    movw %dx, A(r_cpuid1_edx)

    /* 2. RDTSC advances */
    rdtsc
    movl %eax, %ebx
    nop
    nop
    nop
    rdtsc
    subl %ebx, %eax
    cmpl $0, %eax
    setg %al
    movzbw %al, %ax
    movw %ax, A(r_rdtsc)

    /* 3. WRMSR/RDMSR 0x10 (TSC) & 0x00 (MC_ADDR) */
    movl $0x10, %ecx
    movl $0x56780000, %eax
    movl $0x00001234, %edx
    wrmsr
    rdtsc
    movw %dx, A(r_tsc_hi)

    movl $0x00, %ecx
    movl $0xDEADBEEF, %eax
    movl $0x0000CAFE, %edx
    wrmsr
    xorl %eax, %eax
    xorl %edx, %edx
    rdmsr
    movw %ax, A(r_msr_lo)
    movw %dx, A(r_msr_hi)

    /* 4. CMPXCHG8B match and mismatch */
    movl $0x11223344, A(q64)
    movl $0x55667788, A(q64) + 4
    movl $0x11223344, %eax
    movl $0x55667788, %edx
    movl $0xAABBCCDD, %ebx
    movl $0xEEFF0011, %ecx
    lock cmpxchg8b A(q64)
    setz %al
    movzbw %al, %ax
    movw %ax, A(r_cx8_zf1)
    movw A(q64), %ax
    movw %ax, A(r_cx8_val)

    /* Mismatch: EAX:EDX != q64 -> ZF=0, loads q64 into EAX:EDX */
    movl $0, %eax
    movl $0, %edx
    cmpxchg8b A(q64)
    setz %bl
    movzbw %bl, %bx
    movw %bx, A(r_cx8_zf0)
    movw %ax, A(r_cx8_lo)
    movw %dx, A(r_cx8_hi)

    /* 5. CR4.PSE 4 MB page: PDE[0] = 0..4MB (identity), PDE[2] = 8MB..12MB -> phys 0..4MB */
    cld
    movl $PD, %edi
    movl $1024, %ecx
    xorl %eax, %eax
    rep stosl
    movl $0x00000087, PD            /* 0..4MB: P|RW|US|PS */
    movl $0x00000087, PD + 8        /* 8..12MB -> phys 0..4MB: P|RW|US|PS */

    movl $0x10, %eax                /* CR4.PSE */
    movl %eax, %cr4
    movl $PD, %eax
    movl %eax, %cr3
    movl %cr0, %eax
    orl $0x80000000, %eax           /* PG=1 */
    movl %eax, %cr0
    jmp 1f
1:
    movl $0xCAFEBABE, 0x30000
    movl 0x00830000, %eax           /* read via 4 MB alias at 8 MB + 0x30000 */
    movw %ax, A(r_pse_rd)
    movl $0x12345678, 0x00830004    /* write via 4 MB alias -> sets Dirty in PDE[2] */
    movl 0x30004, %eax
    movw %ax, A(r_pse_wr)
    movl PD + 8, %eax
    andw $0x0060, %ax               /* A (0x20) | D (0x40) */
    movw %ax, A(r_pse_ad)

    /* Turn paging off */
    movl %cr0, %eax
    andl $0x7FFFFFFF, %eax
    movl %eax, %cr0
    jmp 2f
2:

    /* 6. Invalid MSR 0x9999 -> #GP(0) (stage 1) */
    movl $1, A(stage)
    movl $0x9999, %ecx
    rdmsr
    hlt

after_msr_gp:
    /* 7. CR4.TSD=1 + RDTSC at CPL 3 -> #GP(0) (stage 2) */
    movl $0x04, %eax                /* CR4.TSD */
    movl %eax, %cr4
    movl $2, A(stage)
    pushl $DATA32U
    pushl $A(u3_stack_top)
    pushl $0x00000002
    pushl $CODE32U
    pushl $A(ring3_tsd)
    iretl

ring3_tsd:
    rdtsc                           /* must #GP(0) */
    hlt

gp_handler:
    movw $DATA32, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %ss
    movl $A(stack0_top), %esp
    movl A(stage), %eax
    cmpl $1, %eax
    je gp_stage1
    movw $1, A(r_tsd_gp)
    xorl %eax, %eax
    movl %eax, %cr4
    ljmp $CODE16, $A(pm16)

gp_stage1:
    movw $1, A(r_msr_gp)
    jmp after_msr_gp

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
    lidt A(rm_idtr)
    sti

    movw $A(t_id0), %si;    movw A(r_cpuid0), %ax;     movw $0x0001, %bx; call check
    movw $A(t_id1a), %si;   movw A(r_cpuid1_eax), %ax; movw $0x052C, %bx; call check
    movw $A(t_id1d), %si;   movw A(r_cpuid1_edx), %ax; movw $0x01BF, %bx; call check
    movw $A(t_tsc), %si;    movw A(r_rdtsc), %ax;      movw $0x0001, %bx; call check
    movw $A(t_tschi), %si;  movw A(r_tsc_hi), %ax;     movw $0x1234, %bx; call check
    movw $A(t_msrlo), %si;  movw A(r_msr_lo), %ax;     movw $0xBEEF, %bx; call check
    movw $A(t_msrhi), %si;  movw A(r_msr_hi), %ax;     movw $0xCAFE, %bx; call check
    movw $A(t_msrgp), %si;  movw A(r_msr_gp), %ax;     movw $0x0001, %bx; call check
    movw $A(t_cx1), %si;    movw A(r_cx8_zf1), %ax;    movw $0x0001, %bx; call check
    movw $A(t_cxv), %si;    movw A(r_cx8_val), %ax;    movw $0xCCDD, %bx; call check
    movw $A(t_cx0), %si;    movw A(r_cx8_zf0), %ax;    movw $0x0000, %bx; call check
    movw $A(t_cxl), %si;    movw A(r_cx8_lo), %ax;     movw $0xCCDD, %bx; call check
    movw $A(t_cxh), %si;    movw A(r_cx8_hi), %ax;     movw $0x0011, %bx; call check
    movw $A(t_pser), %si;   movw A(r_pse_rd), %ax;     movw $0xBABE, %bx; call check
    movw $A(t_psew), %si;   movw A(r_pse_wr), %ax;     movw $0x5678, %bx; call check
    movw $A(t_psead), %si;  movw A(r_pse_ad), %ax;     movw $0x0060, %bx; call check
    movw $A(t_tsd), %si;    movw A(r_tsd_gp), %ax;     movw $0x0001, %bx; call check

    movw $A(t_bads), %si
    call print
    movw A(bads), %ax
    call hex16
    call newline
3:  hlt
    jmp 3b

check:
    call print
    call hex16
    pushw %ax
    movb $0x0E, %ah
    movb $' ', %al
    int $0x10
    movw %bx, %ax
    call hex16
    popw %ax
    movw $A(s_ok), %si
    cmpw %bx, %ax
    je 1f
    movw $A(s_bad), %si
    incw A(bads)
1:  call print
    call newline
    ret

    .balign 8
q64:          .quad 0
r_cpuid0:     .word 0
r_cpuid1_eax: .word 0
r_cpuid1_edx: .word 0
r_rdtsc:      .word 0
r_tsc_hi:     .word 0
r_msr_lo:     .word 0
r_msr_hi:     .word 0
r_msr_gp:     .word 0
r_cx8_zf1:    .word 0
r_cx8_val:    .word 0
r_cx8_zf0:    .word 0
r_cx8_lo:     .word 0
r_cx8_hi:     .word 0
r_pse_rd:     .word 0
r_pse_wr:     .word 0
r_pse_ad:     .word 0
r_tsd_gp:     .word 0
bads:         .word 0
saved_sp:     .word 0
stage:        .long 0

    .balign 8
gdt:
    DESC32(0, 0, 0, 0)
    DESC32(0, 0xFFFFF, 0x9A, 0xC)       /* CODE32 */
    DESC32(0, 0xFFFFF, 0x92, 0xC)       /* DATA32 */
    DESC32(0, 0xFFFF, 0x9A, 0)          /* CODE16 */
    DESC32(0, 0xFFFF, 0x92, 0)          /* DATA16 */
    DESC32(0, 0x67, 0x89, 0)            /* TSS32 */
    DESC32(0, 0xFFFFF, 0xFA, 0xC)       /* CODE32U */
    DESC32(0, 0xFFFFF, 0xF2, 0xC)       /* DATA32U */
gdt_end:
gdtr:    .word gdt_end - gdt - 1; .long A(gdt)
    .balign 8
idt:     .space 16 * 8
idtr:    .word 16 * 8 - 1; .long A(idt)
rm_idtr: .word 0x3FF; .long 0
    .balign 8
tss:     .space 0x68

t_title: .asciz "Pentium P54C"
t_id0:   .asciz "CPUID 0 EAX: "
t_id1a:  .asciz "CPUID 1 EAX: "
t_id1d:  .asciz "CPUID 1 EDX: "
t_tsc:   .asciz "RDTSC advances: "
t_tschi: .asciz "WRMSR TSC hi: "
t_msrlo: .asciz "MSR 0 lo: "
t_msrhi: .asciz "MSR 0 hi: "
t_msrgp: .asciz "Invalid MSR #GP: "
t_cx1:   .asciz "CMPXCHG8B match ZF: "
t_cxv:   .asciz "CMPXCHG8B stored: "
t_cx0:   .asciz "CMPXCHG8B miss ZF: "
t_cxl:   .asciz "CMPXCHG8B EAX: "
t_cxh:   .asciz "CMPXCHG8B EDX: "
t_pser:  .asciz "PSE 4MB read: "
t_psew:  .asciz "PSE 4MB write: "
t_psead: .asciz "PSE PDE A|D: "
t_tsd:   .asciz "CR4.TSD CPL3 #GP: "
t_bads:  .asciz "BADs: "
s_ok:    .asciz " OK"
s_bad:   .asciz " BAD"

    .fill 256, 1, 0
stack0_top:
    .fill 256, 1, 0
u3_stack_top:
