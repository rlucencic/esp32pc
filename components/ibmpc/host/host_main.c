/*
 * Host build of the IBM PC: runs it far faster than real time, the screen
 * to PPM files.
 *
 *   build/pc_host [frames] [out.ppm]
 *
 * Environment:
 *   PC_FLOPPY_A, PC_FLOPPY_B, PC_HD, PC_HD2   disk images (A:, B:, C:, D:; a hard
 *                                  disk can be a folder, read only)
 *   PC_CD=<file.iso>               an ATAPI CD-ROM with that data CD (the secondary IDE
 *                                  channel's master, IRQ 15; the AT; the 386's and 486's
 *                                  drive is there empty without it)
 *   PC_DUMP_HD=<file>              write C:'s sectors to the file and stop (a folder's)
 *   PC_DUMP_RAM=<file>             write the PC's memory (1 MB, then the extended) there at the end,
 *                                  the 286's descriptor tables' registers in <file>.cpu
 *   PC_DUMP_VGA=<file>             the EGA's or VGA's registers (vga_regs_t) there at the end, then
 *                                  its memory (256 KB, the Video Seven's 1 MB; the planes interleaved)
 *   PC_VIDEO=cga|herc|ega|vga|v7 (v7: the Video Seven VGA, 1 MB)   PC_CPU=8088|8086 (386|386sx|486|486sx|486dx2
 *                                  with PC_MACHINE=at)   PC_RAM=<KB>
 *   PC_BIOS=<rom file>             a real BIOS instead of the built-in one
 *   PC_MACHINE=at (an 80286 at PC_MHZ, default 6, with PC_EXT KB extended)
 *   PC_TYPE="<frame>:<text>;..."   type text from that frame (\n Enter)
 *   PC_SHOTS="<frame>,..."         a PPM at each of those frames (<out>-<frame>.ppm)
 *   PC_MOUSE="<frame>:<dx>,<dy>,<buttons>;..."   the COM1 mouse at those frames
 *   PC_INSERT="<frame>:<drive>:<image>;..."   a disk into drive 0-3 (A: B: C: D:; 4 the
 *                                  CD-ROM, an .iso) at that frame (no image: eject)
 *   PC_KEYS="<frame>:<hex>[:<frames>];..."  a key (scan code set 1, E0xx extended)
 *                                  pressed at that frame, held 2 frames (or as given)
 *   PC_NEW_HD=<path>:<MB>          make a blank hard disk (cylinders of 16 x 63 sectors)
 *   PC_NEW_FLOPPY=<path>:<KB>      make a blank floppy (360, 720, 1200, 1440)
 *   PC_TRACE=<seg>:<off>[:<n>]     disassemble n instructions (default 200) from there
 *   PC_TRACE_ALL=<frame>           every instruction from that frame on (to stderr)
 *   PC_WAV=<file.wav>              the speaker's sound
 *   PC_PRINTER=<file>              LPT1's printer: what's printed, appended
 *   PC_MIDI=<file>                 the Sound Blaster's MIDI out: the bytes sent, appended
 *   PC_NET=1                       an NE2000 (300h, IRQ 3; the AT) on esp32emu's usernet: 192.0.2.0/24,
 *                                  the gateway .2 this computer, DNS .3, the PC .15 (DHCP's); the
 *                                  frames each way counted at the end
 *   PC_FPU                         a coprocessor (the 8087, the AT's 287, the 386's 387; the 486DX's
 *                                  and DX2's own: set it for them)
 *   PC_DRAM=<page bits>:<hit>:<miss>   the 386's page-mode DRAM, its wait states (pc.c's
 *                                  by the MHz otherwise: 12 or 11, 0, ~100 ns)
 *   PC_CACHE=<first>:<burst>:<write>   the 486's bus, CPU clocks (pc.c's: 3-2-2-2 and 3 bus
 *                                  clocks at 25 or 33 MHz, the DX2's twice)
 *   PC_LOG13                      log INT 13h calls and the hard disk controller's commands
 *   PC_QUIET                       no frame summary
 *   PC_DEBUG=<port>                serve the debugger (esp32emu's docs/debugger.md) and run
 *                                  in real time until stopped
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pc.h"
#include "pc_internal.h"
#include "emudbg.h"
#include "x86.h"
#include "video.h"
#include "usernet.h"
#include <time.h>

const vga_regs_t *vga_regs(void);
uint8_t *vga_planes(void);

extern bool pc_log_int13;
bool disk_read(int d, uint32_t lba, uint32_t count, uint8_t *dst);

static pc_config_t s_cfg;
static long s_frame;
static int s_trace_left;
static uint16_t s_trace_seg, s_trace_off;
static long s_trace_all = -1;
static FILE *s_printer, *s_midi;

static bool printer(uint8_t byte)
{
    fputc(byte, s_printer);
    return true;
}

static void midi(uint8_t byte)
{
    fputc(byte, s_midi);
}

static usernet_t *s_net;

static void net_send(const uint8_t *frame, int len)
{
    usernet_from_guest(s_net, frame, len);
}

static void net_log(void *ctx, const char *text)
{
    (void)ctx;
    fprintf(stderr, "usernet: %s\n", text);
}

/* Each frame: the sockets (on this computer's clock), then the frames the
 * card has room for */
static void net_frame(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    usernet_poll(s_net, (uint32_t)((uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u));
    const uint8_t *f;
    int n;
    while ((n = usernet_peek(s_net, &f)) > 0 && pc_net_receive(f, n)) {
        usernet_pop(s_net);
    }
}

void x86_host_hook(x86_t *c);

void x86_host_hook(x86_t *c)
{
    uint16_t cs = c->seg[X86_CS].sel, ip = c->ip;
    if (!s_trace_left && s_trace_seg | s_trace_off && cs == s_trace_seg && ip == s_trace_off) {
        s_trace_left = s_trace_left ? s_trace_left : 200;
        char *t = getenv("PC_TRACE");
        char *p = t ? strchr(strchr(t, ':') + 1, ':') : NULL;
        if (p) {
            s_trace_left = atoi(p + 1);
        }
        s_trace_seg = s_trace_off = 0;
    }
    if (s_trace_left > 0 || (s_trace_all >= 0 && s_frame >= s_trace_all)) {
        char text[64];
        uint8_t bytes[16];          /* (from CS's base: protected mode's too) */
        for (int i = 0; i < 16; i++) {
            bytes[i] = x86_peek8(c, c->seg[X86_CS].base + ip + (uint32_t)i);
        }
        x86_disassemble_bytes(c->model, bytes, ip, text, sizeof(text));
        fprintf(stderr, "%04X:%04X  %-28s AX=%04X BX=%04X CX=%04X DX=%04X SP=%04X BP=%04X SI=%04X DI=%04X "
                "DS=%04X ES=%04X SS=%04X F=%04X\n", cs, ip, text, X86_REG16(c, X86_AX), X86_REG16(c, X86_BX),
                X86_REG16(c, X86_CX), X86_REG16(c, X86_DX), X86_REG16(c, X86_SP), X86_REG16(c, X86_BP), X86_REG16(c, X86_SI),
                X86_REG16(c, X86_DI), c->seg[X86_DS].sel, c->seg[X86_ES].sel, c->seg[X86_SS].sel,
                x86_get_flags(c));
        if (s_trace_left > 0) {
            s_trace_left--;
        }
    }
}

static void write_ppm(const char *path)
{
    int w, h;
    pc_screen_signature();
    pc_screen_size(&w, &h);
    FILE *f = fopen(path, "wb");
    if (!f) {
        perror(path);
        return;
    }
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    uint16_t *line = malloc((size_t)w * sizeof(uint16_t));
    for (int y = 0; y < h; y++) {
        pc_render_line_rgb565(y, line);
        for (int x = 0; x < w; x++) {
            uint16_t p = line[x];
            uint8_t rgb[3] = {
                (uint8_t)(((p >> 11) & 31) * 255 / 31),
                (uint8_t)(((p >> 5) & 63) * 255 / 63),
                (uint8_t)((p & 31) * 255 / 31),
            };
            fwrite(rgb, 1, 3, f);
        }
    }
    free(line);
    fclose(f);
}

/* "path:N" */
static bool path_and_number(const char *spec, char *path, size_t len, long *n)
{
    const char *colon = strrchr(spec, ':');
    if (!colon || (size_t)(colon - spec) >= len) {
        return false;
    }
    memcpy(path, spec, (size_t)(colon - spec));
    path[colon - spec] = 0;
    *n = atol(colon + 1);
    return true;
}

int main(int argc, char **argv)
{
    long frames = argc > 1 ? atol(argv[1]) : 600;
    const char *out = argc > 2 ? argv[2] : "pc.ppm";
    char path[512];
    long n;

    const char *e = getenv("PC_NEW_HD");
    if (e && path_and_number(e, path, sizeof(path), &n)) {
        uint32_t cyl = (uint32_t)(n * 1024 * 1024 / (16 * 63 * 512));
        printf("blank hard disk %s: %s\n", path, pc_hd_create(path, cyl * 16 * 63 * 512) ? "made" : "FAILED");
    }
    e = getenv("PC_NEW_FLOPPY");
    if (e && path_and_number(e, path, sizeof(path), &n)) {
        printf("blank floppy %s: %s\n", path, pc_floppy_create(path, (uint32_t)n * 1024) ? "made" : "FAILED");
    }

    s_cfg.board = PC_XT;
    s_cfg.cpu = getenv("PC_CPU") && !strcmp(getenv("PC_CPU"), "8086") ? X86_8086 : X86_8088;
    s_cfg.cpu_hz = s_cfg.cpu == X86_8086 ? 8000000 : 4772727;
    if (getenv("PC_MACHINE") && !strcmp(getenv("PC_MACHINE"), "at")) {
        s_cfg.board = PC_AT;
        const char *cpu = getenv("PC_CPU") ? getenv("PC_CPU") : "";
        s_cfg.cpu = !strcmp(cpu, "386") ? X86_80386 : !strcmp(cpu, "386sx") ? X86_80386SX :
                    !strcmp(cpu, "486") ? X86_80486 : !strcmp(cpu, "486sx") ? X86_80486SX :
                    !strcmp(cpu, "486dx2") ? X86_80486DX2 : !strcmp(cpu, "pentium") ? X86_PENTIUM : X86_80286;
        s_cfg.cpu_hz = (uint32_t)(getenv("PC_MHZ") ? atoi(getenv("PC_MHZ")) : 6) * 1000000;
        s_cfg.ext_kb = getenv("PC_EXT") ? (uint32_t)atoi(getenv("PC_EXT")) : 1024;
    }
    const char *video = getenv("PC_VIDEO") ? getenv("PC_VIDEO") : "cga";
    s_cfg.video = !strcmp(video, "herc") ? PC_HERCULES : !strcmp(video, "ega") ? PC_EGA
                  : !strcmp(video, "vga") || !strcmp(video, "v7") ? PC_VGA : PC_CGA;
    s_cfg.svga = !strcmp(video, "v7");
    s_cfg.cdrom = s_cfg.board == PC_AT && s_cfg.cpu >= X86_80386;
    s_cfg.conv_kb = getenv("PC_RAM") ? (uint16_t)atoi(getenv("PC_RAM")) : 640;
    if (getenv("PC_BIOS")) {
        static uint8_t rom[0x10000];
        FILE *f = fopen(getenv("PC_BIOS"), "rb");
        size_t n = f ? fread(rom, 1, sizeof(rom), f) : 0;
        if (f) {
            fclose(f);
        }
        if (n < 0x2000) {
            fprintf(stderr, "%s: not a BIOS ROM (8 to 64 KB)\n", getenv("PC_BIOS"));
            return 1;
        }
        s_cfg.bios_rom = rom;
        s_cfg.bios_size = (uint32_t)n;
    }
    void *ram;
    if (posix_memalign(&ram, 4096, PC_RAM_BYTES(s_cfg.ext_kb)) != 0) {
        return 1;
    }
    s_cfg.ram = ram;
    s_cfg.fpu = getenv("PC_FPU") != NULL;
    s_cfg.sb16 = getenv("PC_SB16") != NULL;
    if ((e = getenv("PC_PRINTER")) && (s_printer = fopen(e, "ab"))) {
        s_cfg.printer = printer;
    }
    if ((e = getenv("PC_MIDI")) && (s_midi = fopen(e, "ab"))) {
        s_cfg.midi = midi;
    }
    if (getenv("PC_NET")) {
        usernet_config_t nc = { .loopback_only = true, .log = net_log };
        if (!(s_net = usernet_new(&nc))) {
            fprintf(stderr, "PC_NET: usernet didn't start\n");
            return 1;
        }
        s_cfg.net_send = net_send;
        memcpy(s_cfg.net_mac, (const uint8_t[6]){ 0x02, 0x00, 0x4E, 0x45, 0x00, 0x01 }, 6);
    }
    s_cfg.page_table = calloc(PC_PAGES_FOR(s_cfg.board, s_cfg.cpu, s_cfg.ext_kb), sizeof(uintptr_t));
    if (!pc_init(&s_cfg)) {
        fprintf(stderr, "pc_init failed\n");
        return 1;
    }
    {   /* PC_DRAM: the 386's memory otherwise than pc.c makes it (calibrating);
         * PC_CACHE: the 486's bus (first:burst:write, CPU clocks)
         */
        const char *e = getenv("PC_DRAM");
        int b, h, m;
        if (e && sscanf(e, "%d:%d:%d", &b, &h, &m) == 3) {
            x86_set_dram(&pc.cpu, b, h, m);
        }
        e = getenv("PC_CACHE");
        if (e && sscanf(e, "%d:%d:%d", &b, &h, &m) == 3) {
            x86_set_cache_bus(&pc.cpu, b, h, m);
        }
    }
    if ((e = getenv("PC_FLOPPY_A")) && !pc_floppy_insert(0, e)) {
        fprintf(stderr, "%s: not a floppy image\n", e);
    }
    if ((e = getenv("PC_FLOPPY_B")) && !pc_floppy_insert(1, e)) {
        fprintf(stderr, "%s: not a floppy image\n", e);
    }
    if ((e = getenv("PC_HD")) && !pc_hd_insert(0, e)) {
        fprintf(stderr, "%s: not a hard disk image\n", e);
    }
    if ((e = getenv("PC_HD2")) && !pc_hd_insert(1, e)) {
        fprintf(stderr, "%s: not a hard disk image\n", e);
    }
    if ((e = getenv("PC_CD")) && !pc_cd_insert(e)) {
        fprintf(stderr, "%s: invalid CD image\n", e);
        return 1;
    }
    if ((e = getenv("PC_DUMP_HD"))) {
        FILE *f = fopen(e, "wb");
        uint8_t s[64 * 512];
        uint32_t total = pc_hd_size(0) / 512;
        for (uint32_t lba = 0; f && lba < total; lba += 64) {
            uint32_t n = total - lba < 64 ? total - lba : 64;
            if (!disk_read(2, lba, n, s) || fwrite(s, 512, n, f) != n) {
                fprintf(stderr, "%s: failed at sector %u\n", e, lba);
                break;
            }
        }
        return f && fclose(f) == 0 ? 0 : 1;
    }
    if ((e = getenv("PC_TRACE"))) {
        unsigned seg = 0, off = 0;
        sscanf(e, "%x:%x", &seg, &off);
        s_trace_seg = (uint16_t)seg;
        s_trace_off = (uint16_t)off;
    }
    pc_log_int13 = getenv("PC_LOG13") != NULL;
    if ((e = getenv("PC_TRACE_ALL"))) {
        s_trace_all = atol(e);
    }

    FILE *wav = NULL;
    uint32_t wav_frames = 0;
    if ((e = getenv("PC_WAV")) && (wav = fopen(e, "wb"))) {
        uint8_t header[44] = { 0 };
        fwrite(header, 1, 44, wav);     /* filled in at the end */
        pc_audio_enable(true);
    }
    const char *type = getenv("PC_TYPE");
    const char *shots = getenv("PC_SHOTS");
    const char *mouse = getenv("PC_MOUSE");
    const char *keys = getenv("PC_KEYS");
    const char *inserts = getenv("PC_INSERT");
    char base[480];
    snprintf(base, sizeof(base), "%s", out);
    char *dot = strrchr(base, '.');
    if (dot) {
        *dot = 0;
    }
    emudbg_host_run("PC_DEBUG", pc_run_frame, pc_screen_hz());
    for (s_frame = 0; s_frame < frames; s_frame++) {
        pc_run_frame();
        if (s_net) {
            net_frame();
        }
        if (wav) {
            int16_t buf[2048 * 2];
            int n;
            while ((n = pc_audio_render(buf, 2048)) > 0) {
                fwrite(buf, 4, (size_t)n, wav);
                wav_frames += (uint32_t)n;
            }
        }
        /* Typing: "<frame>:<text>" entries */
        for (const char *p = type; p && *p;) {
            long at = atol(p);
            const char *colon = strchr(p, ':');
            const char *end = strchr(p, ';');
            if (!colon) {
                break;
            }
            if (at == s_frame) {
                char text[256];
                int k = 0;
                for (const char *q = colon + 1; *q && q != end && k < 255; q++) {
                    if (q[0] == '\\' && q[1] == 'n') {
                        text[k++] = '\n';
                        q++;
                    } else {
                        text[k++] = *q;
                    }
                }
                text[k] = 0;
                pc_type(text);
            }
            p = end ? end + 1 : NULL;
        }
        for (const char *p = keys; p && *p;) {
            long at = atol(p);
            unsigned code = 0, hold = 2;
            const char *c = strchr(p, ':');
            if (c && sscanf(c + 1, "%x:%u", &code, &hold) >= 1) {
                if (at == s_frame) {
                    pc_key((uint16_t)code, true);
                }
                if (at + (long)hold == s_frame) {
                    pc_key((uint16_t)code, false);
                }
            }
            p = strchr(p, ';');
            p = p ? p + 1 : NULL;
        }
        for (const char *p = inserts; p && *p;) {
            int drive = -1;
            char path[400] = "";
            const char *c = strchr(p, ':');
            const char *end = strchr(p, ';');
            if (atol(p) == s_frame && c && sscanf(c + 1, "%d", &drive) == 1) {
                const char *q = strchr(c + 1, ':');
                size_t n = q ? (size_t)((end ? end : q + strlen(q)) - (q + 1)) : 0;
                if (q && n < sizeof(path)) {
                    memcpy(path, q + 1, n);
                    path[n] = 0;
                }
                bool ok;
                if (drive == PC_FLOPPIES + PC_HARD_DISKS) {             /* the CD-ROM */
                    ok = path[0] ? pc_cd_insert(path) : (pc_cd_eject(), true);
                } else {
                    ok = !path[0] ? (drive < PC_FLOPPIES ? (pc_floppy_eject(drive), true) : (pc_hd_eject(drive - PC_FLOPPIES), true))
                       : drive < PC_FLOPPIES ? pc_floppy_insert(drive, path) : pc_hd_insert(drive - PC_FLOPPIES, path);
                }
                if (!ok) {
                    fprintf(stderr, "frame %ld: can't insert %s\n", s_frame, path);
                }
            }
            p = end ? end + 1 : NULL;
        }
        for (const char *p = mouse; p && *p;) {
            int dx, dy, b;
            if (atol(p) == s_frame && sscanf(strchr(p, ':') ? strchr(p, ':') + 1 : "", "%d,%d,%d", &dx, &dy, &b) == 3) {
                pc_mouse(dx, dy, (uint8_t)b);
            }
            p = strchr(p, ';');
            p = p ? p + 1 : NULL;
        }
        for (const char *p = shots; p && *p;) {
            if (atol(p) == s_frame) {
                char name[512];
                snprintf(name, sizeof(name), "%s-%ld.ppm", base, s_frame);
                write_ppm(name);
            }
            p = strchr(p, ',');
            p = p ? p + 1 : NULL;
        }
        if (pc_halted()) {
            fprintf(stderr, "the CPU stopped (protected mode) at frame %ld\n", s_frame);
            break;
        }
    }
    write_ppm(out);
    if ((e = getenv("PC_DUMP_VGA")) && (s_cfg.video == PC_EGA || s_cfg.video == PC_VGA)) {
        FILE *f = fopen(e, "wb");
        if (f) {
            fwrite(vga_regs(), 1, sizeof(vga_regs_t), f);
            fwrite(vga_planes(), 1, s_cfg.svga ? 0x100000 : 0x40000, f);
            fclose(f);
        }
    }
    if ((e = getenv("PC_DUMP_RAM"))) {
        FILE *f = fopen(e, "wb");
        size_t n = PC_RAM_BYTES(s_cfg.board == PC_AT ? s_cfg.ext_kb : 0);
        if (f == NULL || fwrite(ram, 1, n, f) != n) {
            fprintf(stderr, "%s: can't write the memory\n", e);
        }
        if (f) {
            fclose(f);
        }
        /* the 286's tables beside it (<file>.cpu): where to start reading a
         * protected-mode system's memory
         */
        char path[1024];
        snprintf(path, sizeof(path), "%s.cpu", e);
        if ((f = fopen(path, "w"))) {
            fprintf(f, "msw %04X gdt %06X %04X idt %06X %04X ldt %04X %06X %04X tr %04X %06X %04X\n", pc.cpu.msw,
                    (unsigned)pc.cpu.gdtr.base, pc.cpu.gdtr.limit, (unsigned)pc.cpu.idtr.base, pc.cpu.idtr.limit,
                    pc.cpu.ldtr.sel, (unsigned)pc.cpu.ldtr.base, pc.cpu.ldtr.rhi, pc.cpu.tr.sel,
                    (unsigned)pc.cpu.tr.base, pc.cpu.tr.rhi);
            fclose(f);
        }
    }
    if (wav) {
        uint32_t bytes = wav_frames * 4, rate = PC_AUDIO_HZ;
        uint8_t h[44] = { 'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ',
                          16, 0, 0, 0, 1, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 4, 0, 16, 0,
                          'd', 'a', 't', 'a', 0, 0, 0, 0 };
        uint32_t riff = bytes + 36, brate = rate * 4;
        memcpy(h + 4, &riff, 4);
        memcpy(h + 24, &rate, 4);
        memcpy(h + 28, &brate, 4);
        memcpy(h + 40, &bytes, 4);
        fseek(wav, 0, SEEK_SET);
        fwrite(h, 1, 44, wav);
        fclose(wav);
    }
    if (s_net) {
        usernet_stats_t st;
        uint32_t sent, received;
        usernet_stats(s_net, &st);
        pc_net_counts(&sent, &received);
        printf("net: the card sent %u frames and took %u; usernet %u in, %u out, %u dropped; the PC %s%u.%u.%u.%u\n",
               (unsigned)sent, (unsigned)received, (unsigned)st.frames_in, (unsigned)st.frames_out,
               (unsigned)st.frames_dropped, st.guest_seen ? "" : "(not seen) ", (unsigned)(st.guest_ip >> 24),
               (unsigned)(st.guest_ip >> 16 & 255), (unsigned)(st.guest_ip >> 8 & 255), (unsigned)(st.guest_ip & 255));
    }
    if (!getenv("PC_QUIET")) {
        pc_status_t s;
        pc_get_status(&s);
        printf("%ld frames, %u instructions in the last, %04X:%04X, %s (%dx%d)\n", s_frame, (unsigned)s.insns,
               s.cs, s.ip, s.mode, s.width, s.height);
        pc_machine_t m;
        pc_get_machine(&m);
        printf("machine: %s A20 %s, BIOS mode %02Xh page %u cursor %u,%u, shift flags %02X, timer %u, speaker %u "
               "mode %u port 61h %02X, IRQ mask %04X, AdLib keys %03X rhythm %02X, SB %s%s%s%s%s %u Hz speaker %s%s "
               "MIDI %u, COM1 divisor %u LCR %02X MCR %02X, %d colours:", m.protected_mode ? "protected" : "real",
               m.a20 ? "open" : "closed", m.bios_mode, m.page, m.cursor_row, m.cursor_col, m.shift_flags,
               (unsigned)m.timer_reload, (unsigned)m.speaker_reload, m.speaker_mode, m.port61, m.irq_masked,
               m.adlib_keys, m.adlib_rhythm, m.sb_playing ? "playing" : "idle", m.sb_auto ? " auto" : "",
               m.sb_high ? " high-speed" : "", m.sb_adpcm ? " ADPCM" : "", m.sb_waiting ? " waiting" : "",
               (unsigned)m.sb_rate, m.sb_speaker ? "on" : "off", m.sb_uart ? " UART" : "",
               (unsigned)m.sb_midi_bytes, m.com1_divisor, m.com1_lcr, m.com1_mcr,
               m.palette_count);
        for (int i = 0; i < m.palette_count; i++) {
            printf(" %06X", (unsigned)m.palette[i]);
        }
        printf("\n");
        uint32_t free_kb, largest_kb;
        char holder[9];
        if (pc_dos_memory(&free_kb, &largest_kb, holder)) {
            printf("DOS: %u KB free, the largest block %u KB%s%s\n", (unsigned)free_kb, (unsigned)largest_kb,
                   holder[0] ? ", the rest held by " : "", holder);
        }
        if (pc_os2_memory(&free_kb, &largest_kb)) {
            printf("OS/2: %u KB free, the largest block %u KB\n", (unsigned)free_kb, (unsigned)largest_kb);
        } else if (pc_os2_running()) {
            printf("OS/2: its memory arena didn't hold\n");
        }
        uint32_t box_kb;
        bool waiting;
        if (pc_os2_dos_box(&free_kb, &largest_kb, &box_kb, &waiting)) {
            printf("OS/2's DOS box: %u KB free of %u KB, the largest block %u KB%s\n", (unsigned)free_kb,
                   (unsigned)box_kb, (unsigned)largest_kb, waiting ? " (not started yet)" : "");
        }
        uint32_t win_total_kb;
        if (pc_windows_memory(&free_kb, &win_total_kb)) {
            printf("Windows: %u KB free of %u KB\n", (unsigned)free_kb, (unsigned)win_total_kb);
        }
        uint32_t xms_used_kb;
        if (pc_xms_memory(&free_kb, &xms_used_kb)) {
            printf("XMS: %u KB free, %u KB in use\n", (unsigned)free_kb, (unsigned)xms_used_kb);
        }
        for (int d = 0; d < PC_FLOPPIES + PC_HARD_DISKS; d++) {
            uint64_t free_bytes, size;
            if (pc_disk_space(d, &free_bytes, &size)) {
                printf("%c: %llu bytes free of %llu\n", 'A' + d, (unsigned long long)free_bytes,
                       (unsigned long long)size);
            }
        }
    }
    return 0;
}
