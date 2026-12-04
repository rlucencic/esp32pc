/* The 386's paging (the AT with PC_CPU=386): a page directory at 20000h,
 * the first 4 MB mapped to themselves, and at 400000h: a page moved to
 * 30000h, one not present, a user read-only one, a supervisor one, one
 * only read. Then the A and D bits, #PF's error codes and CR2 at ring 0
 * and 3 (the 386 lets ring 0 write a read-only page), a PTE changed and
 * CR3 loaded again, and real mode back through PG and PE cleared.
 * Each result line: what ran, the values, OK or BAD.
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

.code32
pm32:
    movw $DATA32, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %ss
    movl $A(stack0_top), %esp

    /* The tables: the directory and PT1 cleared, PT0 to itself */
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
    movl $(0x30000 | 7), PT1            /* 400000h: moved to 30000h */
    movl $0, PT1 + 4                    /* 401000h: not present */
    movl $(0x31000 | 5), PT1 + 8        /* 402000h: user, read-only */
    movl $(0x32000 | 3), PT1 + 12       /* 403000h: the supervisor's */
    movl $(0x33000 | 7), PT1 + 16       /* 404000h: only read */
    movl $0x5555AAAA, 0x34000           /* (for the moved page later) */

    movl $PD, %eax                      /* paging on */
    movl %eax, %cr3
    movl %cr0, %eax
    orl $0x80000000, %eax
    movl %eax, %cr0
    jmp 1f
1:
    movl $0xABCD1234, 0x400000          /* the moved page, its A and D */
    movl 0x30000, %eax
    movl %eax, A(r_map)
    movl PT1, %eax
    andl $0x60, %eax
    movl %eax, A(r_map) + 4

    TRY(t_np) movl 0x401000, %eax       /* not present: #PF(0), CR2 */
    DONE(t_np, r_np)
    movl A(last_cr2), %eax
    movl %eax, A(r_np) + 4

    movl $0x11112222, 0x402000          /* ring 0 writes a read-only page */
    movl 0x31000, %eax
    movl %eax, A(r_ro0)

    movl 0x404000, %eax                 /* read only: A without D */
    movl PT1 + 16, %eax
    andl $0x60, %eax
    movl %eax, A(r_aonly)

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
    TRY(t_r) movl 0x402000, %eax        /* user, read-only: read */
    DONE(t_r, r_r3)
    TRY(t_w) movl %eax, 0x402000        /* and written: #PF(7) */
    DONE(t_w, r_r3 + 4)
    movl A(last_cr2), %eax
    movl %eax, A(r_r3) + 8
    TRY(t_s) movl 0x403000, %eax        /* the supervisor's: #PF(5) */
    DONE(t_s, r_r3 + 12)
    lcall $(GATEB | 3), $0

back0:
    movw $DATA32, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %ss
    movl A(saved_esp0), %esp

    movl $(0x34000 | 7), PT1            /* 400000h moved again: seen after CR3 */
    movl %cr3, %eax
    movl %eax, %cr3
    movl 0x400000, %eax
    movl %eax, A(r_cr3)

    movl %cr0, %eax                     /* paging off, then real mode */
    andl $0x7FFFFFFF, %eax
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
    movl %cr2, %eax
    movl %eax, %ss:A(last_cr2)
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
    CHECK(t_map, r_map, 4, x_map)
    CHECK(t_npl, r_np, 4, x_np)
    CHECK(t_ro0, r_ro0, 2, x_ro0)
    CHECK(t_aonly, r_aonly, 2, x_aonly)
    CHECK(t_r3, r_r3, 8, x_r3)
    CHECK(t_cr3, r_cr3, 2, x_cr3)
    .word 0

t_title:  .asciz "386 paging"
t_map:    .asciz "400000h at 30000h, A D:"
t_npl:    .asciz "not present (14, 0), CR2:"
t_ro0:    .asciz "ring 0 writes read-only:"
t_aonly:  .asciz "read only: A, not D:"
t_r3:     .asciz "ring 3: read, write (7), CR2, sv (5):"
t_cr3:    .asciz "PTE changed, CR3 again:"
t_ok:     .asciz " OK"
t_bad:    .asciz " BAD"

x_map:    .word 0x1234, 0xABCD, 0x0060, 0
x_np:     .word 14, 0, 0x1000, 0x0040
x_ro0:    .word 0x2222, 0x1111
x_aonly:  .word 0x0020, 0
x_r3:     .word 0xFFFF, 0xFFFF, 14, 7, 0x2000, 0x0040, 14, 5
x_cr3:    .word 0xAAAA, 0x5555

r_map:    .word 0, 0, 0, 0
r_np:     .word 0, 0, 0, 0
r_ro0:    .word 0, 0
r_aonly:  .word 0, 0
r_r3:     .word 0, 0, 0, 0, 0, 0, 0, 0
r_cr3:    .word 0, 0
skip:     .word 0
last_vec: .word 0
last_err: .word 0
last_cr2: .long 0
saved_sp: .word 0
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

    .fill 256, 1, 0
stack3_top:
    .fill 512, 1, 0
stack0_top:
