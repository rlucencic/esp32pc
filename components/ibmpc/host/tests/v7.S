/* The Video Seven VGA (PC_VIDEO=v7, PC_CPU=386), a key between each part:
 *   1. mode 3: INT 10h 6F00h ('V7') and 6F07h (1 MB of DRAM, revision 70h),
 *      SR6 (1 with EAh written, 0 with AEh), SR8Eh, CR1Fh (CR0Ch XOR EAh),
 *      SRA0h (a latch), VESA 4F00h (its signature, 1.2, 16 x 64 KB) and
 *      4F01h for 101h (640 x 480 x 256: 640 bytes a line)
 *   2. mode 67h (6F05h): eight 64 KB banks filled through SRF9h, the misc
 *      register's bit 5 and SRF6h (bands 20h, 24h ... 3Ch, 102.4 lines
 *      each); bank 5's byte 10h, INT 10h's pixel (10, 450) in bank 4; the
 *      first pixel read with the read bank 1 and the write bank 0 (bank
 *      4's 30h), written (77h), read back with both 0
 *   3. VESA 105h (1024 x 768 x 256): twelve windows through 4F05h, each
 *      line 256 colours from left to right (4 pixels each), INT 10h's
 *      diagonal in white
 *   4. mode 62h (800 x 600 x 16): sixteen bands in write mode 2
 *   5. VESA 104h (1024 x 768 x 16, 96 KB a plane): sixteen bands of 64
 *      pixels in write mode 2, lines 512-767 through window 1
 *   6. mode 41h (132 x 25 text): the values parts 2-5 kept, each with what
 *      it should be, OK or BAD
 *   7. mode 3: the BADs counted
 */
#include "boot.h"

#define CHECK(label, want)  movw $A(label), %si; movw $(want), %bx; call check
#define CHECKW(label, at, want)  movw A(at), %ax; CHECK(label, want)

main:
    movw $0x0003, %ax
    int $0x10
    movw $A(t_title), %si
    call print
    call newline

    /* ---- 1: the BIOS's answers and the registers ---- */
    xorw %bx, %bx
    movw $0x6F00, %ax
    int $0x10
    movw %bx, %ax
    CHECK(t_inq, 0x5637)
    movw $0xFFFF, %cx
    movw $0x6F07, %ax
    int $0x10
    pushw %bx
    pushw %cx
    CHECK(t_mem, 0x046F)
    popw %cx
    popw %ax
    pushw %cx
    CHECK(t_rev, 0x7070)
    popw %ax
    CHECK(t_cx, 0x0000)

    movw $0x3C4, %dx
    movw $0xEA06, %ax
    outw %ax, %dx
    movb $0x06, %al
    outb %al, %dx
    incw %dx
    inb %dx, %al
    decw %dx
    xorb %ah, %ah
    CHECK(t_sr6on, 0x0001)
    movw $0x3C4, %dx
    movb $0x8E, %al
    outb %al, %dx
    incw %dx
    inb %dx, %al
    decw %dx
    xorb %ah, %ah
    CHECK(t_sr8e, 0x0070)
    movw $0x3C4, %dx
    movw $0x5AA0, %ax                   /* latch 0 */
    outw %ax, %dx
    movb $0xA0, %al
    outb %al, %dx
    incw %dx
    inb %dx, %al
    xorb %ah, %ah
    CHECK(t_latch, 0x005A)
    movw $0x3C4, %dx
    movw $0xAE06, %ax
    outw %ax, %dx
    movb $0x06, %al
    outb %al, %dx
    incw %dx
    inb %dx, %al
    xorb %ah, %ah
    CHECK(t_sr6off, 0x0000)

    movw $0x3D4, %dx
    movw $0x120C, %ax                   /* CR0Ch 12h: CR1Fh F8h */
    outw %ax, %dx
    movb $0x1F, %al
    outb %al, %dx
    incw %dx
    inb %dx, %al
    xorb %ah, %ah
    pushw %ax
    movw $0x3D4, %dx
    movw $0x000C, %ax
    outw %ax, %dx
    popw %ax
    CHECK(t_cr1f, 0x00F8)

    movw $A(buf), %di                   /* VESA */
    movw $0x4F00, %ax
    int $0x10
    CHECK(t_vbe, 0x004F)
    CHECKW(t_sig, buf, 0x4556)
    CHECKW(t_ver, buf + 4, 0x0102)
    CHECKW(t_vmem, buf + 18, 0x0010)
    movw $A(buf), %di
    movw $0x0101, %cx
    movw $0x4F01, %ax
    int $0x10
    CHECK(t_vbe1, 0x004F)
    CHECKW(t_pitch, buf + 16, 640)
    CHECKW(t_yres, buf + 20, 480)
    movb A(buf) + 25, %al
    xorb %ah, %ah
    CHECK(t_bpp, 8)
    call waitkey

    /* ---- 2: mode 67h, banks ---- */
    movw $0x6F05, %ax
    movb $0x67, %bl
    int $0x10
    movw $0x6F04, %ax
    int $0x10
    xorb %ah, %ah
    movw %ax, A(r_mode)
    movw %bx, A(r_w)
    movw %cx, A(r_h)
    movw $0x3C4, %dx
    movw $0xEA06, %ax
    outw %ax, %dx
    movw $0xA000, %ax
    movw %ax, %es
    cld
    xorb %bl, %bl                       /* banks 0-7: colours 20h + 4n */
