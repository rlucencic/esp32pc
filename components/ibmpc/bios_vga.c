/*
 * The BIOS's INT 10h for the EGA and VGA, and their video ROM
 *
 * The video ROM at C0000 (made at each reset): the option ROM's header,
 * "IBM" where programs look for it (C000:001E), the fonts (8x8, 8x14, the
 * VGA's 8x16), the video parameter table in the cards' 64-byte format (the
 * VGA's 29 entries, the EGA's first 23) that 40:A8's save pointer table
 * points to. Setting a mode programs the card from that table, as the
 * cards' BIOSes do (so programs that read it see the BIOS's own values),
 * loads the DAC (the VGA), clears the memory, and puts the text font into
 * plane 2.
 *
 * Text goes into planes 0 and 1, graphics characters are drawn from the
 * font INT 43h points to; the planar modes (0Dh-12h), the VGA's mode 13h
 * and the CGA's modes 4-6 (through the card's own logic) each their way.
 * The EGA's and VGA's own functions: the palette and the DAC (AH=10h), the
 * character generator (11h), alternate select (12h: the card's
 * information, the text modes' scan lines), the display combination
 * (1Ah), the state (1Bh), save and restore (1Ch).
 *
 * Called in V86 mode, its port accesses are replayed by real IN and OUT
 * instructions too, for a V86 monitor to trap (bios_vga_begin()).
 */
#include "pc_internal.h"
#include "video.h"

#define ROM         0xC0000
#define ROM_INT10   0x0100          /* INT 10h's entry (with a real BIOS) */
#define ROM_V7_ID   0x0086          /* the Video Seven BIOS's board word (VRAM II: 0208h) */
#define ROM_PARAMS  0x0400          /* the video parameter table: 29 entries of 64 bytes */
#define ROM_SAVE    0x0200          /* the save pointer table */
#define ROM_STATIC  0x0240          /* AH=1Bh's static functionality table */
#define ROM_VESA_OEM    0x0C00      /* the Video Seven's VESA: its OEM string, */
#define ROM_VESA_MODES  0x0C40      /* its modes (to FFFFh), */
#define ROM_VESA_WIN    0x0C60      /* the window function (4F05h by INT 10h) */
#define ROM_FONT8   0x1000
#define ROM_FONT14  0x1800
#define ROM_FONT16  0x2600
#define ROM_ALT     0x3600          /* the 9-dot alternates: none (0) */
#define ROM_LOG_N   0x3FFE          /* the port log's entries (bios_vga_begin()) */
#define ROM_LOG     0x4000          /* the log: 8-byte entries (bios_vga_stub()) */
#define ROM_SUM     0x7FFF          /* the checksum */
#define LOG_MAX     ((ROM_SUM - ROM_LOG) / 8)

uint8_t *vga_planes(void);
void vga_set_dac(int i, uint8_t red, uint8_t green, uint8_t blue);
const vga_regs_t *vga_regs(void);
size_t vga_state_size(void);
void vga_state_get(void *to);
void vga_state_put(const void *from);

static bool is_vga(void)
{
    return pc.cfg.video == PC_VGA;
}

/* ---- The video parameter table ---- */

typedef struct {
    uint8_t entry;
    uint8_t cols, rows1, height;
    uint16_t page;
    uint8_t seq[4], misc;
    uint8_t crtc[25];
    uint8_t attr[20];
    uint8_t gc[9];
} params_t;

#define TEXT_ATTR   { 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x14, 0x07, 0x38, 0x39, 0x3A, 0x3B, 0x3C, 0x3D, 0x3E, 0x3F }
#define GC_TEXT     { 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x0E, 0x00, 0xFF }
#define GC_PLANAR   { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x05, 0x0F, 0xFF }
#define ATTR16_200  { 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, \
                      0x01, 0x00, 0x0F, 0x00 }
#define ATTR16      { 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x14, 0x07, 0x38, 0x39, 0x3A, 0x3B, 0x3C, 0x3D, 0x3E, 0x3F, \
                      0x01, 0x00, 0x0F, 0x00 }
#define ATTR_CGA4   { 0x00, 0x13, 0x15, 0x17, 0x02, 0x04, 0x06, 0x07, 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, \
                      0x01, 0x00, 0x03, 0x00 }
#define ATTR_CGA2   { 0x00, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, 0x17, \
                      0x01, 0x00, 0x01, 0x00 }

static const params_t s_vga_params[] = {
    { 0x00, 40, 24, 8, 0x0800, { 0x09, 0x03, 0x00, 0x02 }, 0x63,
      { 0x2D, 0x27, 0x28, 0x90, 0x2B, 0xA0, 0xBF, 0x1F, 0x00, 0xC7, 0x06, 0x07, 0x00, 0x00, 0x00, 0x00,
        0x9C, 0x8E, 0x8F, 0x14, 0x1F, 0x96, 0xB9, 0xA3, 0xFF },
      { 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17,
        0x0C, 0x00, 0x0F, 0x08 }, GC_TEXT },
    { 0x02, 80, 24, 8, 0x1000, { 0x01, 0x03, 0x00, 0x02 }, 0x63,
      { 0x5F, 0x4F, 0x50, 0x82, 0x55, 0x81, 0xBF, 0x1F, 0x00, 0xC7, 0x06, 0x07, 0x00, 0x00, 0x00, 0x00,
        0x9C, 0x8E, 0x8F, 0x28, 0x1F, 0x96, 0xB9, 0xA3, 0xFF },
      { 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17,
        0x0C, 0x00, 0x0F, 0x08 }, GC_TEXT },
    { 0x04, 40, 24, 8, 0x4000, { 0x09, 0x03, 0x00, 0x02 }, 0x63,
      { 0x2D, 0x27, 0x28, 0x90, 0x2B, 0x80, 0xBF, 0x1F, 0x00, 0xC1, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x9C, 0x8E, 0x8F, 0x14, 0x00, 0x96, 0xB9, 0xA2, 0xFF },
      ATTR_CGA4, { 0x00, 0x00, 0x00, 0x00, 0x00, 0x30, 0x0F, 0x00, 0xFF } },
    { 0x06, 80, 24, 8, 0x4000, { 0x01, 0x01, 0x00, 0x06 }, 0x63,
      { 0x5F, 0x4F, 0x50, 0x82, 0x54, 0x80, 0xBF, 0x1F, 0x00, 0xC1, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x9C, 0x8E, 0x8F, 0x28, 0x00, 0x96, 0xB9, 0xC2, 0xFF },
      ATTR_CGA2, { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0D, 0x00, 0xFF } },
    { 0x0D, 40, 24, 8, 0x2000, { 0x09, 0x0F, 0x00, 0x06 }, 0x63,
      { 0x2D, 0x27, 0x28, 0x90, 0x2B, 0x80, 0xBF, 0x1F, 0x00, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x9C, 0x8E, 0x8F, 0x14, 0x00, 0x96, 0xB9, 0xE3, 0xFF },
      ATTR16_200, GC_PLANAR },
    { 0x0E, 80, 24, 8, 0x4000, { 0x01, 0x0F, 0x00, 0x06 }, 0x63,
      { 0x5F, 0x4F, 0x50, 0x82, 0x54, 0x80, 0xBF, 0x1F, 0x00, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x9C, 0x8E, 0x8F, 0x28, 0x00, 0x96, 0xB9, 0xE3, 0xFF },
      ATTR16_200, GC_PLANAR },
    { 0x12, 80, 24, 14, 0x8000, { 0x01, 0x0F, 0x00, 0x06 }, 0xA3,
      { 0x5F, 0x4F, 0x50, 0x82, 0x54, 0x80, 0xBF, 0x1F, 0x00, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x83, 0x85, 0x5D, 0x28, 0x0F, 0x63, 0xBA, 0xE3, 0xFF },
      ATTR16, GC_PLANAR },
    { 0x13, 40, 24, 14, 0x0800, { 0x09, 0x03, 0x00, 0x02 }, 0xA3,
      { 0x2D, 0x27, 0x28, 0x90, 0x2B, 0xA0, 0xBF, 0x1F, 0x00, 0x4D, 0x0B, 0x0C, 0x00, 0x00, 0x00, 0x00,
        0x83, 0x85, 0x5D, 0x14, 0x1F, 0x63, 0xBA, 0xA3, 0xFF },
      { 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x14, 0x07, 0x38, 0x39, 0x3A, 0x3B, 0x3C, 0x3D, 0x3E, 0x3F,
        0x08, 0x00, 0x0F, 0x00 }, GC_TEXT },
    { 0x15, 80, 24, 14, 0x1000, { 0x01, 0x03, 0x00, 0x02 }, 0xA3,
      { 0x5F, 0x4F, 0x50, 0x82, 0x55, 0x81, 0xBF, 0x1F, 0x00, 0x4D, 0x0B, 0x0C, 0x00, 0x00, 0x00, 0x00,
        0x83, 0x85, 0x5D, 0x28, 0x1F, 0x63, 0xBA, 0xA3, 0xFF },
      { 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x14, 0x07, 0x38, 0x39, 0x3A, 0x3B, 0x3C, 0x3D, 0x3E, 0x3F,
        0x08, 0x00, 0x0F, 0x00 }, GC_TEXT },
    { 0x17, 40, 24, 16, 0x0800, { 0x08, 0x03, 0x00, 0x02 }, 0x67,
      { 0x2D, 0x27, 0x28, 0x90, 0x2B, 0xA0, 0xBF, 0x1F, 0x00, 0x4F, 0x0D, 0x0E, 0x00, 0x00, 0x00, 0x00,
        0x9C, 0x8E, 0x8F, 0x14, 0x1F, 0x96, 0xB9, 0xA3, 0xFF },
      { 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x14, 0x07, 0x38, 0x39, 0x3A, 0x3B, 0x3C, 0x3D, 0x3E, 0x3F,
        0x0C, 0x00, 0x0F, 0x08 }, GC_TEXT },
    { 0x18, 80, 24, 16, 0x1000, { 0x00, 0x03, 0x00, 0x02 }, 0x67,
      { 0x5F, 0x4F, 0x50, 0x82, 0x55, 0x81, 0xBF, 0x1F, 0x00, 0x4F, 0x0D, 0x0E, 0x00, 0x00, 0x00, 0x00,
        0x9C, 0x8E, 0x8F, 0x28, 0x1F, 0x96, 0xB9, 0xA3, 0xFF },
      { 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x14, 0x07, 0x38, 0x39, 0x3A, 0x3B, 0x3C, 0x3D, 0x3E, 0x3F,
        0x0C, 0x00, 0x0F, 0x08 }, GC_TEXT },
    { 0x19, 80, 24, 16, 0x1000, { 0x00, 0x03, 0x00, 0x02 }, 0x66,
      { 0x5F, 0x4F, 0x50, 0x82, 0x55, 0x81, 0xBF, 0x1F, 0x00, 0x4F, 0x0D, 0x0E, 0x00, 0x00, 0x00, 0x00,
        0x9C, 0x8E, 0x8F, 0x28, 0x0F, 0x96, 0xB9, 0xA3, 0xFF },
      { 0x00, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x10, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18,
        0x0E, 0x00, 0x0F, 0x08 }, { 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x0A, 0x00, 0xFF } },
    { 0x1A, 80, 29, 16, 0xA000, { 0x01, 0x0F, 0x00, 0x06 }, 0xE3,
      { 0x5F, 0x4F, 0x50, 0x82, 0x54, 0x80, 0x0B, 0x3E, 0x00, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0xEA, 0x8C, 0xDF, 0x28, 0x00, 0xE7, 0x04, 0xC3, 0xFF },
      { 0x00, 0x3F, 0x00, 0x3F, 0x00, 0x3F, 0x00, 0x3F, 0x00, 0x3F, 0x00, 0x3F, 0x00, 0x3F, 0x00, 0x3F,
        0x01, 0x00, 0x0F, 0x00 }, GC_PLANAR },
    { 0x1B, 80, 29, 16, 0xA000, { 0x01, 0x0F, 0x00, 0x06 }, 0xE3,
      { 0x5F, 0x4F, 0x50, 0x82, 0x54, 0x80, 0x0B, 0x3E, 0x00, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0xEA, 0x8C, 0xDF, 0x28, 0x00, 0xE7, 0x04, 0xE3, 0xFF },
      ATTR16, GC_PLANAR },
    { 0x1C, 40, 24, 8, 0x0000, { 0x01, 0x0F, 0x00, 0x0E }, 0x63,
      { 0x5F, 0x4F, 0x50, 0x82, 0x54, 0x80, 0xBF, 0x1F, 0x00, 0x41, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x9C, 0x8E, 0x8F, 0x28, 0x40, 0x96, 0xB9, 0xA3, 0xFF },
      { 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F,
        0x41, 0x00, 0x0F, 0x00 }, { 0x00, 0x00, 0x00, 0x00, 0x00, 0x40, 0x05, 0x0F, 0xFF } },
};

