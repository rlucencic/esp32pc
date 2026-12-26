/* 486DX2 VME & PVI (PC_MACHINE=at PC_CPU=486dx2):
 *  1. V86 mode with IOPL=0, CR4.VME=1:
 *     - CLI / PUSHF -> IOPL=3, IF=0 (VIF=0)
 *     - STI / PUSHF -> IOPL=3, IF=1 (VIF=1)
 *     - POPF (IF=0) / PUSHF -> IF=0; POPF (IF=1) / PUSHF -> IF=1
 *     - INT 0x60 (IRB bit 0 = redirect) -> runs real-mode IVT handler + IRET
 *     - INT 0x61 (IRB bit 1 = trap) -> #GP(0) to ring-0 monitor
 *     - VIP=1 + STI -> #GP(0) to ring-0 monitor
 *  2. Protected mode CPL=3, IOPL=0, CR4.PVI=1:
 *     - CLI and STI succeed without #GP
 */
#include "boot.h"

#define CODE32  0x08
#define DATA32  0x10
#define CODE16  0x18
#define DATA16  0x20
#define TSS32   0x28
#define CODE32U 0x33
#define DATA32U 0x3B

#define DESC32(base, limit, access, flags) \
    .word ((limit) & 0xFFFF), ((base) & 0xFFFF); \
    .byte (((base) >> 16) & 0xFF), (access), ((((limit) >> 16) & 0x0F) | ((flags) << 4)), (((base) >> 24) & 0xFF)

main:
    movw $A(t_title), %si
    call print
    call newline

    /* Install real-mode IVT handler for INT 0x60 */
    movw $A(ivt60), (0x60 * 4)
    movw $0, (0x60 * 4 + 2)

    /* Prepare 32-bit TSS: ESP0, SS0, I/O map base = 0x88 (IRB at 0x68..0x87) */
    movl $A(stack0_top), A(tss) + 4
    movw $DATA32, A(tss) + 8
    movw $0x88, A(tss) + 0x66
    /* Set all IRB bits to 1, then clear bit 0x60 so INT 0x60 redirects */
    movw $A(tss) + 0x68, %di
    movw $32, %cx
    movb $0xFF, %al
    rep stosb
    andb $~(1 << 0), A(tss) + 0x68 + (0x60 / 8)

    /* Patch TSS descriptor base */
    movw $A(tss), A(gdt) + TSS32 + 2

    /* Build IDT: vector 13 (#GP) -> gp_handler */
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

    /* Enable CR4.VME | CR4.PVI */
    movl $3, %eax
    movl %eax, %cr4

    /* Enter V86 mode (IOPL=0, IF=1, VM=1, VIF=0, VIP=0) */
    movl $1, A(stage)
    pushl $0                        /* GS */
    pushl $0                        /* FS */
    pushl $0                        /* DS */
    pushl $0                        /* ES */
    pushl $0                        /* SS */
    pushl $A(v86_stack_top)         /* ESP */
    pushl $0x00020002               /* EFLAGS: VM=1, IF=0, IOPL=0 */
    pushl $0                        /* CS */
    pushl $A(v86_entry)             /* EIP */
    iretl

.code16
v86_entry:
    /* 1. CLI -> VIF=0; PUSHF should show IOPL=3 (0x3000), IF=0 */
    cli
    pushf
    popw %ax
    andw $0x3200, %ax
    movw %ax, A(r_cli)

    /* 2. STI -> VIF=1; PUSHF should show IOPL=3 (0x3000), IF=1 (0x0200) */
    sti
    pushf
    popw %ax
    andw $0x3200, %ax
    movw %ax, A(r_sti)

    /* 3. POPF clearing IF -> VIF=0; POPF setting IF -> VIF=1 */
    pushf
    popw %ax
    andw $~0x0200, %ax
    pushw %ax
    popf
    pushf
    popw %ax
    andw $0x0200, %ax
    movw %ax, A(r_popf0)

    pushf
    popw %ax
    orw $0x0200, %ax
    pushw %ax
    popf
    pushf
    popw %ax
    andw $0x0200, %ax
    movw %ax, A(r_popf1)

    /* 4. INT 0x60: IRB bit 0 -> redirects to real-mode IVT without #GP */
    movw $0, A(r_int60)
    int $0x60

    /* 5. INT 0x61: IRB bit 1 -> #GP(0) to ring-0 monitor (stage 1) */
    int $0x61
    /* Should never reach here */
    hlt

ivt60:
    movw $0x1234, A(r_int60)
    iret

v86_vip_entry:
    /* 6. VIP=1, VIF=0: STI must #GP(0) to ring-0 monitor (stage 2) */
    sti
    hlt

.code32
gp_handler:
    movw $DATA32, %ax
    movw %ax, %ds
    movw %ax, %es
    movl A(stage), %eax
    cmpl $1, %eax
    je gp_stage1
    cmpl $2, %eax
    je gp_stage2
    jmp gp_stage3

