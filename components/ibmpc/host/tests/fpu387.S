/* The 387 (PC_CPU=386, PC_FPU=1): CR0's ET; FSIN, FCOS, FSINCOS (and an
 * argument out of their range); FPREM1 against FPREM; FUCOM against FCOM
 * with a quiet NaN, FUCOMPP's pops; affine infinity; the environment in
 * real mode with 16- and 32-bit operands (14 and 28 bytes, the instruction
 * and operand pointers), FSETPM changing nothing, FSAVE and FRSTOR's 108
 * bytes; then in a 32-bit protected-mode segment its environment with the
 * selectors and 32-bit offsets, and with 16-bit operands. Each line: the
 * value, what it should be, OK or BAD; at the end the number of BADs.
 */
#include "boot.h"

#define CODE32  0x08
#define DATA32  0x10
#define CODE16  0x18
#define DATA16  0x20

#define DESC32(base, limit, access, flags) \
    .word ((limit) & 0xFFFF), ((base) & 0xFFFF); \
    .byte (((base) >> 16) & 0xFF), (access), ((((limit) >> 16) & 0x0F) | ((flags) << 4)), (((base) >> 24) & 0xFF)

#define CHECK(label, want)  movw $A(label), %si; movw $(want), %bx; call check
#define CHECKW(label, at, want)  movw A(at), %ax; CHECK(label, want)

main:
    movw $A(t_title), %si
    call print
    call newline

    /* ---- CR0's ET: a 387 ---- */
    smsw %ax
    andw $0x10, %ax
    CHECK(t_et, 0x10)

    /* ---- sin(pi/6), cos(pi/3), sincos(0.5) (x 10000) ---- */
    fninit
    fldpi
    fidivs A(i_6)
    fsin
    fimuls A(i_10000)
    fistps A(w)
    CHECKW(t_sin, w, 5000)
    fldpi
    fidivs A(i_3)
    fcos
    fimuls A(i_10000)
    fistps A(w)
    CHECKW(t_cos, w, 5000)
    flds A(f_half)
    fsincos                         /* ST the cosine, ST(1) the sine */
    fimuls A(i_10000)
    fistps A(w)
    CHECKW(t_sc_cos, w, 8776)
    fimuls A(i_10000)
    fistps A(w)
    CHECKW(t_sc_sin, w, 4794)

    /* ---- sin(2^63): out of range, C2 ---- */
    fldt A(big)
    fsin
    fnstsw A(w)
    fstp %st(0)
    movw A(w), %ax
    andw $0x0400, %ax
    CHECK(t_range, 0x0400)

    /* ---- 11 FPREM1 3: -1, quotient 4 (C0); 11 FPREM 3: 2, quotient 3 (C3 C1) ---- */
    fninit
    filds A(i_3)
    filds A(i_11)
    fprem1
    fnstsw A(w)
    fistps A(l)
    fstp %st(0)
    CHECKW(t_prem1, l, 0xFFFF)
    movw A(w), %ax
    andw $0x4700, %ax
    CHECK(t_prem1cc, 0x0100)
    filds A(i_3)
    filds A(i_11)
    fprem
    fnstsw A(w)
    fistps A(l)
    fstp %st(0)
    CHECKW(t_prem, l, 2)
    movw A(w), %ax
    andw $0x4700, %ax
    CHECK(t_premcc, 0x4200)

    /* ---- 3 FPREM1 4: -1 (above half of it: quotient 1, C1) ---- */
    filds A(i_4)
    filds A(i_3)
    fprem1
    fnstsw A(w)
    fistps A(l)
    fstp %st(0)
    CHECKW(t_half, l, 0xFFFF)
    movw A(w), %ax
    andw $0x4700, %ax
    CHECK(t_halfcc, 0x0200)

    /* ---- a quiet NaN: FUCOM unordered without IE, FCOM with it ---- */
    fninit
    fldt A(qnan)
    fld1
    fucom %st(1)
    fnstsw A(w)
    movw A(w), %ax
    andw $0x4501, %ax
    CHECK(t_fucom, 0x4500)
    fnclex
    fcom %st(1)
    fnstsw A(w)
    movw A(w), %ax
    andw $0x4501, %ax
    CHECK(t_fcom, 0x4501)

    /* ---- FUCOMPP: equal, two popped ---- */
    fninit
    fld1
    fld1
    fucompp
    fnstsw A(w)
    movw A(w), %ax
    andw $0x7D00, %ax               /* C3 C2 C0 and TOP */
    CHECK(t_fucompp, 0x4000)

    /* ---- -inf FCOM +inf: less (affine, IC as FNINIT left it), ZE ---- */
    fninit
    fld1
    fldz
    fdivrp %st, %st(1)
    fld %st(0)
    fchs
    fcompp
    fnstsw A(w)
    movw A(w), %ax
    andw $0x4504, %ax
    CHECK(t_affine, 0x0104)

    /* ---- the environment in real mode: 14 bytes, then 28 ---- */
    fninit
    flds A(f_half)                  /* (the operand pointer) */