/* The EGA with the Enhanced Color Display: 350-line text */
static const params_t s_ega_params[] = {
    { 0x04, 40, 24, 8, 0x4000, { 0x0B, 0x03, 0x00, 0x02 }, 0x23,
      { 0x37, 0x27, 0x2D, 0x37, 0x30, 0x14, 0x04, 0x11, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0xE1, 0x24, 0xC7, 0x14, 0x00, 0xE0, 0xF0, 0xA2, 0xFF },
      ATTR_CGA4, { 0x00, 0x00, 0x00, 0x00, 0x00, 0x30, 0x0F, 0x00, 0xFF } },
    { 0x06, 80, 24, 8, 0x4000, { 0x01, 0x01, 0x00, 0x06 }, 0x23,
      { 0x70, 0x4F, 0x59, 0x2D, 0x5E, 0x06, 0x04, 0x11, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0xE0, 0x23, 0xC7, 0x28, 0x00, 0xDF, 0xEF, 0xC2, 0xFF },
      ATTR_CGA2, { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0D, 0x00, 0xFF } },
    { 0x0D, 40, 24, 8, 0x2000, { 0x0B, 0x0F, 0x00, 0x06 }, 0x23,
      { 0x37, 0x27, 0x2D, 0x37, 0x31, 0x15, 0x04, 0x11, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0xE1, 0x24, 0xC7, 0x14, 0x00, 0xE0, 0xF0, 0xE3, 0xFF },
      ATTR16_200, GC_PLANAR },
    { 0x0E, 80, 24, 8, 0x4000, { 0x01, 0x0F, 0x00, 0x06 }, 0x23,
      { 0x70, 0x4F, 0x59, 0x2D, 0x5E, 0x06, 0x04, 0x11, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0xE0, 0x23, 0xC7, 0x28, 0x00, 0xDF, 0xEF, 0xE3, 0xFF },
      ATTR16_200, GC_PLANAR },
    { 0x12, 80, 24, 14, 0x8000, { 0x01, 0x0F, 0x00, 0x06 }, 0xA7,
      { 0x5B, 0x4F, 0x53, 0x37, 0x52, 0x00, 0x6C, 0x1F, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x5E, 0x2B, 0x5D, 0x28, 0x0F, 0x5F, 0x0A, 0xE3, 0xFF },
      ATTR16, GC_PLANAR },
    { 0x13, 40, 24, 14, 0x0800, { 0x0B, 0x03, 0x00, 0x03 }, 0xA7,
      { 0x2D, 0x27, 0x2B, 0x2D, 0x28, 0x6D, 0x6C, 0x1F, 0x00, 0x0D, 0x0B, 0x0C, 0x00, 0x00, 0x00, 0x00,
        0x5E, 0x2B, 0x5D, 0x14, 0x0F, 0x5E, 0x0A, 0xA3, 0xFF },
      { 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x14, 0x07, 0x38, 0x39, 0x3A, 0x3B, 0x3C, 0x3D, 0x3E, 0x3F,
        0x08, 0x00, 0x0F, 0x00 }, GC_TEXT },
    { 0x15, 80, 24, 14, 0x1000, { 0x01, 0x03, 0x00, 0x03 }, 0xA7,
      { 0x5B, 0x4F, 0x53, 0x37, 0x51, 0x5B, 0x6C, 0x1F, 0x00, 0x0D, 0x0B, 0x0C, 0x00, 0x00, 0x00, 0x00,
        0x5E, 0x2B, 0x5D, 0x28, 0x0F, 0x5E, 0x0A, 0xA3, 0xFF },
      { 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x14, 0x07, 0x38, 0x39, 0x3A, 0x3B, 0x3C, 0x3D, 0x3E, 0x3F,
        0x08, 0x00, 0x0F, 0x00 }, GC_TEXT },
};

#define COUNT(a)    ((int)(sizeof(a) / sizeof((a)[0])))

#if PC_V7
/* ---- The Video Seven's modes ----
 *
 * Its extended text (40h-45h) and graphics modes (60h-62h and 65h in 16
 * colours, planar; 66h-6Ah in 256, its extended chain-4 addressing: linear
 * memory through 64 KB pages), as its Technical Reference Manual lists them
 * (63h and 64h, 1024 x 768 in 2 and 4 colours, left out; 6Ah its later
 * chips'), the extension registers as its tables set them. The CRTC's
 * values are worked out from each mode's timing (VESA's where it has one:
 * the manual's tables as scanned weren't readable enough), 1024 x 768 x 256
 * inside the VGA's 8-bit horizontal registers (260 character clocks: a
 * short blank) at the card's 100 MHz. The clocks: vga.c's (the misc
 * register's bits 2-3, SRA4h bit 4, SRF8h bit 0). The 256-colour modes'
 * misc register has bit 5 clear: there it is the page (A000:0 the first).
 */
typedef struct {
    params_t p;                     /* p.entry: the mode */
    uint8_t a4, f8, fc, f6, ff;     /* the clock's extra bits, compatibility control, banks, interface */
} v7_params_t;

#define ATTR_TEXT8  { 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x14, 0x07, 0x38, 0x39, 0x3A, 0x3B, 0x3C, 0x3D, 0x3E, 0x3F, \
                      0x0C, 0x00, 0x0F, 0x00 }
#define ATTR256     { 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, \
                      0x41, 0x00, 0x0F, 0x00 }
#define GC_256      { 0x00, 0x00, 0x00, 0x00, 0x00, 0x40, 0x05, 0x0F, 0xFF }
#define SEQ_TEXT8   { 0x01, 0x03, 0x00, 0x02 }
#define SEQ_PLANAR  { 0x01, 0x0F, 0x00, 0x06 }
#define SEQ_256     { 0x01, 0x0F, 0x00, 0x0E }

static const v7_params_t s_v7_params[] = {
    /* 40h 80 x 43 text, 8 x 8, 350 lines, 25.175 MHz */
    { { 0x40, 80, 42, 8, 0x1B00, SEQ_TEXT8, 0xA3,
        { 0x5F, 0x4F, 0x50, 0x83, 0x55, 0x81, 0xBF, 0x1F, 0x00, 0x47, 0x06, 0x07, 0x00, 0x00, 0x00, 0x00,
          0x83, 0x85, 0x5D, 0x28, 0x1F, 0x5E, 0xC0, 0xA3, 0xFF }, ATTR_TEXT8, GC_TEXT },
      0x00, 0x00, 0x00, 0x00, 0x00 },
    /* 41h 132 x 25 text, 8 x 14, 350 lines, 40 MHz */
    { { 0x41, 132, 24, 14, 0x1A00, SEQ_TEXT8, 0xAF,
        { 0x9B, 0x83, 0x84, 0x9F, 0x8A, 0x16, 0xBF, 0x1F, 0x00, 0x4D, 0x0C, 0x0D, 0x00, 0x00, 0x00, 0x00,
          0x83, 0x85, 0x5D, 0x42, 0x1F, 0x5E, 0xC0, 0xA3, 0xFF }, ATTR_TEXT8, GC_TEXT },
      0x10, 0x00, 0x00, 0x00, 0x00 },
    /* 42h 132 x 43 text, 8 x 8, 350 lines, 40 MHz */
    { { 0x42, 132, 42, 8, 0x2C00, SEQ_TEXT8, 0xAF,
        { 0x9B, 0x83, 0x84, 0x9F, 0x8A, 0x16, 0xBF, 0x1F, 0x00, 0x47, 0x06, 0x07, 0x00, 0x00, 0x00, 0x00,
          0x83, 0x85, 0x5D, 0x42, 0x1F, 0x5E, 0xC0, 0xA3, 0xFF }, ATTR_TEXT8, GC_TEXT },
      0x10, 0x00, 0x00, 0x00, 0x00 },
    /* 43h 80 x 60 text, 8 x 8, 480 lines, 25.175 MHz */
    { { 0x43, 80, 59, 8, 0x2600, SEQ_TEXT8, 0xE3,
        { 0x5F, 0x4F, 0x50, 0x83, 0x54, 0x80, 0x0B, 0x3E, 0x00, 0x47, 0x06, 0x07, 0x00, 0x00, 0x00, 0x00,
          0xEA, 0x8C, 0xDF, 0x28, 0x1F, 0xE0, 0x0C, 0xA3, 0xFF }, ATTR_TEXT8, GC_TEXT },
      0x00, 0x00, 0x00, 0x00, 0x00 },
    /* 44h 100 x 60 text, 8 x 8, 480 lines, 40 MHz */
    { { 0x44, 100, 59, 8, 0x2F00, SEQ_TEXT8, 0xEF,
        { 0x7F, 0x63, 0x64, 0x83, 0x69, 0x19, 0x0B, 0x3E, 0x00, 0x47, 0x06, 0x07, 0x00, 0x00, 0x00, 0x00,
          0xEA, 0x8C, 0xDF, 0x32, 0x1F, 0xE0, 0x0C, 0xA3, 0xFF }, ATTR_TEXT8, GC_TEXT },
      0x10, 0x00, 0x00, 0x00, 0x00 },
    /* 45h 132 x 28 text, 8 x 14, 400 lines, 40 MHz */
    { { 0x45, 132, 27, 14, 0x1D00, SEQ_TEXT8, 0x6F,
        { 0x9B, 0x83, 0x84, 0x9F, 0x8A, 0x16, 0xBF, 0x1F, 0x00, 0x4D, 0x0C, 0x0D, 0x00, 0x00, 0x00, 0x00,
          0x9C, 0x8E, 0x8F, 0x42, 0x1F, 0x90, 0xC0, 0xA3, 0xFF }, ATTR_TEXT8, GC_TEXT },
      0x10, 0x00, 0x00, 0x00, 0x00 },
    /* 60h 752 x 410, 16 colours, 28.322 MHz */
    { { 0x60, 94, 50, 8, 0x9700, SEQ_PLANAR, 0x67,
        { 0x6B, 0x5D, 0x5E, 0x8F, 0x62, 0x8E, 0xBF, 0x1F, 0x00, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
          0xA4, 0x86, 0x99, 0x2F, 0x00, 0x9A, 0xC0, 0xE3, 0xFF }, ATTR16, GC_PLANAR },
      0x00, 0x00, 0x08, 0x00, 0x00 },
    /* 61h 720 x 540, 16 colours, 32.5 MHz */
    { { 0x61, 90, 66, 8, 0xBE00, SEQ_PLANAR, 0xE7,
        { 0x6B, 0x59, 0x5A, 0x8F, 0x5E, 0x8A, 0x42, 0xF0, 0x00, 0x60, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
          0x26, 0x89, 0x1B, 0x2D, 0x00, 0x1C, 0x43, 0xE3, 0xFF }, ATTR16, GC_PLANAR },
      0x10, 0x00, 0x08, 0x00, 0x00 },
    /* 62h 800 x 600, 16 colours, 40 MHz */
    { { 0x62, 100, 74, 8, 0xEB00, SEQ_PLANAR, 0xEF,
        { 0x7F, 0x63, 0x64, 0x83, 0x69, 0x19, 0x72, 0xF0, 0x00, 0x60, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
          0x59, 0x8D, 0x57, 0x32, 0x00, 0x58, 0x73, 0xE3, 0xFF }, ATTR16, GC_PLANAR },
      0x10, 0x00, 0x08, 0x00, 0x00 },
    /* 65h 1024 x 768, 16 colours, 65 MHz: 96 KB a plane, the CRTC across the banks */
    { { 0x65, 128, 95, 8, 0x0000, SEQ_PLANAR, 0xEB,
        { 0xA3, 0x7F, 0x80, 0x87, 0x83, 0x94, 0x24, 0xFD, 0x00, 0x60, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
          0x03, 0x89, 0xFF, 0x40, 0x00, 0x00, 0x25, 0xE3, 0xFF }, ATTR16, GC_PLANAR },
      0x10, 0x00, 0x08, 0xC0, 0x10 },
    /* 66h 640 x 400, 256 colours, 50.35 MHz */
    { { 0x66, 80, 24, 16, 0x0000, SEQ_256, 0x43,
        { 0xC3, 0x9F, 0xA0, 0x87, 0xA8, 0x00, 0xBF, 0x1F, 0x00, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
          0x9C, 0x8E, 0x8F, 0x50, 0x00, 0x90, 0xC0, 0xE3, 0xFF }, ATTR256, GC_256 },
      0x10, 0x00, 0x6C, 0xC0, 0x10 },
    /* 67h 640 x 480, 256 colours, 50.35 MHz */
    { { 0x67, 80, 29, 16, 0x0000, SEQ_256, 0xC3,
        { 0xC3, 0x9F, 0xA0, 0x87, 0xA4, 0x1C, 0x0B, 0x3E, 0x00, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
          0xEA, 0x8C, 0xDF, 0x50, 0x00, 0xE0, 0x0C, 0xE3, 0xFF }, ATTR256, GC_256 },
      0x10, 0x00, 0x6C, 0xC0, 0x10 },
    /* 68h 720 x 540, 256 colours, 65 MHz */
    { { 0x68, 90, 66, 8, 0x0000, SEQ_256, 0xCB,
        { 0xDB, 0xB3, 0xB4, 0x9F, 0xBC, 0x14, 0x42, 0xF0, 0x00, 0x60, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
          0x26, 0x89, 0x1B, 0x5A, 0x00, 0x1C, 0x43, 0xE3, 0xFF }, ATTR256, GC_256 },
      0x10, 0x00, 0x6C, 0xC0, 0x10 },
    /* 69h 800 x 600, 256 colours, 80 MHz */
    { { 0x69, 100, 74, 8, 0x0000, SEQ_256, 0xCB,
        { 0xF7, 0xC7, 0xC8, 0x9B, 0xD2, 0x92, 0x72, 0xF0, 0x00, 0x60, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
          0x59, 0x8D, 0x57, 0x64, 0x00, 0x58, 0x73, 0xE3, 0xFF }, ATTR256, GC_256 },
      0x00, 0x01, 0x6C, 0xC0, 0x10 },
    /* 6Ah 1024 x 768, 256 colours, 100 MHz */
    { { 0x6A, 128, 95, 8, 0x0000, SEQ_256, 0xC3,
        { 0xFF, 0xFF, 0xFF, 0x83, 0xFF, 0x02, 0x24, 0xFD, 0x00, 0x60, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
          0x03, 0x89, 0xFF, 0x80, 0x00, 0x00, 0x25, 0xE3, 0xFF }, ATTR256, GC_256 },
      0x10, 0x01, 0x6C, 0xC0, 0x10 },
};