1:  movb %bl, %al
    call setbank
    movb %bl, %al
    shlb $2, %al
    addb $0x20, %al
    movb %al, %ah
    xorw %di, %di
    movw $0x8000, %cx
    rep stosw
    incb %bl
    cmpb $8, %bl
    jb 1b
    movb $5, %al                        /* bank 5: 34h */
    call setbank
    movb %es:0x10, %al
    xorb %ah, %ah
    movw %ax, A(r_b5)
    movw $0x0D00, %ax                   /* INT 10h's read: (10, 450) in bank 4 */
    xorb %bh, %bh
    movw $10, %cx
    movw $450, %dx
    int $0x10
    xorb %ah, %ah
    movw %ax, A(r_px)
    xorb %al, %al                       /* the read bank 1 (30h), the write bank 0 */
    call setbank
    movw $0x3C4, %dx
    movw $0xC4F6, %ax                   /* (bits 6-7 as the mode has them) */
    outw %ax, %dx
    movb %es:0, %al
    xorb %ah, %ah
    movw %ax, A(r_split)
    movb $0x77, %es:0
    movw $0xC0F6, %ax                   /* both 0 */
    outw %ax, %dx
    movb %es:0, %al
    xorb %ah, %ah
    movw %ax, A(r_back)
    call waitkey

    /* ---- 3: VESA 105h ---- */
    movw $0x4F02, %ax
    movw $0x0105, %bx
    int $0x10
    movw %ax, A(r_set)
    xorw %si, %si                       /* windows 0-11 */
1:  movw $0x4F05, %ax
    xorw %bx, %bx
    movw %si, %dx
    int $0x10
    movw $0xA000, %ax
    movw %ax, %es
    xorw %di, %di
2:  movw %di, %ax
    shrw $2, %ax
    stosb
    orw %di, %di
    jnz 2b
    incw %si
    cmpw $12, %si
    jb 1b
    xorw %cx, %cx                       /* the diagonal */
1:  movw %cx, %dx
    movw $0x0C0F, %ax
    xorb %bh, %bh
    int $0x10
    incw %cx
    cmpw $768, %cx
    jb 1b
    movw $0x4F03, %ax
    int $0x10
    movw %bx, A(r_cur)
    movw $0x4F05, %ax
    movw $0x0100, %bx
    int $0x10
    movw %dx, A(r_win)
    movw $0x0D00, %ax                   /* (512, 700): 80h */
    xorb %bh, %bh
    movw $512, %cx
    movw $700, %dx
    int $0x10
    xorb %ah, %ah
    movw %ax, A(r_grad)
    call waitkey

    /* ---- 4: mode 62h ---- */
    movw $0x6F05, %ax
    movb $0x62, %bl
    int $0x10
    movw $0x6F04, %ax
    int $0x10
    movw %bx, A(r_w2)
    movw %cx, A(r_h2)
    movw $0x3CE, %dx
    movw $0x0205, %ax                   /* write mode 2 */
    outw %ax, %dx
    movw $0xA000, %ax
    movw %ax, %es
    xorw %di, %di
    movw $600, %bx