L1: fldpi                           /* (the instruction pointer: no operand) */
    fnstenv A(env)
    CHECKW(t_e16ip, env + 6, A(L1))
    CHECKW(t_e16op, env + 8, 0x01EB)        /* D9 EB, linear bits 16-19 0 */
    CHECKW(t_e16dp, env + 10, A(f_half))
    .byte 0x66                      /* 32-bit operands */
    fnstenv A(env)
    CHECKW(t_e32cw, env, 0x037F)
    CHECKW(t_e32hi, env + 2, 0xFFFF)
    CHECKW(t_e32ip, env + 12, A(L1))
    CHECKW(t_e32op, env + 16, 0x01EB)
    CHECKW(t_e32iph, env + 18, 0)
    CHECKW(t_e32dp, env + 20, A(f_half))
    fninit

    /* ---- FSETPM: nothing on the 387 (still the real-mode layout) ---- */
    .byte 0xDB, 0xE4                /* FSETPM (LLVM's assembler hasn't it) */
L2: fldpi
    fnstenv A(env)
    CHECKW(t_setpm, env + 8, 0x01EB)
    fninit

    /* ---- FSAVE and FRSTOR with 32-bit operands: the registers from 28 ---- */
    fldpi
    .byte 0x66
    fnsave A(save)
    CHECKW(t_save, save + 28, 0xC235)       /* pi's mantissa, its low word */
    CHECKW(t_save2, save + 36, 0x4000)      /* and the exponent */
    .byte 0x66
    frstor A(save)
    fimuls A(i_10000)
    fistps A(w)
    CHECKW(t_rstor, w, 31416)

    /* ---- the environment in 32-bit protected mode ---- */
    movw %sp, A(saved_sp)
    cli
    lgdt A(gdtr)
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
    movl $A(stack_top), %esp
    fninit
PM1:
    fldl A(dval)                    /* DD 05: opcode 505h, the operand at DS */
    fnstenv A(env)                  /* 32-bit operands (the D bit) */
    .byte 0x66                      /* and 16-bit */
    fnstenv A(env16)
    fninit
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
    sti
    CHECKW(t_p32ip, env + 12, A(PM1))
    CHECKW(t_p32iph, env + 14, 0)
    CHECKW(t_p32cs, env + 16, CODE32)
    CHECKW(t_p32op, env + 18, 0x0505)
    CHECKW(t_p32dp, env + 20, A(dval))
    CHECKW(t_p32ds, env + 24, DATA32)
    CHECKW(t_p16ip, env16 + 6, A(PM1))
    CHECKW(t_p16cs, env16 + 8, CODE32)
    CHECKW(t_p16dp, env16 + 10, A(dval))
    CHECKW(t_p16ds, env16 + 12, DATA32)

    /* ---- unsupported 80-bit formats (unnormal, pseudo-NaN/inf/zero): IE on 387 ---- */
    fninit
    fldt A(unnorm)
    fxam
    fnstsw A(w)
    movw A(w), %ax
    andw $0x4501, %ax               /* C3 C2 C0 and IE: 0000 (unsupported, no IE) */
    CHECK(t_fxam_un, 0x0000)
    fld1
    faddp %st, %st(1)               /* 1 + unnormal -> IE, indefinite */
    fnstsw A(w)
    fstpt A(tmp80)
    movw A(w), %ax
    andw $0x0001, %ax
    CHECK(t_add_un, 0x0001)
    CHECKW(t_add_un_e, tmp80 + 8, 0xFFFF)

    fninit
    fldt A(pnan)
    fxam
    fnstsw A(w)
    movw A(w), %ax
    andw $0x4501, %ax               /* FXAM pseudo-NaN: unsupported (0), no IE */
    CHECK(t_fxam_pn, 0x0000)
    fld1
    fucompp                         /* even FUCOM raises IE on pseudo-NaN */
    fnstsw A(w)
    movw A(w), %ax
    andw $0x4501, %ax
    CHECK(t_ucom_pn, 0x4501)

    fninit
    fldt A(pinf)
    fistps A(w)                     /* pseudo-inf -> IE + 0x8000 */
    fnstsw A(l)
    movw A(l), %ax
    andw $0x0001, %ax
    CHECK(t_ist_pi, 0x0001)
    CHECKW(t_ist_piv, w, 0x8000)

    fninit
    fldt A(pzero)
    fsqrt                           /* pseudo-zero -> IE */
    fnstsw A(w)
    fstp %st(0)
    movw A(w), %ax
    andw $0x0001, %ax
    CHECK(t_sqrt_pz, 0x0001)

    movw $A(t_bads), %si
    call print
    movw A(bads), %ax
    call hex16
    call newline
3:  hlt
    jmp 3b

/* SI: the label, AX: the value, BX: what it should be */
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

f_half:     .long 0x3F000000
dval:       .quad 0x4000000000000000    /* 2.0 */
i_3:        .word 3
i_4:        .word 4
i_6:        .word 6
i_11:       .word 11
i_10000:    .word 10000
big:        .quad 0x8000000000000000    /* 2^63 */
            .word 0x403E
qnan:       .quad 0xC000000000000000
            .word 0x7FFF
unnorm:     .quad 0x4000000000000000    /* exp=3FFF, J=0, frac!=0 (unnormal) */
            .word 0x3FFF
pnan:       .quad 0x4000000000000001    /* exp=7FFF, J=0, frac!=0 (pseudo-NaN) */
            .word 0x7FFF
pinf:       .quad 0x0000000000000000    /* exp=7FFF, J=0, frac=0 (pseudo-inf) */
            .word 0x7FFF
pzero:      .quad 0x0000000000000000    /* exp=3FFF, J=0, frac=0 (pseudo-zero) */
            .word 0x3FFF
tmp80:      .space 10
bads:       .word 0
w:          .word 0
l:          .long 0
saved_sp:   .word 0
env:        .space 28
env16:      .space 14
save:       .space 108

    .balign 8
gdt:
    DESC32(0, 0, 0, 0)
    DESC32(0, 0xFFFFF, 0x9A, 0xC)               /* CODE32 */
    DESC32(0, 0xFFFFF, 0x92, 0xC)               /* DATA32 */
    DESC32(0, 0xFFFF, 0x9A, 0)                  /* CODE16 */
    DESC32(0, 0xFFFF, 0x92, 0)                  /* DATA16 */
gdt_end:
gdtr:   .word gdt_end - gdt - 1; .long A(gdt)

t_title:    .asciz "387"
t_et:       .asciz "CR0's ET: "
t_sin:      .asciz "sin(pi/6) x 10000: "
t_cos:      .asciz "cos(pi/3) x 10000: "
t_sc_cos:   .asciz "FSINCOS 0.5, cos: "
t_sc_sin:   .asciz "FSINCOS 0.5, sin: "
t_range:    .asciz "sin(2^63), C2: "
t_prem1:    .asciz "11 FPREM1 3: "
t_prem1cc:  .asciz "its C0 (4): "
t_prem:     .asciz "11 FPREM 3: "
t_premcc:   .asciz "its C3 C1 (3): "
t_half:     .asciz "3 FPREM1 4: "
t_halfcc:   .asciz "its C1 (1): "
t_fucom:    .asciz "FUCOM QNaN, no IE: "
t_fcom:     .asciz "FCOM QNaN, IE: "
t_fucompp:  .asciz "FUCOMPP 1 1, TOP: "
t_affine:   .asciz "-inf FCOM +inf: "
t_e16ip:    .asciz "real env 14, IP: "
t_e16op:    .asciz "opcode: "
t_e16dp:    .asciz "operand: "
t_e32cw:    .asciz "real env 28, CW: "
t_e32hi:    .asciz "its top half: "
t_e32ip:    .asciz "IP: "
t_e32op:    .asciz "opcode: "
t_e32iph:   .asciz "IP 31-16: "
t_e32dp:    .asciz "operand: "
t_setpm:    .asciz "FSETPM, still real: "
t_save:     .asciz "FSAVE 108, ST0 low: "
t_save2:    .asciz "ST0 exponent: "
t_rstor:    .asciz "FRSTOR, pi x 10000: "
t_p32ip:    .asciz "PM env 28, EIP: "
t_p32iph:   .asciz "EIP 31-16: "
t_p32cs:    .asciz "CS: "
t_p32op:    .asciz "opcode: "
t_p32dp:    .asciz "operand: "
t_p32ds:    .asciz "DS: "
t_p16ip:    .asciz "PM env 14, IP: "
t_p16cs:    .asciz "CS: "
t_p16dp:    .asciz "operand: "
t_p16ds:    .asciz "DS: "
t_fxam_un:  .asciz "FXAM unnormal: "
t_add_un:   .asciz "FADD unnormal, IE: "
t_add_un_e: .asciz "FADD unnormal, exp: "
t_fxam_pn:  .asciz "FXAM pseudo-NaN: "
t_ucom_pn:  .asciz "FUCOM pseudo-NaN: "
t_ist_pi:   .asciz "FISTP pseudo-inf, IE: "
t_ist_piv:  .asciz "FISTP pseudo-inf, val: "
t_sqrt_pz:  .asciz "FSQRT pseudo-zero, IE: "
t_bads:     .asciz "BADs: "
s_ok:       .asciz " OK"
s_bad:      .asciz " BAD"

    .fill 256, 1, 0
stack_top:
