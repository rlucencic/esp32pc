/* Single-stepping (TF) through repeated string instructions: the 386 from
 * its D1 stepping and the 486 trap after each round, IP still on the
 * instruction (its first prefix), and after the last round past it.
 * Windows NT 3.51's setup tells the B1 and earlier, which trapped every
 * second round, from them so (REP MOVSB with CX 2: "an old revision on
 * which Windows NT cannot run"). Each trap's CX and IP are kept; each line:
 * what was looked at, the value, what it should be, OK or BAD; the BADs
 * last. The AT's 286 (it traps each round too), or PC_CPU=386 (486,
 * 486sx, 486dx2).
 */
#include "boot.h"

#define CHECK(label, want)  movw $A(label), %si; movw $(want), %bx; call check
/* trap i's CX, then its IP */
#define REC_CX(i, label, want)  movw A(rec) + 4 * (i), %ax; CHECK(label, want)
#define REC_IP(i, label, want)  movw A(rec) + 4 * (i) + 2, %ax; CHECK(label, want)
/* TF on: POPF doesn't trap itself, the instruction after it does */
#define TRACE_ON  movw $0, A(n); pushf; popw %ax; orw $0x0100, %ax; pushw %ax; popf
/* TF off (its own instructions trap too, after the records looked at) */
#define TRACE_OFF pushf; popw %ax; andw $0xFEFF, %ax; pushw %ax; popf

main:
    movw $A(t_title), %si
    call print
    call newline
    cli
    movw $A(int1), 4                    /* INT 1 (DS 0) */
    movw $0, 6
    sti
    cld

    /* 1. REP MOVSB, CX 3: a trap each round, the last past it */
    movw $A(src), %si
    movw $A(dst), %di
    movw $3, %cx
    TRACE_ON
r1: rep movsb
r1e:
    TRACE_OFF
    REC_CX(0, t_1cx1, 2)
    REC_IP(0, t_1ip1, A(r1))
    REC_CX(1, t_1cx2, 1)
    REC_IP(1, t_1ip2, A(r1))
    REC_CX(2, t_1cx3, 0)
    REC_IP(2, t_1ip3, A(r1e))
    movb A(dst) + 2, %al                /* the bytes moved */
    xorb %ah, %ah
    CHECK(t_moved, 0x0033)

    /* 2. ES: REP MOVSW, CX 2: IP back on the segment prefix */
    movw $A(src), %si
    movw $A(dst), %di
    movw $2, %cx
    TRACE_ON
r2: .byte 0x26, 0xF3, 0xA5              /* ES: REP MOVSW */
r2e:
    TRACE_OFF
    REC_CX(0, t_2cx1, 1)
    REC_IP(0, t_2ip1, A(r2))
    REC_CX(1, t_2cx2, 0)
    REC_IP(1, t_2ip2, A(r2e))

    /* 3. REPE CMPSB, CX 4, the second bytes differ: a trap on the
     * instruction, then one past it when the condition fails */
    movw $A(src), %si
    movw $A(cmp), %di
    movw $4, %cx
    TRACE_ON
r3: repe cmpsb
r3e:
    TRACE_OFF
    REC_CX(0, t_3cx1, 3)
    REC_IP(0, t_3ip1, A(r3))
    REC_CX(1, t_3cx2, 2)
    REC_IP(1, t_3ip2, A(r3e))

    /* 4. REP STOSB, CX 0: no round, one trap past it */
    movw $A(dst), %di
    xorw %cx, %cx
    TRACE_ON
r4: rep stosb
r4e:
    TRACE_OFF
    REC_CX(0, t_4cx1, 0)
    REC_IP(0, t_4ip1, A(r4e))

    movw $A(t_bads), %si
    call print
    movw A(bads), %ax
    call hex16
    call newline
1:  hlt
    jmp 1b

/* INT 1: the trap's CX and IP into the next record (DS 0, as everywhere) */
int1:
    pushw %bp
    pushw %bx
    movw %sp, %bp
    movw A(n), %bx
    cmpw $8, %bx
    jae 1f
    shlw $2, %bx
    movw %cx, A(rec)(%bx)
    pushw %ax
    movw 4(%bp), %ax                    /* the IP pushed */
    movw %ax, A(rec) + 2(%bx)
    popw %ax
    incw A(n)
1:  popw %bx
    popw %bp
    iret

check:
    call print
    call hex16
    pushw %ax
    pushw %bx
    movw $0x0E20, %ax
    movw $7, %bx
    int $0x10
    popw %bx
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

t_title:    .asciz "TF through REP: a trap each round"
t_1cx1:     .asciz "REP MOVSB CX 3, trap 1 CX: "
t_1ip1:     .asciz "  IP (on it): "
t_1cx2:     .asciz "trap 2 CX: "
t_1ip2:     .asciz "  IP (on it): "
t_1cx3:     .asciz "trap 3 CX: "
t_1ip3:     .asciz "  IP (past it): "
t_moved:    .asciz "the third byte moved: "
t_2cx1:     .asciz "ES: REP MOVSW CX 2, trap 1 CX: "
t_2ip1:     .asciz "  IP (the ES:): "
t_2cx2:     .asciz "trap 2 CX: "
t_2ip2:     .asciz "  IP (past it): "
t_3cx1:     .asciz "REPE CMPSB CX 4, trap 1 CX: "
t_3ip1:     .asciz "  IP (on it): "
t_3cx2:     .asciz "unequal, trap 2 CX: "
t_3ip2:     .asciz "  IP (past it): "
t_4cx1:     .asciz "REP STOSB CX 0, CX: "
t_4ip1:     .asciz "  IP (past it): "
t_bads:     .asciz "BADs: "
s_ok:       .asciz " OK"
s_bad:      .asciz " BAD"

    .balign 2
bads:       .word 0
n:          .word 0
rec:        .space 32, 0xEE
src:        .byte 0x11, 0x22, 0x33, 0x44
cmp:        .byte 0x11, 0x99, 0x33, 0x44
dst:        .space 8