1:  xorw %si, %si
2:  movw %si, %ax
    movb $7, %cl
    divb %cl                            /* the band: 7 bytes (56 pixels) each */
    movb %es:(%di), %ah                 /* the latches */
    stosb
    incw %si
    cmpw $100, %si
    jb 2b
    decw %bx
    jnz 1b
    movw $0x3CE, %dx
    movw $0x0005, %ax
    outw %ax, %dx
    call waitkey

    /* ---- 5: VESA 104h ---- */
    movw $0x4F02, %ax
    movw $0x0104, %bx
    int $0x10
    movw %ax, A(r_set4)
    movw $0x3CE, %dx
    movw $0x0205, %ax                   /* write mode 2 */
    outw %ax, %dx
    movw $0xA000, %ax
    movw %ax, %es
    xorw %di, %di
    xorw %bp, %bp                       /* the lines */
1:  cmpw $512, %bp                      /* line 512: window 1 */
    jne 2f
    pushw %bx
    movw $0x4F05, %ax
    xorw %bx, %bx
    movw $1, %dx
    int $0x10
    popw %bx
    xorw %di, %di
2:  xorw %si, %si
3:  movw %si, %ax
    shrw $3, %ax                        /* the band: 8 bytes (64 pixels) each */
    movb %es:(%di), %ah                 /* the latches */
    stosb
    incw %si
    cmpw $128, %si
    jb 3b
    incw %bp
    cmpw $768, %bp
    jb 1b
    movw $0x3CE, %dx
    movw $0x0005, %ax
    outw %ax, %dx
    movw $0x0D00, %ax                   /* (520, 700): band 8 */
    xorb %bh, %bh
    movw $520, %cx
    movw $700, %dx
    int $0x10
    xorb %ah, %ah
    movw %ax, A(r_band)
    movw $0x6F04, %ax
    int $0x10
    movw %bx, A(r_w4)
    movw %cx, A(r_h4)
    call waitkey

    /* ---- 6: mode 41h, the kept values ---- */
    movw $0x6F05, %ax
    movb $0x41, %bl
    int $0x10
    movw $A(t_t41), %si
    call print
    call newline
    CHECKW(t_mode, r_mode, 0x0067)
    CHECKW(t_w, r_w, 640)
    CHECKW(t_h, r_h, 480)
    CHECKW(t_b5, r_b5, 0x0034)
    CHECKW(t_px, r_px, 0x0030)
    CHECKW(t_split, r_split, 0x0030)
    CHECKW(t_back, r_back, 0x0077)
    CHECKW(t_set, r_set, 0x004F)
    CHECKW(t_cur, r_cur, 0x0105)
    CHECKW(t_win, r_win, 11)
    CHECKW(t_grad, r_grad, 0x0080)
    CHECKW(t_w2, r_w2, 800)
    CHECKW(t_h2, r_h2, 600)
    CHECKW(t_set4, r_set4, 0x004F)
    CHECKW(t_band, r_band, 0x0008)
    CHECKW(t_w4, r_w4, 1024)
    CHECKW(t_h4, r_h4, 768)
    movw $0x6F04, %ax
    int $0x10
    pushw %bx
    xorb %ah, %ah
    CHECK(t_mode41, 0x0041)
    popw %ax
    CHECK(t_cols, 132)
    call waitkey

    /* ---- 7: mode 3 ---- */
    movw $0x0003, %ax
    int $0x10
    movw $A(t_bads), %si
    call print
    movw A(bads), %ax
    call hex16
    call newline
3:  hlt
    jmp 3b

/* AL: a 64 KB bank of the 256-colour modes (SRF9h bit 0, the misc
 * register's bit 5, SRF6h's read and write banks), the extensions on
 */
setbank:
    pushw %ax
    pushw %bx
    pushw %dx
    movb %al, %bl
    movw $0x3C4, %dx
    movb $0xF9, %al
    outb %al, %dx
    incw %dx
    movb %bl, %al
    andb $1, %al
    outb %al, %dx
    movw $0x3CC, %dx
    inb %dx, %al
    andb $0xDF, %al
    testb $2, %bl
    jz 1f
    orb $0x20, %al
1:  movw $0x3C2, %dx
    outb %al, %dx
    movw $0x3C4, %dx
    movb $0xF6, %al
    outb %al, %dx
    incw %dx
    inb %dx, %al
    andb $0xF0, %al
    movb %bl, %ah
    shrb $2, %ah
    andb $3, %ah
    orb %ah, %al
    shlb $2, %ah
    orb %ah, %al
    outb %al, %dx
    popw %dx
    popw %bx
    popw %ax
    ret

/* SI: the label, AX: the value, BX: what it should be */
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

waitkey:
    xorb %ah, %ah
    int $0x16
    ret

t_title:    .asciz "Video Seven VGA"
t_inq:      .asciz "6F00h BX: "
t_mem:      .asciz "6F07h AX: "
t_rev:      .asciz "6F07h BX: "
t_cx:       .asciz "6F07h CX: "
t_sr6on:    .asciz "SR6 after EAh: "
t_sr8e:     .asciz "SR8Eh: "
t_latch:    .asciz "SRA0h: "
t_sr6off:   .asciz "SR6 after AEh: "
t_cr1f:     .asciz "CR1Fh (CR0Ch 12h): "
t_vbe:      .asciz "4F00h AX: "
t_sig:      .asciz "its 'VE': "
t_ver:      .asciz "its version: "
t_vmem:     .asciz "its 64 KB blocks: "
t_vbe1:     .asciz "4F01h 101h AX: "
t_pitch:    .asciz "its bytes a line: "
t_yres:     .asciz "its lines: "
t_bpp:      .asciz "its bits a pixel: "
t_t41:      .asciz "Mode 41h, 132 x 25: what modes 67h, 105h, 62h and 104h gave"
t_mode:     .asciz "67h: 6F04h AL: "
t_w:        .asciz "BX: "
t_h:        .asciz "CX: "
t_b5:       .asciz "bank 5 at 10h: "
t_px:       .asciz "INT 10h (10, 450): "
t_split:    .asciz "read bank 1, write bank 0: "
t_back:     .asciz "written 77h, read bank 0: "
t_set:      .asciz "4F02h 105h AX: "
t_cur:      .asciz "4F03h BX: "
t_win:      .asciz "4F05h window: "
t_grad:     .asciz "INT 10h (512, 700): "
t_w2:       .asciz "62h: 6F04h BX: "
t_h2:       .asciz "CX: "
t_set4:     .asciz "4F02h 104h AX: "
t_band:     .asciz "INT 10h (520, 700): "
t_w4:       .asciz "65h: 6F04h BX: "
t_h4:       .asciz "CX: "
t_mode41:   .asciz "41h: 6F04h AL: "
t_cols:     .asciz "BX: "
t_bads:     .asciz "BADs: "
s_ok:       .asciz " OK"
s_bad:      .asciz " BAD"

    .balign 2
bads:       .word 0
r_mode:     .word 0
r_w:        .word 0
r_h:        .word 0
r_b5:       .word 0
r_px:       .word 0
r_split:    .word 0
r_back:     .word 0
r_set:      .word 0
r_cur:      .word 0
r_win:      .word 0
r_grad:     .word 0
r_w2:       .word 0
r_h2:       .word 0
r_set4:     .word 0
r_band:     .word 0
r_w4:       .word 0
r_h4:       .word 0
buf:        .space 256
