/*
 * The video card's common side: the frame's timing (the 6845's totals at
 * the card's dot clock), where the beam is, and the pictures the presenter
 * draws
 *
 * At each frame's end the registers are noted and the card's memory is
 * copied on another task (pc_copy_picture(): the presenter draws some
 * frames later, by when a program may have changed the memory), with a
 * hash of what's drawn as the signature. Three copies, as esp32arc's: the
 * presenter's, the last one copied, the next one.
 */
#include <stdlib.h>
#include "video.h"

adapter_t adapter;

static const card_t *s_card;
static geometry_t s_geo;
static bool s_geo_dirty;
static uint32_t s_frame_whole, s_frame_frac, s_frame_acc;
static uint32_t s_dots_per_clk;     /* 16.16 */

typedef struct {
    picture_t pic;
    uint8_t *data;
} frame_t;

/* The pictures (in PSRAM: with the EGA's and VGA's registers they're too
 * big for the S3's internal RAM): this frame's, the three copies, drawing's
 * own with the changes applied
 */
static struct {
    picture_t now;
    frame_t frames[3];
    picture_t at;
} *s_pics;
#define s_now       (s_pics->now)
#define s_frames    (s_pics->frames)
static adapter_t s_base;            /* the registers as this frame began */
static vga_regs_t s_base_vga;
static uint32_t s_frame_bytes;      /* each copy's room */
static int s_changes;
static change_t s_change[VIDEO_CHANGES];
#define LATEST(st)      ((st) & 3u)
#define PINNED(st)      (((st) >> 2) & 3u)
#define COPYING         0x10u
static uint32_t s_state;
static int s_copying;
static uint32_t s_taken;
static uint32_t s_since_taken, s_interval = 2 << 4;
static bool s_copied;

const uint16_t cga_rgb565[16] = {
    0x0000, 0x0015, 0x0540, 0x0555, 0xA800, 0xA815, 0xAAA0, 0xAD55,
    0x52AA, 0x52BF, 0x57EA, 0x57FF, 0xFAAA, 0xFABF, 0xFFEA, 0xFFFF,
};

/* ---- Timing ---- */

static void work_out_timing(void)
{
    s_card->geometry(&adapter, &s_geo);
    uint64_t num = (uint64_t)pc.cfg.cpu_hz * (uint32_t)s_geo.dots_line * (uint32_t)s_geo.lines;
    s_frame_whole = (uint32_t)(num / s_geo.dot_hz);
    s_frame_frac = (uint32_t)(((num % s_geo.dot_hz) << 32) / s_geo.dot_hz);
    s_dots_per_clk = (uint32_t)(((uint64_t)s_geo.dot_hz << 16) / pc.cfg.cpu_hz);
    s_geo_dirty = false;
}

void video_timing_changed(void)
{
    s_geo_dirty = true;
}

void video_changed(uint8_t reg, uint8_t index, uint8_t value)
{
    int line, dot, lines, dots;
    video_beam(&line, &dot, &lines, &dots);
    if (line < s_geo.height && s_changes < VIDEO_CHANGES) {
        s_change[s_changes].line = (uint16_t)line;
        s_change[s_changes].reg = reg;
        s_change[s_changes].index = index;
        s_change[s_changes].value = value;
        s_changes++;
    }
}

uint32_t video_frame_clocks(void)
{
    if (s_geo_dirty) {
        work_out_timing();
    }
    uint32_t before = s_frame_acc;
    s_frame_acc += s_frame_frac;
    return s_frame_whole + (s_frame_acc < before ? 1 : 0);
}

void video_beam(int *line, int *dot, int *lines, int *dots)
{
    if (s_geo_dirty) {
        work_out_timing();
    }
    uint64_t into = pc_now() - pc.frame_start;
    uint32_t d = (uint32_t)((into * s_dots_per_clk) >> 16);
    *line = (int)(d / (uint32_t)s_geo.dots_line);
    *dot = (int)(d % (uint32_t)s_geo.dots_line);
    *lines = s_geo.lines;
    *dots = s_geo.dots_line;
}