gp_stage1:
    /* Caught INT 0x61 #GP from V86 */
    movw $1, A(r_int61_gp)
    /* Now re-enter V86 with VIP=1, VIF=0 */
    movl $A(stack0_top), %esp
    movl $2, A(stage)
    pushl $0
    pushl $0
    pushl $0
    pushl $0
    pushl $0
    pushl $A(v86_stack_top)
    pushl $0x00120002               /* VM=1, VIP=1, IF=0, IOPL=0 */
    pushl $0
    pushl $A(v86_vip_entry)
    iretl

gp_stage2:
    /* Caught STI #GP with VIP=1 from V86 */
    movw $1, A(r_vip_gp)
    /* Test CR4.PVI at CPL=3, IOPL=0 */
    movl $A(stack0_top), %esp
    movl $3, A(stage)
    pushl $DATA32U                  /* SS */
    pushl $A(u3_stack_top)          /* ESP */
    pushl $0x00000002               /* EFLAGS: IF=0, IOPL=0, VIP=0 */
    pushl $CODE32U                  /* CS */
    pushl $A(ring3_pvi)             /* EIP */
    iretl

ring3_pvi:
    movw $DATA32U, %ax
    movw %ax, %ds
    cli                             /* clears VIF, no #GP */
    sti                             /* sets VIF, no #GP */
    movw $1, A(r_pvi)
    /* Trigger #GP via HLT at CPL 3 to return to ring 0 */
    hlt

gp_stage3:
    movw $DATA32, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %ss
    movl $A(stack0_top), %esp
    xorl %eax, %eax
    movl %eax, %cr4
    ljmp $CODE16, $A(pm16)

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

    movw $A(t_cli), %si;    movw A(r_cli), %ax;      movw $0x3000, %bx; call check
    movw $A(t_sti), %si;    movw A(r_sti), %ax;      movw $0x3200, %bx; call check
    movw $A(t_popf0), %si;  movw A(r_popf0), %ax;    movw $0x0000, %bx; call check
    movw $A(t_popf1), %si;  movw A(r_popf1), %ax;    movw $0x0200, %bx; call check
    movw $A(t_int60), %si;  movw A(r_int60), %ax;    movw $0x1234, %bx; call check
    movw $A(t_int61), %si;  movw A(r_int61_gp), %ax; movw $0x0001, %bx; call check
    movw $A(t_vip), %si;    movw A(r_vip_gp), %ax;   movw $0x0001, %bx; call check
    movw $A(t_pvi), %si;    movw A(r_pvi), %ax;      movw $0x0001, %bx; call check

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

r_cli:      .word 0
r_sti:      .word 0
r_popf0:    .word 0
r_popf1:    .word 0
r_int60:    .word 0
r_int61_gp: .word 0
r_vip_gp:   .word 0
r_pvi:      .word 0
bads:       .word 0
saved_sp:   .word 0
stage:      .long 0

    .balign 8
gdt:
    DESC32(0, 0, 0, 0)
    DESC32(0, 0xFFFFF, 0x9A, 0xC)       /* CODE32 */
    DESC32(0, 0xFFFFF, 0x92, 0xC)       /* DATA32 */
    DESC32(0, 0xFFFF, 0x9A, 0)          /* CODE16 */
    DESC32(0, 0xFFFF, 0x92, 0)          /* DATA16 */
    DESC32(0, 0x88, 0x89, 0)            /* TSS32 (0x68 + 32-byte IRB + 1) */
    DESC32(0, 0xFFFFF, 0xFA, 0xC)       /* CODE32U (ring 3) */
    DESC32(0, 0xFFFFF, 0xF2, 0xC)       /* DATA32U (ring 3) */
gdt_end:
gdtr:    .word gdt_end - gdt - 1; .long A(gdt)
    .balign 8
idt:     .space 16 * 8
idtr:    .word 16 * 8 - 1; .long A(idt)
rm_idtr: .word 0x3FF; .long 0
    .balign 8
tss:     .space 0x89

t_title: .asciz "VME / PVI"
t_cli:   .asciz "V86 CLI+PUSHF: "
t_sti:   .asciz "V86 STI+PUSHF: "
t_popf0: .asciz "V86 POPF IF=0: "
t_popf1: .asciz "V86 POPF IF=1: "
t_int60: .asciz "V86 INT 60 redirect: "
t_int61: .asciz "V86 INT 61 trap #GP: "
t_vip:   .asciz "V86 VIP+STI #GP: "
t_pvi:   .asciz "Ring 3 PVI CLI/STI: "
t_bads:  .asciz "BADs: "
s_ok:    .asciz " OK"
s_bad:   .asciz " BAD"

    .fill 256, 1, 0
stack0_top:
    .fill 256, 1, 0
v86_stack_top:
    .fill 256, 1, 0
u3_stack_top:
