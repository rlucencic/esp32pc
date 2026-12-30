/*
 * IBM PC, platform independent: the PC/XT (an 8088 or 8086) and the PC/AT
 * (an 80286, off the boards a 386 too), with a CGA, Hercules, EGA or VGA
 * card (off the boards the VGA a Video Seven's too), on the x86 core in
 * ../esp32emu. Built in BIOS (bios*.c), or a real BIOS ROM the machine
 * gives (the built-in one's disk and video parts then as option ROMs).
 *
 * The machine gives the memory (pc_config_t.ram: the first megabyte as
 * the PC lays it out, then the extended memory) and the CPU's page table;
 * pc_init() puts the BIOS ROM in and starts it.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "x86.h"

typedef enum { PC_XT, PC_AT } pc_board_t;
typedef enum { PC_CGA, PC_HERCULES, PC_EGA, PC_VGA } pc_video_t;

#define PC_FLOPPIES         2
#define PC_HARD_DISKS       2

#ifndef ESP_PLATFORM
/* Optional ATAPI secondary master. Block size is 2048 bytes. */
bool pc_cd_insert(const char *path);
void pc_cd_eject(void);
const char *pc_cd_path(void);
uint32_t pc_cd_blocks(void);
uint32_t pc_cd_reads(void);
/* The NE2000's cable: a frame for it (destination first, no CRC), from the
 * emulation task: 1 taken (or filtered out, or the card stopped), 0 no room
 * in its ring yet (offer it again later) */
int pc_net_receive(const uint8_t *frame, int len);
bool pc_net_present(void);
void pc_net_counts(uint32_t *sent, uint32_t *received);
#endif

/* The CPU's page table: the XT's 1 MB, the AT's 16 MB */
#define PC_PAGES(board)     ((board) == PC_AT ? X86_PAGES : 256u)
/* ... and with a 32-bit bus (the 386DX, the 486s) as much as its memory
 * past 16 MB needs (sdlpc's 31 and 63 MB) */
#define PC_PAGES_FOR(board, cpu, ext_kb) \
    ((board) == PC_AT && X86_BUS32(cpu) && (1024u + (uint32_t)(ext_kb)) / 4u > X86_PAGES \
         ? (1024u + (uint32_t)(ext_kb)) / 4u : PC_PAGES(board))

/* The memory block the machine gives for ext_kb of extended memory */
#define PC_RAM_BYTES(ext_kb)    ((1024u + (uint32_t)(ext_kb)) * 1024u)

typedef struct {
    pc_board_t board;
    x86_model_t cpu;
    uint32_t cpu_hz;                /* 4772727 for the XT */
    pc_video_t video;
    uint16_t conv_kb;               /* conventional memory: up to 640 */
    uint32_t ext_kb;                /* above 1 MB (the AT) */
    uint8_t *ram;                   /* PC_RAM_BYTES(ext_kb), 4 KB aligned */
    uintptr_t *page_table;          /* PC_PAGES_FOR(board, cpu, ext_kb) entries */
    /* A real BIOS ROM instead of the built-in BIOS (NULL: built in): 8 to
     * 64 KB, at the top of the first megabyte (the AT's also at the top of
     * 16 MB). Its POST finds ours as option ROMs: the hard disks' INT 13h
     * at C8000h, the EGA's and VGA's BIOS at C0000h.
     */
    const uint8_t *bios_rom;
    uint32_t bios_size;
    /* A frame's picture is ready to copy: from the emulation task, so that
     * another calls pc_copy_picture() (NULL: it's copied right away)
     */
    void (*picture_ready)(void);
    /* The presenter looks after every frame through pc_line_key() (the
     * boards): pictures are copied every ~40 ms, a changed one handed over
     * at once after a quiet spell, else ~40 ms after the last, and the
     * blinking (the cursor every 8 frames) follows the frame count as the
     * presenter asks, so it shows on its frame. False: copied for the
     * presenter's next look, which comes every 40 ms or so, with the
     * blinking as copied
     */
    bool line_keys;
    /* Drawing from more than one task (the presenter, a screenshot, the
     * debugger): taken around each line, as the drawing keeps state
     * between lines (NULL: one task draws)
     */
    void (*render_lock)(bool take);
    /* LPT1's printer: a byte printed, from the emulation task; false if it
     * can't take it now (the port is busy till it does). NULL: no LPT1.
     */
    bool (*printer)(uint8_t byte);
    /* The Sound Blaster's / MPU-401's MIDI out: a byte sent (DSP command 38h,
     * UART mode, or MPU-401 at 330h), from the emulation task. NULL: nowhere
     */
    void (*midi)(uint8_t byte);
    /* A coprocessor in its socket: the 8087, the AT's 287 (its errors: the
     * AT's IRQ 13, the XT's NMI)
     */
    bool fpu;
    /* With video PC_VGA: a Video Seven VGA with 1 MB (its extended modes,
     * banks and BIOS functions, VESA's on top; vga.c). Off the boards only,
     * as the 386 is (PC_V7): there a plain VGA
     */
    bool svga;
    /* An NE2000 at I/O 300h, IRQ 3 (the AT, off the boards: ne2000.c): a
     * frame it sends (destination first, no CRC), from the emulation task;
     * the frames for it go in through pc_net_receive(). NULL: no card
     */
    void (*net_send)(const uint8_t *frame, int len);
    uint8_t net_mac[6];             /* its station address (in its PROM) */
    /* An ATAPI CD-ROM drive on the secondary IDE channel from power-on,
     * empty till an image goes in (the AT, off the boards: atapi.c). False:
     * the drive appears when the first image goes in
     */
    bool cdrom;
    /* Sound Blaster 16 (DSP 4.05, 16-bit stereo DMA on ch 5, CT1745 mixer);
     * false keeps SB 2.01 (8-bit mono, used on XT/AT and ESP32 boards)
     */
    bool sb16;
} pc_config_t;

bool pc_init(const pc_config_t *cfg);
/* Cold reset: memory cleared, the BIOS starts again */
void pc_reset(void);
/* One frame of the video card (CGA 59.92 Hz, MDA 49.82 Hz) */
void pc_run_frame(void);
/* The CPU stopped for good (a shutdown with nothing to reset it: the XT) */
bool pc_halted(void);

/* ---- The picture (the presenter's task) ---- */
void pc_screen_size(int *width, int *height);
int pc_screen_hz(void);
uint32_t pc_screen_signature(void);
void pc_render_line_rgb565(int y, uint16_t *dst);
/* A key for line y of the picture the last pc_screen_signature() handed
 * over: the line as drawn, hashed (the presenter's line keys, with
 * pc_config_t.line_keys)
 */
uint32_t pc_line_key(int y);
/* Copy the frame pc_config_t.picture_ready announced (another task) */
void pc_copy_picture(void);

/* ---- Sound (the speaker's task): 16-bit stereo ---- */
#define PC_AUDIO_HZ         44100
void pc_audio_enable(bool on);
int pc_audio_pending(void);
int pc_audio_render(int16_t *dst, int frames);

/* ---- Keyboard (any task): scan code set 1, an extended key 0xE0xx ---- */
void pc_key(uint16_t code, bool down);
/* Type text ('\n' is Enter) on the keyboard, after what's still being
 * typed (1024 characters waiting at most: the rest left out)
 */
void pc_type(const char *text);
/* Whether a key of typed text is still to come */
bool pc_typing(void);
/* The mouse on COM1 (any task): movement in mickeys (right, down), buttons
 * bit 0 left, bit 1 right
 */
void pc_mouse(int dx, int dy, uint8_t buttons);

/* ---- Disks (emulation paused) ---- */
bool pc_floppy_insert(int drive, const char *path);
void pc_floppy_eject(int drive);
const char *pc_floppy_path(int drive);
bool pc_floppy_write_protected(int drive);
/* A formatted blank floppy (FAT12) of 360, 720, 1200 or 1440 KB */
bool pc_floppy_create(const char *path, uint32_t bytes);

/* An image, or a folder: a read-only disk made from its files (folder.c) */
bool pc_hd_insert(int drive, const char *path);
void pc_hd_eject(int drive);
const char *pc_hd_path(int drive);
bool pc_hd_write_protected(int drive);  /* (a read-only file, or a folder) */
uint32_t pc_hd_size(int drive);
/* A blank hard disk: partitioned and formatted (FAT12 up to 16 MB, else
 * FAT16), cylinders of 16 heads x 63 sectors; bytes a multiple of those
 */
bool pc_hd_create(const char *path, uint32_t bytes);

/* A disk's free space and size in bytes as its FAT counts them (the data
 * area; a hard disk's FAT partitions added up), read from the image now:
 * not while pc_run_frame() runs on another task. n: 0-1 floppies, 2-3 hard
 * disks. False when empty, a folder or not FAT.
 */
bool pc_disk_space(int n, uint64_t *free_bytes, uint64_t *size);

/* ---- Status ---- */
typedef struct {
    uint32_t frames;
    uint32_t insns;                 /* the last frame's */
    uint16_t cs, ip;
    int width, height;
    const char *mode;               /* "80 x 25 text", ... */
    int light;                      /* drive used lately (0-1 floppies, 2-3 hard disks), -1 */
    uint32_t reads[PC_FLOPPIES + PC_HARD_DISKS], writes[PC_FLOPPIES + PC_HARD_DISKS];
    uint8_t cylinder[PC_FLOPPIES + PC_HARD_DISKS];
} pc_status_t;

void pc_get_status(pc_status_t *status);

/* The machine's chips for a status page: plain copies of their registers
 * (any task, no side effects; races with the emulation are harmless)
 */
typedef struct {
    bool protected_mode;            /* the 286's MSW bit 0 */
    bool v86, paging;               /* the 386's EFLAGS.VM, CR0.PG */
    bool a20;                       /* the A20 gate open (the AT) */
    uint8_t bios_mode;              /* the BIOS's video mode (0040:0049) */
    uint8_t page, cursor_row, cursor_col;   /* its active page and that page's cursor */
    uint8_t shift_flags;            /* 0040:0017: bit 4 Scroll Lock, 5 Num Lock, 6 Caps Lock, 7 Insert */
    int palette_count;              /* the colours in palette[] (0: monochrome) */
    uint32_t palette[16];           /* 0xRRGGBB: the EGA's and VGA's 16 attributes (mode 13h the
                                       DAC's first 16), the CGA's 16, four or two */
    uint32_t timer_reload;          /* PIT channel 0's count, 1-65536 (IRQ 0 at 1193182 Hz / count) */
    uint32_t speaker_reload;        /* PIT channel 2's */
    uint8_t speaker_mode;           /* channel 2's mode, 0-5 */
    uint8_t port61;                 /* bit 0 channel 2's gate, bit 1 the speaker's data */
    uint16_t irq_masked;            /* the 8259s' masks (the AT's second in bits 8-15) */
    uint16_t adlib_keys;            /* the OPL2's channels keyed on (B0h-B8h bit 5) */
    uint8_t adlib_rhythm;           /* BDh: bit 5 rhythm mode, bits 0-4 its drums */
    bool sb_playing, sb_auto, sb_speaker;
    uint32_t sb_rate;               /* the DSP's samples a second */
    bool sb_high;                   /* high-speed mode */
    uint8_t sb_adpcm;               /* the block's ADPCM: 4, 3 (2.6) or 2 bits; 0 PCM */
    bool sb_record;                 /* a recording (silence) */
    bool sb_waiting;                /* playing, but its DMA channel masked */
    bool sb_uart;                   /* MIDI UART mode */
    uint32_t sb_midi_bytes;         /* MIDI bytes sent since the reset */
    uint16_t com1_divisor;          /* 115200 / divisor baud */
    uint8_t com1_lcr, com1_mcr;     /* line and modem control (DTR bit 0, RTS bit 1) */
} pc_machine_t;
void pc_get_machine(pc_machine_t *m);
/* DOS's free conventional memory and its largest free block (KB), from
 * its memory control blocks, and the program that holds the top of it (its
 * name, "" if none or unnamed); false while there's no DOS (any task: it
 * only reads the PC's memory)
 */
bool pc_dos_memory(uint32_t *free_kb, uint32_t *largest_kb, char holder[9]);
/* The AT's extended memory as its XMS driver (HIMEM) hands it out: free
 * and in use, KB, from the driver's handle table; false without one (or a
 * driver whose table isn't XMS 3.0's). Any task: it only reads memory
 */
bool pc_xms_memory(uint32_t *free_kb, uint32_t *used_kb);
/* Whether the program holding the top of DOS's memory (pc_dos_memory()'s
 * holder) is Windows in Standard Mode: 3.0's DOS extender DOSX, 3.1's
 * KRNL286
 */
bool pc_windows_holder(const char *holder);
/* Windows 3.0's and 3.1's own memory while they run in Standard Mode
 * (holding the rest of DOS's memory): free (and discardable, as the About
 * box counts it) and in all, KB, from KRNL286's global heap; false when
 * Windows isn't running or its heap can't be read just then. Any task
 */
bool pc_windows_memory(uint32_t *free_kb, uint32_t *total_kb);

/* The extended memory the BIOS reports (INT 15h AH=88h, the CMOS), KB: the
 * setting's, less the 64 KB the 286's and 386SX's ROM copy at the top of 16
 * MB covers
 */
uint32_t pc_ext_kb(void);
/* A processor's name ("8088" ... "80486DX2") */
const char *pc_cpu_name(x86_model_t cpu);
/* A bus cycle's CPU clocks: ns nanoseconds at bus_hz, rounded up, at least `least` */
int pc_bus_clocks(uint32_t bus_hz, int ns, int least);
/* Whether OS/2 1.x runs (its kernel's memory arena is there, whether the
 * CPU is in protected mode or in the DOS box's real mode). Any task
 */
bool pc_os2_running(void);
/* OS/2's free physical memory and its largest free block (KB), from that
 * arena; false when OS/2 isn't running or the arena can't be read just then
 * (being changed). Any task
 */
bool pc_os2_memory(uint32_t *free_kb, uint32_t *largest_kb);
/* OS/2's DOS box (its real-mode session, RMSIZE): free memory and largest
 * block as DOS's chain in it counts them (pc_dos_memory()'s way: CHKDSK's
 * figure there, within a KB) and its size, KB; *waiting while its shell
 * hasn't started (the box runs only in front: till the first switch to it,
 * COMMAND.COM holds what it was loaded into). False without one
 * (PROTECTONLY=YES) or while it can't be read. Any task
 */
bool pc_os2_dos_box(uint32_t *free_kb, uint32_t *largest_kb, uint32_t *size_kb, bool *waiting);

/* MPU-401 MIDI in (330h/331h UART mode, desktop builds) */
bool pc_midi_receive(uint8_t byte);