int pc_screen_hz(void)
{
    if (s_card == NULL || s_geo.lines == 0) {
        return 60;
    }
    /* The card's own rate, unclamped: the frames are this long whatever it
     * is (the cards' geometry() keeps it within ~9-470 Hz), and the runtime
     * works out the speed from it and paces by it without a speaker
     * (sdlpc). OS/2 1.1's EGA driver on the VGA runs at 101 Hz (EGA timings
     * on its 28 MHz clock): capped at 80, the page said 125% and sdlpc ran
     * the PC at 80%
     */
    uint32_t per_frame = (uint32_t)s_geo.dots_line * (uint32_t)s_geo.lines;
    int hz = (int)((s_geo.dot_hz + per_frame / 2) / per_frame);
    return hz > 0 ? hz : 60;
}

/* ---- The 6845 ---- */

uint8_t crtc_read(void)
{
    if (adapter.index >= 14 && adapter.index <= 17) {
        return adapter.crtc[adapter.index];
    }
    return 0;
}

void crtc_write(uint8_t v)
{
    if (adapter.index < 16) {
        adapter.crtc[adapter.index] = v;
        if (adapter.index <= 9) {
            video_timing_changed();
        }
    }
}

/* ---- Ports ---- */

bool video_in(uint16_t port, uint8_t *v)
{
    return s_card->in(port, v);
}

/* The card's memory callbacks, for pc.c's bus (NULL: none) */
uint8_t (*video_read_fn)(void *ctx, uint32_t addr);
void (*video_write_fn)(void *ctx, uint32_t addr, uint8_t v);

uint8_t video_mem_read(uint32_t addr)
{
    return video_read_fn ? video_read_fn(NULL, addr) : 0xFF;
}

void video_mem_write(uint32_t addr, uint8_t v)
{
    if (video_write_fn) {
        video_write_fn(NULL, addr, v);
    }
}

const card_t *video_card(void)
{
    return s_card;
}

static const card_t *card_of(pc_video_t type)
{
    switch (type) {
    case PC_HERCULES: return &herc_card;
    case PC_EGA: return &ega_card;
#if PC_V7
    case PC_VGA: return pc.cfg.svga ? &v7_card : &vga_card;
#else
    case PC_VGA: return &vga_card;
#endif
    default: return &cga_card;
    }
}

bool video_out(uint16_t port, uint8_t v)
{
    return s_card->out(port, v);
}

/* The colours the picture can show now (0xRRGGBB): the EGA's and VGA's
 * 16 attributes, the CGA's 16 in text, its background and palette in
 * 320 x 200, black and the foreground in 640 x 200; none for the MDA's
 */
int video_palette(uint32_t rgb[16])
{
    static const uint32_t irgb[16] = {
        0x000000, 0x0000AA, 0x00AA00, 0x00AAAA, 0xAA0000, 0xAA00AA, 0xAA5500, 0xAAAAAA,
        0x555555, 0x5555FF, 0x55FF55, 0x55FFFF, 0xFF5555, 0xFF55FF, 0xFFFF55, 0xFFFFFF,
    };
    if (s_card == NULL) {
        return 0;
    }
    switch (pc.cfg.video) {
    case PC_EGA:
    case PC_VGA:
        return vga_palette(rgb);
    case PC_CGA:
        if (!(adapter.mode & 0x02)) {
            memcpy(rgb, irgb, sizeof(irgb));
            return 16;
        }
        rgb[0] = (adapter.mode & 0x10) ? 0 : irgb[adapter.color & 15];
        if (adapter.mode & 0x10) {
            rgb[1] = irgb[adapter.color & 15];
            return 2;
        } else {
            static const uint8_t pals[3][3] = { { 2, 4, 6 }, { 3, 5, 7 }, { 3, 4, 7 } };
            const uint8_t *pal = pals[(adapter.mode & 0x04) ? 2 : (adapter.color >> 5) & 1];
            uint8_t bright = (adapter.color & 0x10) ? 8 : 0;
            for (int i = 0; i < 3; i++) {
                rgb[1 + i] = irgb[pal[i] | bright];
            }
            return 4;
        }
    default:
        return 0;
    }
}