static const v7_params_t *v7_params(int m)
{
    if (!pc.cfg.svga) {
        return NULL;
    }
    for (int i = 0; i < COUNT(s_v7_params); i++) {
        if (s_v7_params[i].p.entry == m) {
            return &s_v7_params[i];
        }
    }
    return NULL;
}

/* The 256-colour modes' bytes a line (linear: the CRTC's offset in its byte
 * mode, 4 bytes a unit; 1024 after Windows' driver sets 80h), and the 1 MB
 */
static uint32_t v7_pitch(void)
{
    return (uint32_t)vga_regs()->crtc[0x13] * 8u;
}
#define V7_VRAM_BYTES   0x100000u

/* VESA's modes (VBE 1.2) on the Video Seven's */
static const struct {
    uint16_t vesa;
    uint8_t mode;
} s_vesa[] = {
    { 0x100, 0x66 }, { 0x101, 0x67 }, { 0x102, 0x62 }, { 0x103, 0x69 }, { 0x104, 0x65 }, { 0x105, 0x6A },
    { 0x108, 0x43 }, { 0x109, 0x41 }, { 0x10A, 0x42 },
};
#endif

/* An entry as the ROM's table has it (the 64-byte format) */
static void put_params(uint8_t *t, const params_t *p)
{
    t[0] = p->cols;
    t[1] = p->rows1;
    t[2] = p->height;
    t[3] = (uint8_t)p->page;
    t[4] = (uint8_t)(p->page >> 8);
    memcpy(t + 5, p->seq, 4);
    t[9] = p->misc;
    memcpy(t + 10, p->crtc, 25);
    memcpy(t + 35, p->attr, 20);
    memcpy(t + 55, p->gc, 9);
}

/* Entries for the same layout under more than one number */
static void put_table(uint8_t *table)
{
    const params_t *list = is_vga() ? s_vga_params : s_ega_params;
    int n = is_vga() ? COUNT(s_vga_params) : COUNT(s_ega_params);
    for (int i = 0; i < n; i++) {
        put_params(table + list[i].entry * 64, &list[i]);
        uint8_t twin = list[i].entry;
        /* 0/1, 2/3, 4/5, 0*-1*, 2*-3*: the second of a pair the same */
        if (twin == 0x00 || twin == 0x02 || twin == 0x04 || twin == 0x13 || twin == 0x15) {
            put_params(table + (twin + 1) * 64, &list[i]);
        }
    }
}

static const uint8_t *params(int entry)
{
    return pc.ram + ROM + ROM_PARAMS + entry * 64;
}

/* ---- The ROM ---- */

static void put_vector(int n, uint16_t seg, uint16_t off)
{
    pc.ram[n * 4] = (uint8_t)off;
    pc.ram[n * 4 + 1] = (uint8_t)(off >> 8);
    pc.ram[n * 4 + 2] = (uint8_t)seg;
    pc.ram[n * 4 + 3] = (uint8_t)(seg >> 8);
}

void bios_vga_rom(void)
{
    uint8_t *r = pc.ram + ROM;
    memset(r, 0, 0x8000);
    static const uint8_t code[] = {
        0x55, 0xAA, 0x40,                   /* 32 KB */
        0xFE, 0x38, 0x60, 0xCB,             /* 0003: its initialisation (bios_vga_init()) */
    };
    memcpy(r, code, sizeof(code));
    size_t n;
    const uint8_t *stub = bios_vga_stub(&n);
    memcpy(r + ROM_INT10, stub, n);
    memcpy(r + 0x1E, "IBM", 3);
    static const char name[] = "esp32pc EGA/VGA BIOS (built in)";
    memcpy(r + 0x30, name, sizeof(name));
#if PC_V7
    if (pc.cfg.svga) {
        static const char v7_name[] = "esp32pc Video Seven VGA BIOS (built in)";
        memcpy(r + 0x30, v7_name, sizeof(v7_name));
        /* the board word at C000:0086: Windows NT's V7VRAM.SYS picks its
         * register tables by it on HT208s (0108h, 0208h one set, 0308h
         * another; any other none for 1024 x 768 x 256): a VRAM II's */
        r[ROM_V7_ID] = 0x08;
        r[ROM_V7_ID + 1] = 0x02;
        static const char oem[] = "Video Seven VGA, 1 MB (esp32pc built in)";
        memcpy(r + ROM_VESA_OEM, oem, sizeof(oem));
        int n = COUNT(s_vesa);
        for (int i = 0; i < n; i++) {
            r[ROM_VESA_MODES + i * 2] = (uint8_t)s_vesa[i].vesa;
            r[ROM_VESA_MODES + i * 2 + 1] = (uint8_t)(s_vesa[i].vesa >> 8);
        }
        r[ROM_VESA_MODES + n * 2] = 0xFF;
        r[ROM_VESA_MODES + n * 2 + 1] = 0xFF;
        /* the window function: push ax; mov ax, 4F05h; int 10h; pop ax; retf */
        static const uint8_t win[] = { 0x50, 0xB8, 0x05, 0x4F, 0xCD, 0x10, 0x58, 0xCB };
        memcpy(r + ROM_VESA_WIN, win, sizeof(win));
    }
#endif
    put_table(r + ROM_PARAMS);
    /* the save pointer table: the parameter table, the rest none */
    r[ROM_SAVE] = (uint8_t)ROM_PARAMS;
    r[ROM_SAVE + 1] = (uint8_t)(ROM_PARAMS >> 8);
    r[ROM_SAVE + 2] = 0x00;
    r[ROM_SAVE + 3] = 0xC0;
    memcpy(r + ROM_FONT8, pc_font_cga8, sizeof(pc_font_cga8));
    memcpy(r + ROM_FONT14, pc_font_ega14, sizeof(pc_font_ega14));
    if (is_vga()) {
        memcpy(r + ROM_FONT16, pc_font_vga16, sizeof(pc_font_vga16));
    }
    /* AH=1Bh's static table: modes 0-7, 0D-0F, 10-13; 200/350/400 lines */
    static const uint8_t statics[16] = { 0xFF, 0xE0, 0x0F, 0, 0, 0, 0, 0x07, 0x08, 0x02, 0xFF, 0x0E, 0, 0, 0x3F, 0 };
    memcpy(r + ROM_STATIC, statics, sizeof(statics));
    if (!is_vga()) {
        r[ROM_STATIC + 2] = 0x03;   /* (no 11h-13h) */
        r[ROM_STATIC + 7] = 0x03;
        r[ROM_STATIC + 8] = 0x04;
    }
    bios_rom_checksum(r, 0x8000);
}

/* A real BIOS's POST found the ROM: INT 10h ours (its own to INT 42h, as
 * the cards' BIOSes leave it), the equipment word's display as 80 x 25
 * colour (as they set it), mode 3
 */
void bios_vga_init(x86_t *c)
{
    (void)c;
    memcpy(pc.ram + 0x42 * 4, pc.ram + 0x10 * 4, 4);
    put_vector(0x10, ROM >> 4, ROM_INT10);
    *bda(0x10) = (uint8_t)((*bda(0x10) & ~0x30) | 0x20);
    bios_vga_mode(3);
}

/* ---- The card's ports, logged in V86 mode ----
 *
 * A V86 monitor keeps its own copy of the card's registers from the port
 * accesses it traps, the BIOS's among them: Windows 3.1's 386 Enhanced Mode
 * has the BIOS set mode 3 as it starts and reads the mode back from its
 * copy ("Video initialization failed" when that is still the logo's mode
 * 12h). Ours sets the card from C, which no I/O bitmap sees. So INT 10h
 * called in V86 mode runs as always with its port accesses logged in order
 * (in the ROM, which V86 code can read: C000:4000, the count at C000:3FFE),
 * then the card's registers go back as they were and INT 10h's stub
 * (bios_vga_stub()) replays the log with IN and OUT: the monitor sees them
 * and passes them on or keeps them to itself, as with a card's BIOS. A
 * mode's clearing and the fonts go into the log too, for the stub to write
 * through the CPU: a DOS box set up in the background has its own copy of
 * the card's memory, the font in its plane 2 (else the full screen showed
 * the desktop's pixels for glyphs). Text cells go through the CPU's
 * mapping during the trap. Graphics drawing still uses the card directly.
 */
static struct {
    bool on, full;
    int n;
    void *saved;                    /* the card's ports as INT 10h began */
} s_log;

/* A byte of the ROM changed, its checksum kept right */
static void rom_put(uint32_t off, uint8_t b)
{
    uint8_t *r = pc.ram + ROM;
    r[ROM_SUM] = (uint8_t)(r[ROM_SUM] + r[off] - b);
    r[off] = b;
}

enum { LOG_OUT, LOG_IN, LOG_FILL, LOG_COPY };

static void log_entry(uint8_t kind, uint8_t b, uint16_t w2, uint16_t w4, uint16_t w6)
{
    if (!s_log.on) {
        return;
    }
    if (s_log.n >= LOG_MAX) {
        s_log.full = true;
        return;
    }
    uint32_t o = ROM_LOG + (uint32_t)s_log.n++ * 8;
    const uint8_t e[8] = { kind, b, (uint8_t)w2, (uint8_t)(w2 >> 8), (uint8_t)w4, (uint8_t)(w4 >> 8),
                           (uint8_t)w6, (uint8_t)(w6 >> 8) };
    for (int i = 0; i < 8; i++) {
        rom_put(o + (uint32_t)i, e[i]);
    }
}

static void log_port(uint16_t port, uint8_t v, bool read)
{
    log_entry(read ? LOG_IN : LOG_OUT, v, port, 0, 0);
}

static void port_out(uint16_t port, uint8_t v)
{
    log_port(port, v, false);
    video_out(port, v);
}

static uint8_t port_in(uint16_t port)
{
    uint8_t v = 0xFF;
    video_in(port, &v);
    log_port(port, 0, true);
    return v;
}

/* A DAC entry: straight in, as 3C8h and 3C9h's writes in the log */
static void set_dac(int i, uint8_t red, uint8_t green, uint8_t blue)
{
    vga_set_dac(i, red, green, blue);
    log_port(0x3C8, (uint8_t)i, false);
    log_port(0x3C9, red, false);
    log_port(0x3C9, green, false);
    log_port(0x3C9, blue, false);
}

/* INT 10h through the trap: logged when called in V86 mode */
void bios_vga_begin(x86_t *c)
{
    s_log.on = false;
    if (!(x86_get_eflags(c) & X86_VM)) {
        return;
    }
    if (s_log.saved == NULL) {
        s_log.saved = malloc(vga_state_size());
        if (s_log.saved == NULL) {
            return;
        }
    }
    vga_state_get(s_log.saved);
    s_log.on = true;
    s_log.full = false;
    s_log.n = 0;
}

/* The ports back as they were for the stub to replay the log. The most a
 * call logs is ~1,250 of the 2,047 entries (mode 13h's DAC, AH=1Ch's
 * restore); one longer isn't replayed: the card left as the call set it,
 * but the memory the log would have written (a mode's clearing, a font)
 * not written
 */
void bios_vga_end(void)
{
    int n = 0;
    if (s_log.on) {
        s_log.on = false;
        if (!s_log.full) {
            vga_state_put(s_log.saved);
            n = s_log.n;
        }
    }
    rom_put(ROM_LOG_N, (uint8_t)n);
    rom_put(ROM_LOG_N + 1, (uint8_t)(n >> 8));
}

/* INT 10h's stub (the built-in BIOS's at F000:F065, and this ROM's): the
 * trap, then the log replayed (none outside V86 mode), the registers kept
 */
const uint8_t *bios_vga_stub(size_t *n)
{
    /* Assembled with GNU as. Entries: 0 OUT ([1] the value, [2] the port),
     * 1 IN ([2] the port), 2 FILL ([2] words, [4] the segment from offset
     * 0, [6] the word), 3 COPY ([1] bytes, [2] the offset in A000h, [4:6]
     * the source)
     */
    static const uint8_t stub[] = {
        0xFB,                       /* sti */
        0xFE, 0x38, 0x10,           /* the trap */
        0x1E, 0x06, 0x56, 0x57, 0x53, 0x51, 0x52, 0x50, 0x9C,  /* push ds es si di bx cx dx ax; pushf */
        0xB8, 0x00, 0xC0,           /* mov ax, C000h */
        0x8E, 0xD8,                 /* mov ds, ax */
        0x8B, 0x0E, (uint8_t)ROM_LOG_N, (uint8_t)(ROM_LOG_N >> 8),     /* mov cx, [ROM_LOG_N] */
        0xE3, 0x47,                 /* jcxz done */
        0xBB, (uint8_t)ROM_LOG, (uint8_t)(ROM_LOG >> 8),               /* mov bx, ROM_LOG */
        0xFC,                       /* cld */
        0x51,                       /* next: push cx */
        0x8A, 0x07,                 /* mov al, [bx] */
        0x8B, 0x57, 0x02,           /* mov dx, [bx+2] */
        0x3C, 0x01,                 /* cmp al, 1 */
        0x77, 0x0B,                 /* ja memory */
        0x74, 0x06,                 /* je read */
        0x8A, 0x47, 0x01,           /* mov al, [bx+1] */
        0xEE,                       /* out dx, al */
        0xEB, 0x2B,                 /* jmp along */
        0xEC,                       /* read: in al, dx */
        0xEB, 0x28,                 /* jmp along */
        0x3C, 0x02,                 /* memory: cmp al, 2 */
        0x75, 0x0E,                 /* jne copy */
        0x8E, 0x47, 0x04,           /* mov es, [bx+4] */
        0x31, 0xFF,                 /* xor di, di */
        0x89, 0xD1,                 /* mov cx, dx */
        0x8B, 0x47, 0x06,           /* mov ax, [bx+6] */
        0xF3, 0xAB,                 /* rep stosw */
        0xEB, 0x16,                 /* jmp along */
        0xB8, 0x00, 0xA0,           /* copy: mov ax, A000h */
        0x8E, 0xC0,                 /* mov es, ax */
        0x89, 0xD7,                 /* mov di, dx */
        0x8A, 0x4F, 0x01,           /* mov cl, [bx+1] */
        0x30, 0xED,                 /* xor ch, ch */
        0x8B, 0x77, 0x06,           /* mov si, [bx+6] */
        0x1E,                       /* push ds */
        0x8E, 0x5F, 0x04,           /* mov ds, [bx+4] */
        0xF3, 0xA4,                 /* rep movsb */
        0x1F,                       /* pop ds */
        0x83, 0xC3, 0x08,           /* along: add bx, 8 */
        0x59,                       /* pop cx */
        0xE2, 0xBD,                 /* loop next */
        0x9D, 0x58, 0x5A, 0x59, 0x5B, 0x5F, 0x5E, 0x07, 0x1F,  /* done: popf; pop ax dx cx bx di si es ds */
        0xCF,                       /* iret */
    };
    *n = sizeof(stub);
    return stub;
}

/* ---- The card's registers ---- */

static uint16_t crtc_port(void)
{
    return (vga_regs()->misc & 1) ? 0x3D4 : 0x3B4;
}

static void crtc(int reg, uint8_t v)
{
    port_out(crtc_port(), (uint8_t)reg);
    port_out((uint16_t)(crtc_port() + 1), v);
}

static void seq(int reg, uint8_t v)
{
    port_out(0x3C4, (uint8_t)reg);
    port_out(0x3C5, v);
}

static void gc(int reg, uint8_t v)
{
    port_out(0x3CE, (uint8_t)reg);
    port_out(0x3CF, v);
}

static void attr(int reg, uint8_t v)
{
    port_in((uint16_t)(crtc_port() + 6));          /* the flip-flop to the index */
    port_out(0x3C0, (uint8_t)reg);
    port_out(0x3C0, v);
    port_out(0x3C0, 0x20);          /* the picture on again */
}

/* ---- Modes ---- */

/* (K_V7_256: the Video Seven's 256-colour modes, linear memory) */
enum { K_TEXT, K_CGA4, K_CGA2, K_PLANAR, K_PLANAR1, K_256, K_V7_256 };

static int mode(void)
{
    return *bda(0x49);
}

static int kind(void)
{
    switch (mode()) {
    case 4: case 5: return K_CGA4;
    case 6: return K_CGA2;
    case 0x0D: case 0x0E: case 0x10: case 0x12: return K_PLANAR;
    case 0x0F: case 0x11: return K_PLANAR1;
    case 0x13: return K_256;
#if PC_V7
    case 0x60: case 0x61: case 0x62: case 0x65: return K_PLANAR;
    case 0x66: case 0x67: case 0x68: case 0x69: case 0x6A: return K_V7_256;
#endif
    default: return K_TEXT;
    }
}

/* The planes' offsets (the Video Seven's 1 MB: four banks of 64 KB a plane) */
static uint32_t planes_mask(void)
{
    return PC_V7 && pc.cfg.svga ? 0x3FFFF : 0xFFFF;
}

static int columns(void)
{
    return bda16(0x4A);
}

static int rows(void)
{
    return *bda(0x84) + 1;
}

static int char_height(void)
{
    return bda16(0x85);
}

/* The cursor's lines for a shape given as INT 10h AH=01h's CX (CH the
 * start, CL the end) on `height`-line characters: the EGA's and VGA's
 * cursor emulation, as IBM's BIOSes have it. A shape meant for the CGA's
 * 8-line cell moves onto the font's (Windows 3.0 sets mode 3 and then
 * CX=0607h on its way out: as given, lines 06h-07h cross the middle of a
 * 16-line cell).
 *   - shapes ending in the cell's top half (end 0-3), a start below the
 *     end, values with bits 5-7 (the off and skew bits): as given
 *   - 1-3 lines: as tall, ending on the cell's next-to-last line (its last
 *     under 14 lines): 0607h is 0Dh-0Eh with 16 lines (the VGA's mode 3),
 *     0Bh-0Ch with 14 (the EGA's), 06h-07h with 8; those stay themselves
 *   - taller: to the cell's last line, from the same start if it is 0-2 (a
 *     block), else from the cell's middle (a half block)
 */
static uint16_t cursor_emulated(uint16_t shape, int height)
{
    int start = shape >> 8, end = shape & 0xFF;
    if (((start | end) & 0xE0) || end < 4 || start > end || height < 4) {
        return shape;
    }
    if (end > start + 2) {
        return (uint16_t)((start <= 2 ? start : height / 2) << 8 | (height - 1));
    }
    int last = height >= 14 ? height - 2 : height - 1;
    return (uint16_t)((last - (end - start)) << 8 | last);
}

/* The emulation is on while 40:87 bit 0 is clear (AH=12h BL=34h) */
static bool cursor_emulation(void)
{
    return !(*bda(0x87) & 0x01);
}

/* The text modes' scan lines for the next mode set (AH=12h BL=30h): 0 200, 1 350, 2 400 */
static int s_scan_lines = 2;

static int entry_of(int m)
{
    if (is_vga()) {
        switch (m) {
        case 0: case 1: return s_scan_lines == 0 ? 0x00 : s_scan_lines == 1 ? 0x13 : 0x17;
        case 2: case 3: return s_scan_lines == 0 ? 0x02 : s_scan_lines == 1 ? 0x15 : 0x18;
        case 4: case 5: case 6: return m;
        case 7: return 0x19;
        case 0x0D: case 0x0E: return m;
        case 0x10: return 0x12;
        case 0x11: return 0x1A;
        case 0x12: return 0x1B;
        case 0x13: return 0x1C;
        default: return -1;
        }
    }
    switch (m) {
    case 0: case 1: return 0x13;
    case 2: case 3: return 0x15;
    case 4: case 5: case 6: return m;
    case 0x0D: case 0x0E: return m;
    case 0x10: return 0x12;
    default: return -1;
    }
}

/* The DAC as the VGA's BIOS loads it: mode 13h's 256 colours, the
 * monochrome greys, the 200-line modes' 16 CGA colours (bit 4 the
 * intensity, as the EGA reads its attributes there), else the EGA's 64
 */
static void load_dac(int m, int entry)
{
    if (!is_vga()) {
        return;
    }
    if (m == 0x13) {
        /* 0-15 the EGA's colours, 16-31 greys, then three rings of 24 hues
         * (bright, medium, dark; each saturated, half, a quarter), black
         */
        static const uint8_t ega16[16] = { 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x14, 0x07,
                                          0x38, 0x39, 0x3A, 0x3B, 0x3C, 0x3D, 0x3E, 0x3F };
        for (int i = 0; i < 16; i++) {
            int e = ega16[i];
            set_dac(i, (uint8_t)(((e >> 2) & 1) * 0x2A + ((e >> 5) & 1) * 0x15),
                        (uint8_t)(((e >> 1) & 1) * 0x2A + ((e >> 4) & 1) * 0x15),
                        (uint8_t)((e & 1) * 0x2A + ((e >> 3) & 1) * 0x15));
        }
        static const uint8_t grey[16] = { 0, 5, 8, 11, 14, 17, 20, 24, 28, 32, 36, 40, 45, 50, 56, 63 };
        for (int i = 0; i < 16; i++) {
            set_dac(16 + i, grey[i], grey[i], grey[i]);
        }
        static const uint8_t top[3] = { 63, 28, 16 };
        int n = 32;
        for (int level = 0; level < 3; level++) {
            for (int sat = 0; sat < 3; sat++) {
                int hi = top[level], lo = hi * (sat == 0 ? 0 : sat == 1 ? 2 : 3) / 4;
                for (int h = 0; h < 24; h++) {
                    int part = h % 4, sector = h / 4;
                    int up = lo + (hi - lo) * part / 4, down = hi - (hi - lo) * part / 4;
                    int rgb[3];
                    switch (sector) {
                    case 0: rgb[0] = up; rgb[1] = lo; rgb[2] = hi; break;      /* blue to magenta */
                    case 1: rgb[0] = hi; rgb[1] = lo; rgb[2] = down; break;    /* to red */
                    case 2: rgb[0] = hi; rgb[1] = up; rgb[2] = lo; break;      /* to yellow */
                    case 3: rgb[0] = down; rgb[1] = hi; rgb[2] = lo; break;    /* to green */
                    case 4: rgb[0] = lo; rgb[1] = hi; rgb[2] = up; break;      /* to cyan */
                    default: rgb[0] = lo; rgb[1] = down; rgb[2] = hi; break;   /* to blue */
                    }
                    set_dac(n++, (uint8_t)rgb[0], (uint8_t)rgb[1], (uint8_t)rgb[2]);
                }
            }
        }
        while (n < 256) {
            set_dac(n++, 0, 0, 0);
        }
        return;
    }
    if (m == 7) {
        for (int i = 0; i < 64; i++) {
            uint8_t g = (i & 0x10) ? ((i & 0x08) ? 0x3F : 0x2A) : ((i & 0x08) ? 0x2A : 0);
            set_dac(i, g, g, g);
        }
        return;
    }
    if (entry <= 0x06 || entry == 0x0D || entry == 0x0E) {
        for (int i = 0; i < 64; i++) {
            int k = (i & 7) | ((i & 0x10) ? 8 : 0);
            uint8_t lo = (k & 8) ? 0x15 : 0;
            set_dac(i, (uint8_t)(((k >> 2) & 1) * 0x2A + lo),
                        (uint8_t)(((k >> 1) & 1) * (k == 6 ? 0x15 : 0x2A) + (k == 6 ? 0 : lo)),
                        (uint8_t)((k & 1) * 0x2A + lo));
        }
        return;
    }
    /* the EGA's 64 colours (rgbRGB), as the 16-colour modes' palettes pick them */
    for (int i = 0; i < 64; i++) {
        set_dac(i, (uint8_t)(((i >> 2) & 1) * 0x2A + ((i >> 5) & 1) * 0x15),
                    (uint8_t)(((i >> 1) & 1) * 0x2A + ((i >> 4) & 1) * 0x15),
                    (uint8_t)((i & 1) * 0x2A + ((i >> 3) & 1) * 0x15));
    }
}

/* A font into plane 2: count characters from `first`, `height` rows each,
 * in block `block`
 */
static void load_font(const uint8_t *font, int first, int count, int height, int block)
{
    uint8_t *v = vga_planes();
    uint32_t base = is_vga() ? (block < 4 ? (uint32_t)block * 0x4000 : (uint32_t)(block - 4) * 0x4000 + 0x2000)
                             : (uint32_t)(block & 3) * 0x4000;
    for (int ch = 0; ch < count; ch++) {
        for (int row = 0; row < 32; row++) {
            uint32_t o = (base + (uint32_t)(first + ch) * 32 + (uint32_t)row) & 0xFFFF;
            v[o * 4 + 2] = row < height ? font[ch * height + row] : 0;
        }
    }
}

static uint16_t rom_font_off(int height)
{
    return height == 16 && is_vga() ? ROM_FONT16 : height == 14 ? ROM_FONT14 : ROM_FONT8;
}

static const uint8_t *rom_font(int height)
{
    return pc.ram + ROM + rom_font_off(height);
}

/* load_font() from seg:off (`font` where it is now); in V86 mode logged
 * as a card's BIOS loads it: plane 2 alone at A0000h, each character
 * copied there through the CPU, the registers back
 */
static void load_font_from(uint16_t seg, uint16_t off, const uint8_t *font, int first, int count, int height, int block)
{
    if (!s_log.on) {
        load_font(font, first, count, height, block);
        return;
    }
    const vga_regs_t *r = vga_regs();
    uint8_t s2 = r->seq[2], s4 = r->seq[4], g4 = r->gc[4], g5 = r->gc[5], g6 = r->gc[6];
    seq(2, 0x04);
    seq(4, 0x07);
    gc(4, 0x02);
    gc(5, 0x00);
    gc(6, 0x04);
    uint32_t base = is_vga() ? (block < 4 ? (uint32_t)block * 0x4000 : (uint32_t)(block - 4) * 0x4000 + 0x2000)
                             : (uint32_t)(block & 3) * 0x4000;
    for (int ch = 0; ch < count; ch++) {
        log_entry(LOG_COPY, (uint8_t)height, (uint16_t)(base + (uint32_t)(first + ch) * 32),
                  seg, (uint16_t)(off + ch * height));
    }
    seq(2, s2);
    seq(4, s4);
    gc(4, g4);
    gc(5, g5);
    gc(6, g6);
}

/* The graphics characters' font for the mode (INT 43h; INT 1Fh the 8x8's upper half) */
static void graphics_font(int height)
{
    uint16_t off = height == 16 && is_vga() ? ROM_FONT16 : height == 14 ? ROM_FONT14 : ROM_FONT8;
    put_vector(0x43, 0xC000, off);
    put_vector(0x1F, 0xC000, ROM_FONT8 + 128 * 8);
}

#if PC_V7
/* The Video Seven's extension registers for a mode (NULL: the VGA's own,
 * all 0), reached meanwhile; whether they were before (SR6)
 */
static bool v7_extensions(const v7_params_t *x)
{
    port_out(0x3C4, 0x06);
    bool was = port_in(0x3C5) == 1;
    seq(0x06, 0xEA);
    seq(0xA4, x ? x->a4 : 0);
    seq(0xF8, x ? x->f8 : 0);
    seq(0xF9, 0);
    seq(0xFC, x ? x->fc : 0);
    seq(0xF6, x ? x->f6 : 0);
    seq(0xFF, x ? x->ff : 0);
    /* and what a driver may have left on: the split banks, the hardware
       pointer, the foreground/background data path (Windows NT's
       V7VRAM.SYS turns the first two on at 1024 x 768 and goes back to
       mode 12h after its test: planar writes through its banks, a black
       square for the pointer) */
    seq(0xE0, 0);
    seq(0xE8, 0);
    seq(0xE9, 0);
    seq(0xA5, 0);
    seq(0xFE, 0);
    return was;
}

/* Its graphics modes' 1 MB cleared: in V86 mode through the CPU, bank by
 * bank (the 256-colour modes' four 64 KB pages each), as the log writes
 */
static void v7_clear(const v7_params_t *x)
{
    if (!s_log.on) {
        memset(vga_planes(), 0, V7_VRAM_BYTES);
        return;
    }
    bool c256 = x->p.entry >= 0x66;
    for (int b = 0; b < 4; b++) {
        seq(0xF6, (uint8_t)(x->f6 | b << 2 | b));
        for (int page = 0; page < (c256 ? 4 : 1); page++) {
            if (c256) {
                seq(0xF9, (uint8_t)(page & 1));
                port_out(0x3C2, (uint8_t)(x->p.misc | ((page & 2) ? 0x20 : 0)));
            }
            log_entry(LOG_FILL, 0, 0x8000, 0xA000, 0);
        }
    }
    seq(0xF6, x->f6);
    seq(0xF9, 0);
    port_out(0x3C2, x->p.misc);
}
#endif

void bios_vga_mode(int m)
{
    bool keep = m & 0x80;
    m &= 0x7F;
    const uint8_t *t;
    int e;
    bool text;
#if PC_V7
    uint8_t own[64];
    const v7_params_t *x = v7_params(m);
    if (x) {
        put_params(own, &x->p);
        t = own;
        e = 0x12;                   /* (load_dac(): the EGA's 64 colours) */
        text = m < 0x60;
    } else
#endif
    {
        e = entry_of(m);
        if (e < 0) {
            m = 3;
            e = entry_of(3);
        }
        t = params(e);
        text = m <= 3 || m == 7;
    }
    seq(1, (uint8_t)(t[5] | 0x20));             /* the picture off meanwhile */
    port_out(0x3C2, t[9]);
    seq(0, 0x01);
    for (int i = 0; i < 4; i++) {
        seq(1 + i, t[5 + i]);
    }
#if PC_V7
    bool ext_was = true;
    if (pc.cfg.svga) {
        ext_was = v7_extensions(x);
    }
#endif
    seq(0, 0x03);
    crtc(0x11, 0x00);                           /* unprotected */
    for (int i = 0; i < 25; i++) {
        crtc(i, t[10 + i]);
    }
    for (int i = 0; i < 20; i++) {
        attr(i, t[35 + i]);
    }
    if (is_vga()) {
        attr(0x14, 0x00);
    }
    for (int i = 0; i < 9; i++) {
        gc(i, t[55 + i]);
    }
#if PC_V7
    load_dac(x && m >= 0x66 ? 0x13 : m, e);    /* (256 colours: mode 13h's) */
#else
    load_dac(m, e);
#endif
    port_out(0x3C6, 0xFF);

    uint8_t *v = vga_planes();
    if (!keep && v) {
#if PC_V7
        if (x && !text) {
            v7_clear(x);
        } else
#endif
        if (s_log.on) {             /* through the CPU, the mode's window */
            static const uint16_t window[4] = { 0xA000, 0xA000, 0xB000, 0xB800 };
            int map = (t[55 + 6] >> 2) & 3;
            log_entry(LOG_FILL, 0, map < 2 ? 0x8000 : 0x4000, window[map], text ? 0x0720 : 0);
        } else if (text) {
            for (uint32_t o = 0; o < 0x8000; o += 2) {
                v[o * 4] = 0x20;
                v[o * 4 + 1] = 0x07;
            }
        } else {
            memset(v, 0, 0x40000);
        }
    }
    int height = t[2];
    if (text && v) {
        load_font_from(0xC000, rom_font_off(height), rom_font(height), 0, 256, height, 0);
    }
    graphics_font(text ? 8 : height);

    *bda(0x49) = (uint8_t)m;
    set_bda16(0x4A, t[0]);
    set_bda16(0x4C, (uint16_t)(t[3] | t[4] << 8));
    set_bda16(0x4E, 0);
    memset(bda(0x50), 0, 16);
    *bda(0x62) = 0;
    set_bda16(0x63, crtc_port());
    static const uint8_t cga_mode[8] = { 0x2C, 0x28, 0x2D, 0x29, 0x2A, 0x2E, 0x1E, 0x29 };
    *bda(0x65) = m < 8 ? cga_mode[m] : 0x29;
    *bda(0x66) = m == 6 ? 0x3F : 0x30;
    *bda(0x84) = t[1];
    set_bda16(0x85, (uint16_t)height);
    /* 256 KB, the card active, colour; bit 0 (the cursor emulation off) kept */
    *bda(0x87) = (uint8_t)(0x60 | (*bda(0x87) & 0x01));
    *bda(0x88) = 0x09;              /* the Enhanced Color Display's switches */
    *bda(0x89) = (uint8_t)(is_vga() ? (0x01 | (s_scan_lines == 2 ? 0x10 : 0) | (s_scan_lines == 0 ? 0x80 : 0)) : 0);
    *bda(0x8A) = is_vga() ? 0x08 : 0;
    set_bda16(0xA8, ROM_SAVE);
    set_bda16(0xAA, 0xC000);
    /* the cursor: the CGA's underline (the MDA's in mode 7) onto the font,
       its lines the table's; 40:60 keeps the shape as given, as IBM's BIOSes
       do (AH=03h's 0607h), or the lines with the emulation off */
    set_bda16(0x60, 0);
    if (text) {
        uint16_t shape = m == 7 ? 0x0B0C : 0x0607, lines = cursor_emulated(shape, height);
        set_bda16(0x60, cursor_emulation() ? shape : lines);
        crtc(10, (uint8_t)(lines >> 8));
        crtc(11, (uint8_t)lines);
    }
    crtc(14, 0);
    crtc(15, 0);
#if PC_V7
    /* the extensions shut again after the VGA's own modes; left open after
       the card's (Windows NT's V7VRAM.SYS writes its 1024 x 768 registers
       after 6F05h without opening them: SRE0h's split banks were lost) */
    if (!ext_was && !x) {
        seq(0x06, 0xAE);
    }
#endif
}

/* ---- Text ---- */

static bool text_mode(void)
{
    return kind() == K_TEXT;
}

/* A V86 monitor can map the DOS window's text buffer to RAM while the
 * physical VGA planes hold the desktop. Use the guest's text aperture in
 * that case, including the page dirty bit the monitor uses for redraws. */
static uint32_t cell_offset(int page, int row, int col)
{
    return ((uint32_t)page * bda16(0x4C) + (uint32_t)(row * columns() + col) * 2) & 0x7FFE;
}

static uint16_t cell_read(uint32_t off)
{
#if X86_HAS_386
    if (s_log.on) {
        return x86_read16(&pc.cpu, (mode() == 7 ? 0xB0000 : 0xB8000) + off);
    }
#endif
    const uint8_t *p = vga_planes() + off * 4;
    return p[0] | (uint16_t)p[1] << 8;
}

static void cell_write(uint32_t off, uint16_t value, bool with_attr)
{
#if X86_HAS_386
    if (s_log.on) {
        uint32_t addr = (mode() == 7 ? 0xB0000 : 0xB8000) + off;
        if (with_attr) {
            x86_write16(&pc.cpu, addr, value);
        } else {
            x86_write8(&pc.cpu, addr, (uint8_t)value);
        }
        return;
    }
#endif
    uint8_t *p = vga_planes() + off * 4;
    p[0] = (uint8_t)value;
    if (with_attr) {
        p[1] = (uint8_t)(value >> 8);
    }
}

static void update_cursor(int page)
{
    if (page != *bda(0x62)) {
        return;
    }
    uint16_t pos = bda16(0x50 + page * 2);
    uint32_t at = bda16(0x4E) / 2 + (uint32_t)((pos >> 8) * columns() + (pos & 0xFF));
    crtc(14, (uint8_t)(at >> 8));
    crtc(15, (uint8_t)at);
}

static void set_cursor(int page, int row, int col)
{
    set_bda16(0x50 + page * 2, (uint16_t)(row << 8 | col));
    update_cursor(page);
}

/* ---- Graphics ---- */

static int bytes_per_line(void)
{
    switch (kind()) {
    case K_256: return 320;
    case K_CGA4: case K_CGA2: return 80;
    default: return columns();      /* 8 pixels a byte, a byte a character column */
    }
}

static uint32_t page_base(int page)
{
    return (uint32_t)page * bda16(0x4C);
}

/* The CGA modes' bytes, through the card (B8000, its odd/even) */
static uint8_t cga_get(uint32_t off)
{
    return video_mem_read(0xB8000 + (off & 0x3FFF));
}

static void cga_put(uint32_t off, uint8_t b)
{
    video_mem_write(0xB8000 + (off & 0x3FFF), b);
}

static uint32_t cga_line(int y)
{
    return ((uint32_t)(y & 1) << 13) + (uint32_t)(y >> 1) * 80;
}

/* The picture's pixels in the graphics modes (the BIOS's: from the mode's
 * columns and rows)
 */
static int mode_width(void)
{
    return columns() * 8;
}

static int mode_height(void)
{
    return rows() * char_height();
}

static void pixel_write(int page, int x, int y, uint8_t color)
{
    uint8_t *v = vga_planes();
    bool xor = color & 0x80;
    switch (kind()) {
    case K_256: {
        if (x < 0 || x >= 320 || y < 0 || y >= 200) {
            return;
        }
        uint32_t a = (uint32_t)y * 320 + (uint32_t)x;
        v[a] = xor ? (uint8_t)(v[a] ^ color) : color;
        break;
    }
#if PC_V7
    case K_V7_256: {
        /* linear: the Video Seven's extended chain-4 (vga.c's interleave
           makes it the bytes in a row) */
        if (x < 0 || x >= mode_width() || y < 0 || y >= mode_height()) {
            return;
        }
        uint32_t a = (uint32_t)y * v7_pitch() + (uint32_t)x;
        if (a < V7_VRAM_BYTES) {
            v[a] = xor ? (uint8_t)(v[a] ^ color) : color;
        }
        break;
    }
#endif
    case K_CGA4: {
        if (x < 0 || x >= 320 || y < 0 || y >= 200) {
            return;
        }
        uint32_t o = cga_line(y) + (uint32_t)(x >> 2);
        int sh = (3 - (x & 3)) * 2;
        uint8_t b = cga_get(o), px = (uint8_t)((color & 3) << sh);
        cga_put(o, xor ? (uint8_t)(b ^ px) : (uint8_t)((b & ~(3 << sh)) | px));
        break;
    }
    case K_CGA2: {
        if (x < 0 || x >= 640 || y < 0 || y >= 200) {
            return;
        }
        uint32_t o = cga_line(y) + (uint32_t)(x >> 3);
        uint8_t bit = (uint8_t)(0x80 >> (x & 7)), b = cga_get(o);
        cga_put(o, xor ? (uint8_t)(b ^ ((color & 1) ? bit : 0)) : (uint8_t)((b & ~bit) | ((color & 1) ? bit : 0)));
        break;
    }
    default: {
        int width = mode_width(), height = mode_height();
        if (x < 0 || x >= width || y < 0 || y >= height) {
            return;
        }
        uint32_t o = (page_base(page) + (uint32_t)y * (uint32_t)bytes_per_line() + (uint32_t)(x >> 3)) & planes_mask();
        uint8_t bit = (uint8_t)(0x80 >> (x & 7));
        int planes = kind() == K_PLANAR1 ? 1 : 4;
        for (int p = 0; p < planes; p++) {
            uint8_t *b = &v[o * 4 + p];
            bool on = (color >> p) & 1;
            if (xor) {
                *b ^= on ? bit : 0;
            } else {
                *b = (uint8_t)(on ? (*b | bit) : (*b & ~bit));
            }
        }
        break;
    }
    }
}

static uint8_t pixel_read(int page, int x, int y)
{
    uint8_t *v = vga_planes();
    switch (kind()) {
    case K_256:
        return x >= 0 && x < 320 && y >= 0 && y < 200 ? v[(uint32_t)y * 320 + (uint32_t)x] : 0;
#if PC_V7
    case K_V7_256: {
        uint32_t a = (uint32_t)y * v7_pitch() + (uint32_t)x;
        return x >= 0 && x < mode_width() && y >= 0 && y < mode_height() && a < V7_VRAM_BYTES ? v[a] : 0;
    }
#endif
    case K_CGA4:
        return x >= 0 && x < 320 && y >= 0 && y < 200
                   ? (uint8_t)((cga_get(cga_line(y) + (uint32_t)(x >> 2)) >> ((3 - (x & 3)) * 2)) & 3) : 0;
    case K_CGA2:
        return x >= 0 && x < 640 && y >= 0 && y < 200
                   ? (uint8_t)((cga_get(cga_line(y) + (uint32_t)(x >> 3)) >> (7 - (x & 7))) & 1) : 0;
    default: {
        uint32_t o = (page_base(page) + (uint32_t)y * (uint32_t)bytes_per_line() + (uint32_t)(x >> 3)) & planes_mask();
        uint8_t c = 0;
        int planes = kind() == K_PLANAR1 ? 1 : 4;
        for (int p = 0; p < planes; p++) {
            c |= (uint8_t)(((v[o * 4 + p] >> (7 - (x & 7))) & 1) << p);
        }
        return c;
    }
    }
}

/* The graphics characters' font (INT 43h) */
static const uint8_t *glyph(uint8_t ch, int height)
{
    uint16_t off = (uint16_t)(pc.ram[0x43 * 4] | pc.ram[0x43 * 4 + 1] << 8);
    uint16_t seg = (uint16_t)(pc.ram[0x43 * 4 + 2] | pc.ram[0x43 * 4 + 3] << 8);
    uint32_t a = ((uint32_t)seg << 4) + off + (uint32_t)ch * (uint32_t)height;
    return a + (uint32_t)height <= 0x100000 ? pc.ram + a : pc.ram + ROM + ROM_FONT8;
}

static void gfx_char(int page, int row, int col, uint8_t ch, uint8_t color)
{
    int h = char_height();
    int cw = 8;
    const uint8_t *g = glyph(ch, h);
    bool xor = color & 0x80;
    if (kind() == K_PLANAR || kind() == K_PLANAR1) {
        /* a byte a column: each plane its colour bit's glyph */
        uint8_t *v = vga_planes();
        int planes = kind() == K_PLANAR1 ? 1 : 4;
        for (int i = 0; i < h; i++) {
            uint32_t o = (page_base(page) + (uint32_t)(row * h + i) * (uint32_t)bytes_per_line() + (uint32_t)col)
                         & planes_mask();
            for (int p = 0; p < planes; p++) {
                uint8_t bits = ((color >> p) & 1) ? g[i] : 0;
                v[o * 4 + p] = xor ? (uint8_t)(v[o * 4 + p] ^ bits) : bits;
            }
        }
        return;
    }
    for (int i = 0; i < h; i++) {
        for (int k = 0; k < cw; k++) {
            int x = col * cw + k, y = row * h + i;
            bool on = (g[i] >> (7 - k)) & 1;
            if (xor) {
                if (on) {
                    pixel_write(page, x, y, color);
                }
            } else {
                pixel_write(page, x, y, on ? color : (kind() == K_256 ? 0 : 0));
            }
        }
    }
}

static uint8_t gfx_read_char(int page, int row, int col)
{
    int h = char_height();
    for (int ch = 0; ch < 256; ch++) {
        const uint8_t *g = glyph((uint8_t)ch, h);
        bool same = true;
        for (int i = 0; i < h && same; i++) {
            uint8_t bits = 0;
            for (int k = 0; k < 8; k++) {
                bits = (uint8_t)(bits << 1 | (pixel_read(page, col * 8 + k, row * h + i) ? 1 : 0));
            }
            same = bits == g[i];
        }
        if (same) {
            return (uint8_t)ch;
        }
    }
    return 0;
}

/* ---- Scrolling ---- */

static void scroll(bool up, int lines, uint8_t attr_v, int r0, int c0, int r1, int c1)
{
    int cols = text_mode() ? columns() : (kind() == K_256 ? 40 : kind() == K_CGA4 ? 40 : columns());
    if (r1 >= rows()) {
        r1 = rows() - 1;
    }
    if (c1 >= cols) {
        c1 = cols - 1;
    }
    if (r0 > r1 || c0 > c1) {
        return;
    }
    int height = r1 - r0 + 1;
    if (lines == 0 || lines > height) {
        lines = height;
    }
    int page = *bda(0x62);
    uint8_t *v = vga_planes();
    int h = char_height();
    for (int i = 0; i < height; i++) {
        int r = up ? r0 + i : r1 - i;
        int src = up ? r + lines : r - lines;
        bool from = up ? src <= r1 : src >= r0;
        if (text_mode()) {
            for (int c = c0; c <= c1; c++) {
                uint16_t value = from ? cell_read(cell_offset(page, src, c)) : 0x20 | (attr_v << 8);
                cell_write(cell_offset(page, r, c), value, true);
            }
            continue;
        }
#if PC_V7
        if (kind() == K_V7_256) {
            uint32_t pitch = v7_pitch(), n = (uint32_t)(c1 - c0 + 1) * 8;
            for (int k = 0; k < h; k++) {
                uint32_t d = (uint32_t)(r * h + k) * pitch + (uint32_t)c0 * 8;
                uint32_t s = (uint32_t)(src * h + k) * pitch + (uint32_t)c0 * 8;
                if (d + n > V7_VRAM_BYTES || (from && s + n > V7_VRAM_BYTES)) {
                    break;
                }
                if (from) {
                    memmove(v + d, v + s, n);
                } else {
                    memset(v + d, attr_v, n);
                }
            }
            continue;
        }
#endif
        if (kind() == K_PLANAR || kind() == K_PLANAR1) {
            uint32_t bpl = (uint32_t)bytes_per_line();
            for (int k = 0; k < h; k++) {
                uint32_t d = (page_base(page) + (uint32_t)(r * h + k) * bpl + (uint32_t)c0) & planes_mask();
                uint32_t n = (uint32_t)(c1 - c0 + 1);
                if (from) {
                    uint32_t s = (page_base(page) + (uint32_t)(src * h + k) * bpl + (uint32_t)c0) & planes_mask();
                    memmove(v + d * 4, v + s * 4, n * 4);
                } else {
                    for (uint32_t j = 0; j < n; j++) {
                        for (int p = 0; p < 4; p++) {
                            v[(d + j) * 4 + p] = ((attr_v >> p) & 1) ? 0xFF : 0x00;
                        }
                    }
                }
            }
            continue;
        }
        if (kind() == K_256) {
            for (int k = 0; k < 8; k++) {
                uint32_t d = (uint32_t)(r * 8 + k) * 320 + (uint32_t)c0 * 8;
                uint32_t n = (uint32_t)(c1 - c0 + 1) * 8;
                if (from) {
                    memmove(v + d, v + (uint32_t)(src * 8 + k) * 320 + (uint32_t)c0 * 8, n);
                } else {
                    memset(v + d, attr_v, n);
                }
            }
            continue;
        }
        int bpc = kind() == K_CGA2 ? 1 : 2;     /* the CGA modes: through the card */
        for (int k = 0; k < 8; k++) {
            for (int j = c0 * bpc; j < (c1 + 1) * bpc; j++) {
                cga_put(cga_line(r * 8 + k) + (uint32_t)j, from ? cga_get(cga_line(src * 8 + k) + (uint32_t)j) : attr_v);
            }
        }
    }
}

/* ---- Characters ---- */

static void write_chars(int page, uint8_t ch, uint8_t attr_v, bool with_attr, int count)
{
    uint16_t pos = bda16(0x50 + page * 2);
    int row = pos >> 8, col = pos & 0xFF;
    int cols = text_mode() ? columns() : (kind() == K_256 || kind() == K_CGA4 ? 40 : columns());
    for (int i = 0; i < count; i++) {
        int c = col + i, r = row + c / cols;
        c %= cols;
        if (r >= rows()) {
            break;
        }
        if (text_mode()) {
            cell_write(cell_offset(page, r, c), ch | (attr_v << 8), with_attr);
        } else {
            gfx_char(page, r, c, ch, attr_v);
        }
    }
}

static void tty(uint8_t ch, uint8_t color, bool write)
{
    int page = *bda(0x62);
    uint16_t pos = bda16(0x50 + page * 2);
    int row = pos >> 8, col = pos & 0xFF;
    int cols = text_mode() ? columns() : (kind() == K_256 || kind() == K_CGA4 ? 40 : columns());
    switch (write ? ch : 0xFF) {
    case 0x07:
        speaker_beep(pc_screen_hz() / 4);
        return;
    case 0x08:
        if (col > 0) {
            col--;
        }
        break;
    case 0x0A:
        row++;
        break;
    case 0x0D:
        col = 0;
        break;
    default:
        if (write) {
            if (text_mode()) {
                cell_write(cell_offset(page, row, col), ch, false);
            } else {
                gfx_char(page, row, col, ch, color);
            }
        }
        if (++col >= cols) {
            col = 0;
            row++;
        }
        break;
    }
    if (row >= rows()) {
        row = rows() - 1;
        uint8_t attr_v = text_mode() ? (uint8_t)(cell_read(cell_offset(page, row, col)) >> 8) : 0;
        scroll(true, 1, attr_v, 0, 0, rows() - 1, cols - 1);
    }
    set_cursor(page, row, col);
}

void bios_vga_teletype(uint8_t ch, uint8_t color)
{
    tty(ch, color, true);
}

static void write_string(x86_t *c)
{
    uint8_t flags = R_AL(c), page = R_BH(c), attr_v = R_BL(c);
    uint16_t count = X86_REG16(c, X86_CX);
    uint16_t saved = bda16(0x50 + page * 2);
    uint32_t src = c->seg[X86_ES].base + X86_REG16(c, X86_BP);
    set_cursor(page, R_DH(c), R_DL(c));
    int active = *bda(0x62);
    *bda(0x62) = page;
    for (uint16_t i = 0; i < count; i++) {
        uint8_t ch = x86_read8(c, src++);
        if (flags & 2) {
            attr_v = x86_read8(c, src++);
        }
        if (ch == 0x07 || ch == 0x08 || ch == 0x0A || ch == 0x0D) {
            tty(ch, attr_v, true);
            continue;
        }
        write_chars(page, ch, attr_v, true, 1);
        tty(ch, attr_v, false);
    }
    *bda(0x62) = (uint8_t)active;
    if (!(flags & 1)) {
        set_bda16(0x50 + page * 2, saved);
        update_cursor(page);
    }
}

/* ---- AH=10h: the palette and the DAC ---- */

static void palette(x86_t *c)
{
    uint8_t al = R_AL(c), bh = R_BH(c), bl = R_BL(c);
    uint32_t es = c->seg[X86_ES].base;
    const vga_regs_t *r = vga_regs();
    switch (al) {
    case 0x00:
        if (bl < 16) {
            attr(bl, bh);
        }
        break;
    case 0x01:
        attr(0x11, bh);
        break;
    case 0x02:
        for (int i = 0; i < 16; i++) {
            attr(i, x86_read8(c, es + X86_REG16(c, X86_DX) + (uint32_t)i));
        }
        attr(0x11, x86_read8(c, es + X86_REG16(c, X86_DX) + 16u));
        break;
    case 0x03:                      /* bit 7: blinking (1) or bright backgrounds */
        attr(0x10, (uint8_t)((r->attr[0x10] & ~0x08) | ((bl & 1) ? 0x08 : 0)));
        *bda(0x65) = (uint8_t)((*bda(0x65) & ~0x20) | ((bl & 1) ? 0x20 : 0));
        break;
    case 0x07:
        if (is_vga() && bl < 21) {
            R_BH(c) = r->attr[bl];
        }
        break;
    case 0x08:
        if (is_vga()) {
            R_BH(c) = r->attr[0x11];
        }
        break;
    case 0x09:
        if (is_vga()) {
            for (int i = 0; i < 17; i++) {
                x86_write8(c, es + X86_REG16(c, X86_DX) + (uint32_t)i, r->attr[i < 16 ? i : 0x11]);
            }
        }
        break;
    case 0x10:
        set_dac(X86_REG16(c, X86_BX) & 0xFF, R_DH(c), R_CH(c), R_CL(c));
        break;
    case 0x12:
        for (uint16_t i = 0; i < X86_REG16(c, X86_CX); i++) {
            uint32_t a = es + X86_REG16(c, X86_DX) + i * 3u;
            set_dac((X86_REG16(c, X86_BX) + i) & 0xFF, x86_read8(c, a), x86_read8(c, a + 1), x86_read8(c, a + 2));
        }
        break;
    case 0x13:                      /* the colour page: attribute mode bit 7, colour select */
        if (bl == 0) {
            attr(0x10, (uint8_t)((r->attr[0x10] & ~0x80) | ((bh & 1) ? 0x80 : 0)));
        } else {
            attr(0x14, (r->attr[0x10] & 0x80) ? (uint8_t)(bh & 0x0F) : (uint8_t)((bh & 3) << 2));
        }
        break;
    case 0x15:
        R_DH(c) = r->dac[X86_REG16(c, X86_BX) & 0xFF][0];
        R_CH(c) = r->dac[X86_REG16(c, X86_BX) & 0xFF][1];
        R_CL(c) = r->dac[X86_REG16(c, X86_BX) & 0xFF][2];
        break;
    case 0x17:
        for (uint16_t i = 0; i < X86_REG16(c, X86_CX); i++) {
            uint32_t a = es + X86_REG16(c, X86_DX) + i * 3u;
            const uint8_t *d = r->dac[(X86_REG16(c, X86_BX) + i) & 0xFF];
            x86_write8(c, a, d[0]);
            x86_write8(c, a + 1, d[1]);
            x86_write8(c, a + 2, d[2]);
        }
        break;
    case 0x1A:
        R_BL(c) = (uint8_t)((r->attr[0x10] >> 7) & 1);
        R_BH(c) = (r->attr[0x10] & 0x80) ? (uint8_t)(r->attr[0x14] & 0x0F) : (uint8_t)((r->attr[0x14] >> 2) & 3);
        break;
    case 0x1B:                      /* sum to greys */
        for (uint16_t i = 0; i < X86_REG16(c, X86_CX); i++) {
            const uint8_t *d = r->dac[(X86_REG16(c, X86_BX) + i) & 0xFF];
            uint8_t g = (uint8_t)((d[0] * 30 + d[1] * 59 + d[2] * 11 + 50) / 100);
            set_dac((X86_REG16(c, X86_BX) + i) & 0xFF, g, g, g);
        }
        break;
    default:
        break;
    }
}

/* ---- AH=11h: the character generator ---- */

static void character_generator(x86_t *c)
{
    uint8_t al = R_AL(c), bl = R_BL(c), bh = R_BH(c);
    bool set_mode = al >= 0x10 && al < 0x20;
    int height = 0;
    switch (al & 0xEF) {
    case 0x00: {                    /* a user font: ES:BP, CX characters from DX, BH rows, block BL */
        int count = X86_REG16(c, X86_CX) > 256 ? 256 : X86_REG16(c, X86_CX);
        uint32_t src = c->seg[X86_ES].base + X86_REG16(c, X86_BP);
        int h = bh ? bh : 16;
        if (h > 32) {
            return;
        }
        if (s_log.on) {
            load_font_from(c->seg[X86_ES].sel, X86_REG16(c, X86_BP), NULL, X86_REG16(c, X86_DX) & 0xFF, count, h, bl & 7);
        } else {
            for (int ch = 0; ch < count; ch++) {
                uint8_t glyph[32];
                for (int row = 0; row < h; row++) {
                    glyph[row] = x86_read8(c, src + (uint32_t)(ch * h + row));
                }
                load_font(glyph, (X86_REG16(c, X86_DX) + ch) & 0xFF, 1, h, bl & 7);
            }
        }
        height = h;
        break;
    }
    case 0x01:
        load_font_from(0xC000, ROM_FONT14, rom_font(14), 0, 256, 14, bl & 7);
        height = 14;
        break;
    case 0x02:
        load_font_from(0xC000, ROM_FONT8, rom_font(8), 0, 256, 8, bl & 7);
        height = 8;
        break;
    case 0x03:                      /* the block specifier: the character map select register */
        seq(3, bl);
        break;
    case 0x04:
        if (is_vga()) {
            load_font_from(0xC000, ROM_FONT16, rom_font(16), 0, 256, 16, bl & 7);
            height = 16;
        }
        break;
    case 0x20:                      /* INT 1Fh: ES:BP */
        put_vector(0x1F, c->seg[X86_ES].sel, X86_REG16(c, X86_BP));
        return;
    case 0x21: case 0x22: case 0x23: case 0x24: {   /* INT 43h: user, 8x14, 8x8, 8x16 */
        static const uint16_t offs[4] = { 0, ROM_FONT14, ROM_FONT8, ROM_FONT16 };
        if (al == 0x21) {
            put_vector(0x43, c->seg[X86_ES].sel, X86_REG16(c, X86_BP));
            set_bda16(0x85, X86_REG16(c, X86_CX));
        } else {
            put_vector(0x43, 0xC000, offs[al - 0x21]);
            set_bda16(0x85, al == 0x22 ? 14 : al == 0x23 ? 8 : 16);
        }
        int lines = bl == 1 ? 14 : bl == 2 ? 25 : bl == 3 ? 43 : R_DL(c);
        *bda(0x84) = (uint8_t)(lines - 1);
        return;
    }
    case 0x30: {                    /* the fonts' addresses: ES:BP, CX the height, DL the rows */
        uint16_t seg = 0xC000, off = 0;
        switch (bh) {
        case 0: off = (uint16_t)(pc.ram[0x7C] | pc.ram[0x7D] << 8);
                seg = (uint16_t)(pc.ram[0x7E] | pc.ram[0x7F] << 8); break;
        case 1: off = (uint16_t)(pc.ram[0x10C] | pc.ram[0x10D] << 8);
                seg = (uint16_t)(pc.ram[0x10E] | pc.ram[0x10F] << 8); break;
        case 2: off = ROM_FONT14; break;
        case 3: off = ROM_FONT8; break;
        case 4: off = ROM_FONT8 + 128 * 8; break;
        case 5: off = ROM_ALT; break;
        case 6: off = is_vga() ? ROM_FONT16 : ROM_FONT14; break;
        case 7: off = ROM_ALT; break;
        default: break;
        }
        x86_load_seg(c, X86_ES, seg);
        X86_REG16(c, X86_BP) = off;
        X86_REG16(c, X86_CX) = (uint16_t)char_height();
        R_DL(c) = (uint8_t)(rows() - 1);
        return;
    }
    default:
        return;
    }
    if (set_mode && height) {
        /* the text mode's rows follow the font's height */
        int lines = bda16(0x85) * rows();
        int r = lines / height;
        crtc(9, (uint8_t)((vga_regs()->crtc[9] & 0xE0) | (height - 1)));
        crtc(10, (uint8_t)(height - 2));
        crtc(11, (uint8_t)(height - 1));
        crtc(0x14, (uint8_t)(height - 1));
        set_bda16(0x85, (uint16_t)height);
        *bda(0x84) = (uint8_t)(r - 1);
        set_bda16(0x4C, (uint16_t)(((r * columns() * 2) + 0xFF) & ~0xFF));
        set_bda16(0x60, (uint16_t)((height - 2) << 8 | (height - 1)));
    }
}

/* ---- AH=1Bh: the state, AH=1Ch: save and restore ---- */

static void state(x86_t *c)
{
    uint32_t d = c->seg[X86_ES].base + X86_REG16(c, X86_DI);
    uint8_t t[64];
    memset(t, 0, sizeof(t));
    t[0] = (uint8_t)ROM_STATIC;
    t[1] = (uint8_t)(ROM_STATIC >> 8);
    t[2] = 0x00;
    t[3] = 0xC0;
    t[4] = (uint8_t)mode();
    t[5] = (uint8_t)columns();
    t[7] = (uint8_t)bda16(0x4C);
    t[8] = (uint8_t)(bda16(0x4C) >> 8);
    t[9] = (uint8_t)bda16(0x4E);
    t[10] = (uint8_t)(bda16(0x4E) >> 8);
    memcpy(t + 11, bda(0x50), 16);
    t[27] = *bda(0x61);
    t[28] = *bda(0x60);
    t[29] = *bda(0x62);
    t[30] = (uint8_t)crtc_port();
    t[31] = (uint8_t)(crtc_port() >> 8);
    t[32] = *bda(0x65);
    t[33] = *bda(0x66);
    t[34] = (uint8_t)rows();
    t[35] = (uint8_t)char_height();
    t[37] = 0x08;                   /* VGA, analog colour */
    int colours = kind() == K_256 || kind() == K_V7_256 ? 256 : kind() == K_CGA4 ? 4
                  : kind() == K_CGA2 || kind() == K_PLANAR1 ? 2 : 16;
    t[39] = (uint8_t)colours;
    t[40] = (uint8_t)(colours >> 8);
    t[41] = text_mode() ? 8 : 1;
    t[42] = (uint8_t)(char_height() == 16 && text_mode() ? 2 : char_height() == 14 ? 1 : 0);
    t[49] = 0x03;                   /* 256 KB */
    for (int i = 0; i < 64; i++) {
        x86_write8(c, d + (uint32_t)i, t[i]);
    }
    R_AL(c) = 0x1B;
}

/* The registers back from a saved copy */
static void restore_regs(const vga_regs_t *r)
{
    port_out(0x3C2, r->misc);
    for (int i = 1; i < 5; i++) {
        seq(i, r->seq[i]);
    }
    crtc(0x11, 0);
    for (int i = 0; i < 25; i++) {
        crtc(i, r->crtc[i]);
    }
    for (int i = 0; i < 21; i++) {
        attr(i, r->attr[i]);
    }
    for (int i = 0; i < 9; i++) {
        gc(i, r->gc[i]);
    }
    for (int i = 0; i < 256; i++) {
        set_dac(i, r->dac[i][0], r->dac[i][1], r->dac[i][2]);
    }
    port_out(0x3C6, r->pel_mask);
}

static void save_restore(x86_t *c)
{
    uint32_t b = c->seg[X86_ES].base + X86_REG16(c, X86_BX);
    vga_regs_t r;
    switch (R_AL(c)) {
    case 0x00:
        X86_REG16(c, X86_BX) = (uint16_t)((sizeof(vga_regs_t) + 63) / 64);
        break;
    case 0x01:
        r = *vga_regs();
        for (uint32_t i = 0; i < sizeof(r); i++) {
            x86_write8(c, b + i, ((const uint8_t *)&r)[i]);
        }
        break;
    case 0x02:
        for (uint32_t i = 0; i < sizeof(r); i++) {
            ((uint8_t *)&r)[i] = x86_read8(c, b + i);
        }
        restore_regs(&r);
        break;
    default:
        return;
    }
    R_AL(c) = 0x1C;
}

#if PC_V7
/* ---- AH=6Fh: the Video Seven's functions ---- */

static void v7_functions(x86_t *c)
{
    switch (R_AL(c)) {
    case 0x00:                      /* inquire: 'V7' */
        X86_REG16(c, X86_BX) = 0x5637;
        break;
    case 0x01: {                    /* information: the input status, low resolution; colour */
        uint8_t st = port_in((uint16_t)(crtc_port() + 6));
        R_AL(c) = 0;
        R_AH(c) = (uint8_t)((st & 0x0F) | (mode_height() <= 200 ? 0x10 : 0));
        break;
    }
    case 0x04:                      /* the mode, its columns and rows or pixels */
        R_AL(c) = (uint8_t)mode();
        X86_REG16(c, X86_BX) = (uint16_t)(text_mode() ? columns() : mode_width());
        X86_REG16(c, X86_CX) = (uint16_t)(text_mode() ? rows() : mode_height());
        break;
    case 0x05:
        bios_vga_mode(R_BL(c));
        break;
    case 0x06:                      /* autoswitching: none to select */
        break;
    case 0x07:                      /* its memory: 4 x 256 KB of DRAM; the chip (SR8Fh, SR8Eh) */
        R_AL(c) = 0x6F;
        R_AH(c) = 0x04;
        R_BH(c) = 0x71;
        R_BL(c) = 0x52;
        X86_REG16(c, X86_CX) = 0;
        break;
    default:
        R_AH(c) = 0x02;
        break;
    }
}

/* ---- AH=4Fh: VESA's BIOS extension (VBE 1.2) on the Video Seven ----
 *
 * Modes 100h-105h and 108h-10Ah its own (s_vesa); one window (A) of 64 KB
 * at A000h (B800h in text), 64 KB a step: the 256-colour modes' pages (SRF9
 * bit 0, the misc register's bit 5, the banks of SRF6), the planar modes'
 * banks; the window function in the ROM calls 4F05h. 4F04h keeps the
 * registers (the extension registers too), 4F06h the line's length, 4F07h
 * the display's start.
 */
static int vesa_mode_of(uint16_t vesa)
{
    for (int i = 0; i < COUNT(s_vesa); i++) {
        if (s_vesa[i].vesa == vesa) {
            return s_vesa[i].mode;
        }
    }
    return -1;
}

static void put16(uint8_t *b, int at, uint16_t w)
{
    b[at] = (uint8_t)w;
    b[at + 1] = (uint8_t)(w >> 8);
}

static void put32(uint8_t *b, int at, uint32_t d)
{
    put16(b, at, (uint16_t)d);
    put16(b, at + 2, (uint16_t)(d >> 16));
}

#define VESA_LFB_BASE   0xE0000000u
static bool s_vesa_lfb;

static void put_block(x86_t *c, const uint8_t *b, int n)
{
    uint32_t d = c->seg[X86_ES].base + X86_REG16(c, X86_DI);
    for (int i = 0; i < n; i++) {
        x86_write8(c, d + (uint32_t)i, b[i]);
    }
}

static uint8_t ext_in(uint8_t i)
{
    port_out(0x3C4, i);
    return port_in(0x3C5);
}

static void vesa_window(int pos)
{
    seq(0x06, 0xEA);
    const vga_regs_t *r = vga_regs();
    int b = pos;
    if (kind() == K_V7_256) {
        seq(0xF9, (uint8_t)(pos & 1));
        port_out(0x3C2, (uint8_t)((r->misc & ~0x20) | ((pos & 2) ? 0x20 : 0)));
        b = pos >> 2;
    }
    b &= 3;
    seq(0xF6, (uint8_t)((r->xf6 & 0xF0) | b << 2 | b));
}

static int vesa_window_get(void)
{
    seq(0x06, 0xEA);
    const vga_regs_t *r = vga_regs();
    int b = r->xf6 & 3;
    if (kind() == K_V7_256) {
        return b << 2 | ((r->misc & 0x20) ? 2 : 0) | (ext_in(0xF9) & 1);
    }
    return b;
}

static bool vesa_mode_info(x86_t *c, uint16_t vesa)
{
    int m = vesa_mode_of(vesa & 0x1FF);
    const v7_params_t *x = m >= 0 ? v7_params(m) : NULL;
    if (x == NULL) {
        return false;
    }
    const params_t *p = &x->p;
    bool text = m < 0x60, c256 = m >= 0x66;
    int w = p->cols * 8, h = (p->rows1 + 1) * p->height;
    int pitch = text ? p->cols * 2 : c256 ? p->crtc[0x13] * 8 : p->cols;
    uint32_t image = text ? (uint32_t)pitch * (p->rows1 + 1u) : (uint32_t)pitch * (uint32_t)h;
    uint32_t room = text ? 0x8000u : c256 ? V7_VRAM_BYTES : 0x40000u;
    uint8_t b[256];
    memset(b, 0, sizeof(b));
    bool lfb = c256 && X86_BUS32(pc.cfg.cpu);
    put16(b, 0, text ? 0x000F : lfb ? 0x009F : 0x001F); /* bit 7: LFB supported */
    b[2] = 0x07;                                /* window A: there, read, written; no B */
    put16(b, 4, 64);                            /* its steps and size, KB */
    put16(b, 6, 64);
    put16(b, 8, text ? 0xB800 : 0xA000);
    put16(b, 12, ROM_VESA_WIN);
    put16(b, 14, 0xC000);
    put16(b, 16, (uint16_t)pitch);
    put16(b, 18, (uint16_t)(text ? p->cols : w));
    put16(b, 20, (uint16_t)(text ? p->rows1 + 1 : h));
    b[22] = 8;
    b[23] = p->height;
    b[24] = c256 ? 1 : 4;                       /* planes */
    b[25] = c256 ? 8 : 4;                       /* bits a pixel */
    b[26] = 1;                                  /* banks */
    b[27] = text ? 0 : c256 ? 4 : 3;            /* text, packed pixels, planar */
    b[29] = (uint8_t)(image ? room / image - 1 : 0);    /* more pages */
    b[30] = 1;
    if (lfb) {
        put32(b, 40, VESA_LFB_BASE);            /* PhysBasePtr */
        put32(b, 44, image < room ? image : 0); /* OffScreenMemOffset */
        put16(b, 48, image < room ? (uint16_t)((room - image) >> 10) : 0);
    }
    put_block(c, b, 256);
    return true;
}

/* The registers (the VGA's, then SRA4h, F6h, F8h, F9h, FCh, FFh) */
#define VESA_STATE  ((int)sizeof(vga_regs_t) + 6)
static const uint8_t s_vesa_ext[6] = { 0xA4, 0xF6, 0xF8, 0xF9, 0xFC, 0xFF };

static void vesa_state(x86_t *c)
{
    uint32_t b = c->seg[X86_ES].base + X86_REG16(c, X86_BX);
    vga_regs_t r;
    switch (R_DL(c)) {
    case 0x00:
        X86_REG16(c, X86_BX) = (uint16_t)((VESA_STATE + 63) / 64);
        break;
    case 0x01:
        r = *vga_regs();
        for (uint32_t i = 0; i < sizeof(r); i++) {
            x86_write8(c, b + i, ((const uint8_t *)&r)[i]);
        }
        seq(0x06, 0xEA);
        for (int i = 0; i < 6; i++) {
            x86_write8(c, b + sizeof(r) + (uint32_t)i, ext_in(s_vesa_ext[i]));
        }
        break;
    case 0x02:
        for (uint32_t i = 0; i < sizeof(r); i++) {
            ((uint8_t *)&r)[i] = x86_read8(c, b + i);
        }
        seq(0x06, 0xEA);
        for (int i = 0; i < 6; i++) {
            seq(s_vesa_ext[i], x86_read8(c, b + sizeof(r) + (uint32_t)i));
        }
        restore_regs(&r);
        break;
    default:
        X86_REG16(c, X86_AX) = 0x014F;
        return;
    }
    X86_REG16(c, X86_AX) = 0x004F;
}

static void vesa(x86_t *c)
{
    uint16_t ok = 0x004F, failed = 0x014F;
    switch (R_AL(c)) {
    case 0x00: {                    /* the card */
        uint32_t dst = c->seg[X86_ES].base + X86_REG16(c, X86_DI);
        bool vbe2 = X86_BUS32(pc.cfg.cpu) && x86_read8(c, dst) == 'V' && x86_read8(c, dst + 1) == 'B' &&
                    x86_read8(c, dst + 2) == 'E' && x86_read8(c, dst + 3) == '2';
        uint8_t b[512];
        memset(b, 0, sizeof(b));
        memcpy(b, "VESA", 4);
        put16(b, 4, X86_BUS32(pc.cfg.cpu) ? 0x0200 : 0x0102);
        put16(b, 6, ROM_VESA_OEM);
        put16(b, 8, 0xC000);
        put16(b, 14, ROM_VESA_MODES);
        put16(b, 16, 0xC000);
        put16(b, 18, (uint16_t)(V7_VRAM_BYTES >> 16));
        put_block(c, b, vbe2 ? 512 : 256);
        X86_REG16(c, X86_AX) = ok;
        break;
    }
    case 0x01:
        X86_REG16(c, X86_AX) = vesa_mode_info(c, X86_REG16(c, X86_CX)) ? ok : failed;
        break;
    case 0x02: {
        uint16_t bx = X86_REG16(c, X86_BX), want = bx & 0x3FFF;
        bool want_lfb = (bx & 0x4000) != 0;
        int m = want < 0x100 ? want : vesa_mode_of(want);
        bool can_lfb = m >= 0x66 && X86_BUS32(pc.cfg.cpu);
        if (m < 0 || (want_lfb && !can_lfb) || (want >= 0x100 && !v7_params(m))) {
            X86_REG16(c, X86_AX) = failed;
            break;
        }
        s_vesa_lfb = want_lfb;
        bios_vga_mode(m | ((bx & 0x8000) ? 0x80 : 0));
        X86_REG16(c, X86_AX) = ok;
        break;
    }
    case 0x03: {
        uint16_t m = (uint16_t)mode();
        for (int i = 0; i < COUNT(s_vesa); i++) {
            if (s_vesa[i].mode == m) {
                m = s_vesa[i].vesa;
            }
        }
        if (s_vesa_lfb && m >= 0x100) {
            m |= 0x4000;
        }
        X86_REG16(c, X86_BX) = m;
        X86_REG16(c, X86_AX) = ok;
        break;
    }
    case 0x04:
        vesa_state(c);
        break;
    case 0x05:
        if (R_BL(c) != 0 || R_BH(c) > 1) {
            X86_REG16(c, X86_AX) = failed;
        } else if (R_BH(c) == 0) {
            vesa_window(X86_REG16(c, X86_DX));
            X86_REG16(c, X86_AX) = ok;
        } else {
            X86_REG16(c, X86_DX) = (uint16_t)vesa_window_get();
            X86_REG16(c, X86_AX) = ok;
        }
        break;
    case 0x06: {                    /* the line's length: CX pixels (BL 0), or as it is (1) */
        bool c256 = kind() == K_V7_256;
        if (text_mode() || R_BL(c) > 1) {
            X86_REG16(c, X86_AX) = failed;
            break;
        }
        if (R_BL(c) == 0) {
            int units = c256 ? X86_REG16(c, X86_CX) / 8 : X86_REG16(c, X86_CX) / 16;
            crtc(0x13, (uint8_t)(units > 255 ? 255 : units));
        }
        uint32_t pitch = c256 ? v7_pitch() : (uint32_t)vga_regs()->crtc[0x13] * 2u;
        uint32_t lines = pitch ? (c256 ? V7_VRAM_BYTES : 0x40000u) / pitch : 0;    /* (a plane's 256 KB) */
        X86_REG16(c, X86_BX) = (uint16_t)pitch;
        X86_REG16(c, X86_CX) = (uint16_t)(c256 ? pitch : pitch * 8);
        X86_REG16(c, X86_DX) = (uint16_t)(lines > 0xFFFF ? 0xFFFF : lines);
        X86_REG16(c, X86_AX) = ok;
        break;
    }
    case 0x07: {                    /* the display's start: pixel CX of line DX (BL 0), or as it is (1) */
        bool c256 = kind() == K_V7_256;
        const vga_regs_t *r = vga_regs();
        if (text_mode() || R_BH(c) != 0 || R_BL(c) > 1) {
            X86_REG16(c, X86_AX) = failed;
            break;
        }
        uint32_t pitch = c256 ? v7_pitch() : (uint32_t)r->crtc[0x13] * 2u;
        if (R_BL(c) == 0) {
            uint32_t x = X86_REG16(c, X86_CX), y = X86_REG16(c, X86_DX);
            uint32_t at = c256 ? y * pitch + x : y * pitch + x / 8;     /* bytes */
            uint32_t units = c256 ? at / 4 : at;
            seq(0x06, 0xEA);
            seq(0xF6, (uint8_t)((r->xf6 & ~0x30) | ((units >> 16) & 3) << 4));
            crtc(0x0C, (uint8_t)(units >> 8));
            crtc(0x0D, (uint8_t)units);
            attr(0x13, (uint8_t)(c256 ? (at & 3) * 2 : x & 7));
        } else {
            uint32_t units = (uint32_t)((r->xf6 >> 4) & 3) << 16 | (uint32_t)r->crtc[0x0C] << 8 | r->crtc[0x0D];
            uint32_t at = c256 ? units * 4 + ((r->attr[0x13] & 7) >> 1) : units;
            X86_REG16(c, X86_CX) = (uint16_t)(c256 ? at % pitch : (at % pitch) * 8 + (r->attr[0x13] & 7));
            X86_REG16(c, X86_DX) = (uint16_t)(at / pitch);
            R_BH(c) = 0;
        }
        X86_REG16(c, X86_AX) = ok;
        break;
    }
    default:
        break;
    }
}
#endif

/* ---- INT 10h ---- */

void bios_vga_int10(x86_t *c)
{
    uint8_t ah = R_AH(c), al = R_AL(c), bh = R_BH(c), bl = R_BL(c);
    int page = bh & 7;
    switch (ah) {
    case 0x00:
        bios_vga_mode(al);
        break;
    case 0x01: {
        uint16_t lines = X86_REG16(c, X86_CX);
        set_bda16(0x60, lines);
        if (cursor_emulation() && text_mode()) {
            lines = cursor_emulated(lines, char_height());
        }
        crtc(10, (uint8_t)(lines >> 8));
        crtc(11, (uint8_t)lines);
        break;
    }
    case 0x02:
        set_cursor(page, R_DH(c), R_DL(c));
        break;
    case 0x03:
        X86_REG16(c, X86_DX) = bda16(0x50 + page * 2);
        X86_REG16(c, X86_CX) = bda16(0x60);
        break;
    case 0x04:
        R_AH(c) = 0;
        break;
    case 0x05: {
        int pages = text_mode() ? 8 : (int)((kind() == K_256 || !bda16(0x4C)) ? 1 : 0x10000 / bda16(0x4C));
        if (al < pages) {
            *bda(0x62) = al;
            uint16_t start = (uint16_t)(al * bda16(0x4C));
            set_bda16(0x4E, start);
            uint16_t ma = text_mode() ? (uint16_t)(start >> 1) : start;
            crtc(12, (uint8_t)(ma >> 8));
            crtc(13, (uint8_t)ma);
            update_cursor(al);
        }
        break;
    }
    case 0x06:
    case 0x07:
        scroll(ah == 0x06, al, bh, R_CH(c), R_CL(c), R_DH(c), R_DL(c));
        break;
    case 0x08:
        if (text_mode()) {
            uint16_t pos = bda16(0x50 + page * 2);
            X86_REG16(c, X86_AX) = cell_read(cell_offset(page, pos >> 8, pos & 0xFF));
        } else {
            uint16_t pos = bda16(0x50 + page * 2);
            R_AL(c) = gfx_read_char(page, pos >> 8, pos & 0xFF);
            R_AH(c) = 0;
        }
        break;
    case 0x09:
    case 0x0A:
        write_chars(page, al, bl, ah == 0x09 || !text_mode(), X86_REG16(c, X86_CX));
        break;
    case 0x0B: {                    /* the CGA's colour select (its 3D9 kept in 40:66) */
        uint8_t sel = *bda(0x66);
        if (bh == 0) {
            sel = (uint8_t)((sel & 0xE0) | (bl & 0x1F));    /* background/border, the intensity */
        } else {
            sel = (uint8_t)((sel & ~0x20) | ((bl & 1) ? 0x20 : 0));
        }
        *bda(0x66) = sel;
        uint8_t back = (uint8_t)((sel & 7) | ((sel & 8) ? 0x10 : 0));
        attr(0x11, back);
        if (!text_mode()) {
            attr(0, back);
        }
        if (kind() == K_CGA4) {
            uint8_t first = (sel & 0x20) ? 3 : 2, bright = (sel & 0x10) ? 0x10 : 0;
            for (int i = 0; i < 3; i++) {
                attr(1 + i, (uint8_t)((first + i * 2) | bright));
            }
        }
        break;
    }
    case 0x0C:
        if (!text_mode()) {
            pixel_write(page, X86_REG16(c, X86_CX), X86_REG16(c, X86_DX), al);
        }
        break;
    case 0x0D:
        R_AL(c) = text_mode() ? 0 : pixel_read(page, X86_REG16(c, X86_CX), X86_REG16(c, X86_DX));
        break;
    case 0x0E:
        tty(al, bl, true);
        break;
    case 0x0F:
        R_AL(c) = (uint8_t)(mode() | (*bda(0x87) & 0x80));
        R_AH(c) = (uint8_t)columns();
        R_BH(c) = *bda(0x62);
        break;
    case 0x10:
        palette(c);
        break;
    case 0x11:
        character_generator(c);
        break;
    case 0x12:
        switch (bl) {
        case 0x10:                  /* the card: colour, 256 KB, its switches */
            R_BH(c) = 0;
            R_BL(c) = 3;
            R_CH(c) = 0;
            R_CL(c) = 0x09;
            break;
        case 0x30:
            if (is_vga() && al <= 2) {
                s_scan_lines = al;
                R_AL(c) = 0x12;
            }
            break;
        case 0x34:                  /* the cursor emulation: AL 0 on, 1 off */
            if (al <= 1) {
                *bda(0x87) = (uint8_t)((*bda(0x87) & ~0x01) | al);
            }
            R_AL(c) = 0x12;
            break;
        case 0x20: case 0x31: case 0x32: case 0x33: case 0x35: case 0x36:
            R_AL(c) = 0x12;
            break;
        default:
            break;
        }
        break;
    case 0x13:
        write_string(c);
        break;
    case 0x1A:
        if (is_vga()) {
            if (al == 0) {
                X86_REG16(c, X86_BX) = 0x0008;    /* VGA with an analog colour display */
            }
            R_AL(c) = 0x1A;
        }
        break;
    case 0x1B:
        if (is_vga()) {
            state(c);
        }
        break;
    case 0x1C:
        if (is_vga()) {
            save_restore(c);
        }
        break;
#if PC_V7
    case 0x4F:
        if (pc.cfg.svga) {
            vesa(c);
        }
        break;
    case 0x6F:
        if (pc.cfg.svga) {
            v7_functions(c);
        }
        break;
#endif
    default:
        break;
    }
}