const char *video_mode_name(void)
{
    return s_card ? s_card->mode_name(&adapter) : "-";     /* (not started yet) */
}

void video_reset(void)
{
    if (s_pics == NULL) {
        s_pics = pc_calloc(1, sizeof(*s_pics));
    }
    s_card = card_of(pc.cfg.video);
    video_read_fn = s_card->mem_read;
    video_write_fn = s_card->mem_write;
    memset(&adapter, 0, sizeof(adapter));
    s_base = adapter;
    s_changes = 0;
    s_card->map();
    if (s_card->save) {
        s_card->save(&s_base_vga);
    }
    s_geo_dirty = true;
    work_out_timing();
    s_frame_acc = 0;
    uint32_t bytes = s_card->vram_size < 64 * 1024 ? 64 * 1024 : s_card->vram_size;
    for (int i = 0; i < 3; i++) {
        if (s_frames[i].data && s_frame_bytes < bytes) {
            free(s_frames[i].data);
            s_frames[i].data = NULL;
        }
        if (s_frames[i].data == NULL) {
            s_frames[i].data = pc_calloc(1, bytes);
        }
        s_frames[i].pic.valid = false;
    }
    s_frame_bytes = bytes;
    memset(&s_now, 0, sizeof(s_now));
    __atomic_store_n(&s_state, 0, __ATOMIC_RELEASE);
}

/* ---- Pictures ---- */

/* The frame count's bits the blinking shows: the cursor every 8 frames (16
 * on the VGA, vga.c), characters every 16
 */
static uint32_t blink_bits(const picture_t *p)
{
    return p->type == PC_VGA ? 0x10u : 0x18u;
}

/* Frames in ~40 ms: the copies' pace with line keys (2 at 50 Hz, 3 at 60
 * and 70: as often as the presenter looked without them)
 */
static uint32_t frames_40ms(void)
{
    return (uint32_t)(pc_screen_hz() + 24) / 25;
}

static uint32_t s_since_copy;

static void queue_copy(void)
{
    if (pc.cfg.picture_ready && pc.cfg.line_keys) {
        /* Every ~40 ms (the presenter looks after every frame: the
         * blinking needs no copy, pc_screen_signature())
         */
        if (++s_since_copy < frames_40ms()) {
            return;
        }
    } else if (pc.cfg.picture_ready) {
        /* Only the frame before the presenter's next picture (copying each
         * would take the memory from the emulation for nothing)
         */
        s_since_taken++;
        if (__atomic_exchange_n(&s_taken, 0, __ATOMIC_ACQUIRE)) {
            s_interval = (s_interval * 3 + (s_since_taken << 4)) / 4;
            s_since_taken = 0;
            s_copied = false;
        }
        if (s_copied || (s_since_taken + 1) << 4 < s_interval) {
            return;
        }
    }
    uint32_t st = __atomic_load_n(&s_state, __ATOMIC_ACQUIRE);
    if (st & COPYING) {
        return;
    }
    int f = 0;
    while ((uint32_t)f == LATEST(st) || (uint32_t)f == PINNED(st)) {
        f++;
    }
    s_frames[f].pic = s_now;
    s_copying = f;
    s_copied = true;
    s_since_copy = 0;
    __atomic_fetch_or(&s_state, COPYING, __ATOMIC_RELEASE);
    if (pc.cfg.picture_ready) {
        pc.cfg.picture_ready();
    } else {
        pc_copy_picture();
    }
}

void video_frame_end(void)
{
    if (s_geo_dirty) {
        work_out_timing();
    }
    s_now.valid = true;
    s_now.type = pc.cfg.video;
    s_now.regs = s_base;
    s_now.changes = s_changes;
    s_now.applied = 0;
    memcpy(s_now.change, s_change, (size_t)s_changes * sizeof(change_t));
    s_base = adapter;
    if (s_card->save) {
        s_now.vga = s_base_vga;
        s_card->save(&s_base_vga);
    }
    s_changes = 0;
    s_now.frame = pc.frames;
    s_now.blink = pc.frames;
    s_now.width = s_geo.width;
    s_now.height = s_geo.height;
    queue_copy();
}

static uint32_t hash(const uint8_t *p, uint32_t n, uint32_t h)
{
    const uint32_t *w = (const uint32_t *)p;
    for (uint32_t i = 0; i < n / 4; i++) {
        h = (h ^ w[i]) * 0x01000193u;
    }
    return h;
}

/* The card's memory copied and hashed in one pass: reading it again for the
 * hash took as long as the copy (on the S3 its cache is shared with the
 * emulation's core, and the copy doesn't stay in it)
 */
static uint32_t copy_and_hash(uint8_t *dst, const uint8_t *src, uint32_t n, uint32_t h)
{
    uint32_t *d = (uint32_t *)(void *)dst;
    const uint32_t *s = (const uint32_t *)(const void *)src;
    uint32_t i = 0;
    for (; i + 4 <= n / 4; i += 4) {
        uint32_t a = s[i], b = s[i + 1], c = s[i + 2], e = s[i + 3];
        d[i] = a;
        d[i + 1] = b;
        d[i + 2] = c;
        d[i + 3] = e;
        h = (h ^ a) * 0x01000193u;
        h = (h ^ b) * 0x01000193u;
        h = (h ^ c) * 0x01000193u;
        h = (h ^ e) * 0x01000193u;
    }
    for (; i < n / 4; i++) {
        d[i] = s[i];
        h = (h ^ s[i]) * 0x01000193u;
    }
    return h;
}

void pc_copy_picture(void)
{
    uint32_t st = __atomic_load_n(&s_state, __ATOMIC_ACQUIRE);
    if (!(st & COPYING)) {
        return;
    }
    frame_t *fr = &s_frames[s_copying];
    picture_t *p = &fr->pic;
    if (fr->data) {
        uint32_t from = 0, to = s_card->vram_size;
        if (s_card->span) {
            s_card->span(p, &from, &to);
        }
        const uint8_t *mem = s_card->memory ? s_card->memory() : pc.ram + s_card->vram;
        uint32_t h = copy_and_hash(fr->data + from, mem + from, to - from, 0x811C9DC5u);
        h = (h ^ from) * 0x01000193u;
        const uint8_t *r = (const uint8_t *)&p->regs;
        for (uint32_t i = 0; i < sizeof(p->regs); i++) {
            h = (h ^ r[i]) * 0x01000193u;
        }
        if (s_card->save) {
            h = hash((const uint8_t *)&p->vga, sizeof(p->vga) & ~3u, h);
        }
        r = (const uint8_t *)p->change;
        for (uint32_t i = 0; i < (uint32_t)p->changes * sizeof(change_t); i++) {
            h = (h ^ r[i]) * 0x01000193u;
        }
        h = (h ^ (uint32_t)p->width) * 0x01000193u;
        h = (h ^ (uint32_t)p->height) * 0x01000193u;
        /* blinking (text; with line keys added as the picture is handed
         * over)
         */
        if (!pc.cfg.line_keys) {
            h = (h ^ (p->blink & blink_bits(p))) * 0x01000193u;
        }
        p->signature = h;
    } else {
        p->valid = false;
    }
    uint32_t want;
    do {
        want = (st & ~(COPYING | 3u)) | (uint32_t)s_copying;
    } while (!__atomic_compare_exchange_n(&s_state, &st, want, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE));
}

static const frame_t *shown(void)
{
    return &s_frames[PINNED(__atomic_load_n(&s_state, __ATOMIC_ACQUIRE))];
}

void pc_screen_size(int *width, int *height)
{
    const picture_t *p = s_pics ? &shown()->pic : NULL;     /* (none before the first reset) */
    if (p && p->valid) {
        *width = p->width;
        *height = p->height;
    } else {
        static const int w[4] = { 640, 720, 640, 720 }, h[4] = { 200, 350, 350, 400 };
        *width = w[pc.cfg.video & 3];
        *height = h[pc.cfg.video & 3];
    }
}

uint32_t pc_screen_signature(void)
{
    if (s_pics == NULL) {
        return 0;
    }
    uint32_t st = __atomic_load_n(&s_state, __ATOMIC_ACQUIRE), want;
    if (pc.cfg.line_keys) {
        /* A changed copy handed over at once after a quiet spell, else
         * ~40 ms after the last one (each copy's, at most); the blinking
         * from the frame count now, so it changes on its frame (the
         * presenter looks after every frame) and needs no copy
         */
        const picture_t *latest = &s_frames[LATEST(st)].pic, *shown = &s_frames[PINNED(st)].pic;
        if (LATEST(st) != PINNED(st) && latest->valid &&
            (!shown->valid ||
             (latest->signature != shown->signature && latest->frame - shown->frame >= frames_40ms()))) {
            do {
                want = (st & ~(3u << 2)) | LATEST(st) << 2;
            } while (!__atomic_compare_exchange_n(&s_state, &st, want, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE));
        }
        frame_t *fr = &s_frames[PINNED(__atomic_load_n(&s_state, __ATOMIC_ACQUIRE))];   /* (the presenter's) */
        uint32_t blink = __atomic_load_n(&pc.frames, __ATOMIC_RELAXED);
        fr->pic.blink = blink;
        return (fr->pic.signature ^ (blink & blink_bits(&fr->pic))) * 0x01000193u;
    }
    do {
        want = (st & ~(3u << 2)) | LATEST(st) << 2;
    } while (!__atomic_compare_exchange_n(&s_state, &st, want, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE));
    __atomic_store_n(&s_taken, 1, __ATOMIC_RELEASE);
    return s_frames[LATEST(st)].pic.signature;
}

/* The presenter's line keys: the line as drawn, hashed (each step's top
 * half folded back: a multiply carries bits only upwards). A collision is
 * put right by the presenter's audit, every 2 s
 */
uint32_t pc_line_key(int y)
{
    static uint16_t line[1024];
    int w, h;
    pc_screen_size(&w, &h);
    if (y < 0 || y >= h || w > 1024) {
        return 0;
    }
    pc_render_line_rgb565(y, line);
    uint32_t k = 0x811C9DC5u;
    for (int x = 0; x + 1 < w; x += 2) {
        k = (k ^ (line[x] | (uint32_t)line[x + 1] << 16)) * 0x01000193u;
        k ^= k >> 16;
    }
    return k ? k : 1;
}

static void render_line(int y, uint16_t *dst);

PC_DRAW_HOT void pc_render_line_rgb565(int y, uint16_t *dst)
{
    if (pc.cfg.render_lock) {
        pc.cfg.render_lock(true);
        render_line(y, dst);
        pc.cfg.render_lock(false);
    } else {
        render_line(y, dst);
    }
}

static PC_DRAW_HOT void render_line(int y, uint16_t *dst)
{
    if (s_pics == NULL) {
        memset(dst, 0, 640 * sizeof(uint16_t));
        return;
    }
    const frame_t *fr = shown();
    const picture_t *p = &fr->pic;
    if (!p->valid || !fr->data || y < 0 || y >= p->height) {
        int w, h;
        pc_screen_size(&w, &h);
        memset(dst, 0, (size_t)w * sizeof(uint16_t));
        return;
    }
    const card_t *card = card_of(p->type);
    if (p->changes && card->apply && p->change[0].line <= y) {
        /* the registers as the beam drew this line: the lines come in
         * order, so the changes are applied as they're reached
         */
        picture_t *at = &s_pics->at;
        static const picture_t *at_of;
        static uint32_t at_frame, at_blink, at_signature;
        static int at_y;
        if (at_of != p || at_frame != p->frame || at_blink != p->blink || at_signature != p->signature ||
            y < at_y) {
            *at = *p;
            at->applied = 0;
            at_of = p;
            at_frame = p->frame;
            at_blink = p->blink;
            at_signature = p->signature;
        }
        at_y = y;
        while (at->applied < p->changes && p->change[at->applied].line <= y) {
            card->apply(at, &p->change[at->applied]);
            at->applied++;
        }
        card->render(at, fr->data, y, dst);
        return;
    }
    card->render(p, fr->data, y, dst);
}
