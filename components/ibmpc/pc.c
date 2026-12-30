/*
 * The IBM PC: memory map, I/O ports, the frame loop
 *
 * Time is the CPU's clocks. A frame is one of the video card's (its 6845's
 * totals at its dot clock); within it the CPU runs to the next event (the
 * timer's interrupt, the keyboard's next byte) or the frame's end. The
 * status registers (retrace) work out the beam from the time when read.
 */
#include <stdio.h>
#include "video.h"
#include "emudbg.h"

pc_t pc;

/* ---- Memory ---- */

void pc_map(uint32_t addr, uint32_t size, uint8_t *host, uintptr_t bits)
{
    for (uint32_t a = addr; a < addr + size; a += 1u << X86_PAGE_SHIFT) {
        pc.cfg.page_table[a >> X86_PAGE_SHIFT] =
            host ? ((uintptr_t)(host + (a - addr)) | bits) : (X86_NO_READ | X86_NO_WRITE);
    }
    x86_flush(&pc.cpu);
}

/* What the page table doesn't map: nothing (reads FF), or with an EGA or
 * VGA its window (A0000-BFFFF through their planar logic): then the card's
 * own callbacks are the bus's (pc_reset())
 */
static uint8_t mem_read(void *ctx, uint32_t addr)
{
    (void)ctx;
    (void)addr;
    return 0xFF;
}

static void mem_write(void *ctx, uint32_t addr, uint8_t v)
{
    (void)ctx;
    (void)addr;
    (void)v;
}

static void map_memory(void)
{
    const pc_config_t *cfg = &pc.cfg;
    pc_map(0, PC_PAGES_FOR(cfg->board, cfg->cpu, cfg->ext_kb) << X86_PAGE_SHIFT, NULL, 0);
    pc_map(0, (uint32_t)cfg->conv_kb * 1024u, pc.ram, 0);
    if (cfg->video == PC_EGA || cfg->video == PC_VGA) {
        pc_map(0xC0000, 0x8000, pc.ram + 0xC0000, X86_NO_WRITE);   /* the video ROM */
    }
    if (cfg->bios_rom) {
        pc_map(HD_ROM, 0x2000, pc.ram + HD_ROM, X86_NO_WRITE);      /* the hard disks' ROM */
    }
    pc_map(0xF0000, 0x10000, pc.ram + 0xF0000, X86_NO_WRITE);
    if (cfg->board == PC_AT) {
        /* (a 24-bit bus's: 15 MB at most) */
        uint32_t room = (PC_PAGES_FOR(cfg->board, cfg->cpu, cfg->ext_kb) << X86_PAGE_SHIFT) - 0x100000;
        pc_map(0x100000, cfg->ext_kb * 1024u < room ? cfg->ext_kb * 1024u : room, pc.ram + 0x100000, 0);
        if (!X86_BUS32(cfg->cpu)) {
            /* the 286's and 386SX's reset: the ROM's copy at the top of 16
             * MB, over the last 64 KB of 15 MB of extended memory (the BIOS
             * reports 64 KB less: pc_ext_kb()). The 386DX's and 486s' is at
             * the top of 4 GB (the core's)
             */
            pc_map(0xFF0000, 0x10000, pc.ram + 0xF0000, X86_NO_WRITE);
        }
    }
}

uint32_t pc_ext_kb(void)
{
    const uint32_t below_rom = 16384 - 1024 - 64;
    uint32_t kb = pc.cfg.ext_kb;
    if (!X86_BUS32(pc.cfg.cpu) && kb > below_rom) {
        kb = below_rom;
    }
    return kb > 0xFFFF ? 0xFFFF : kb;
}

/* ---- I/O ---- */

#ifndef ESP_PLATFORM
/* MPU-401 UART mode on ports 330h (data) / 331h (status/command) */
#define MPU_QUEUE 256
static struct {
    bool uart;
    uint8_t rx[MPU_QUEUE];
    volatile uint32_t rx_head, rx_tail;
} mpu;

static void mpu_push(uint8_t b)
{
    uint32_t head = mpu.rx_head, tail = __atomic_load_n(&mpu.rx_tail, __ATOMIC_ACQUIRE);
    if (head - tail < MPU_QUEUE) {
        mpu.rx[head % MPU_QUEUE] = b;
        __atomic_store_n(&mpu.rx_head, head + 1, __ATOMIC_RELEASE);
    }
}

bool pc_midi_receive(uint8_t byte)
{
    if (!mpu.uart) {
        return false;
    }
    uint32_t head = mpu.rx_head, tail = __atomic_load_n(&mpu.rx_tail, __ATOMIC_ACQUIRE);
    if (head - tail >= MPU_QUEUE) {
        return false;
    }
    mpu.rx[head % MPU_QUEUE] = byte;
    __atomic_store_n(&mpu.rx_head, head + 1, __ATOMIC_RELEASE);
    return true;
}

static bool mpu_in(uint16_t port, uint8_t *v)
{
    if (port == 0x330) {
        uint32_t tail = mpu.rx_tail, head = __atomic_load_n(&mpu.rx_head, __ATOMIC_ACQUIRE);
        if (tail != head) {
            *v = mpu.rx[tail % MPU_QUEUE];
            __atomic_store_n(&mpu.rx_tail, tail + 1, __ATOMIC_RELEASE);
        } else {
            *v = 0xFE;
        }
        return true;
    }
    if (port == 0x331) {
        uint32_t tail = mpu.rx_tail, head = __atomic_load_n(&mpu.rx_head, __ATOMIC_ACQUIRE);
        /* Bit 7: 0 = RX data ready, Bit 6: 0 = TX ready */
        *v = (tail != head) ? 0x3F : 0xBF;
        return true;
    }
    return false;
}

static bool mpu_out(uint16_t port, uint8_t v)
{
    if (port == 0x330) {
        if (mpu.uart && pc.cfg.midi) {
            pc.cfg.midi(v);
        }
        return true;
    }
    if (port == 0x331) {
        if (v == 0xFF) {                /* reset */
            mpu.uart = false;
            mpu.rx_tail = mpu.rx_head;
            mpu_push(0xFE);             /* ACK */
        } else if (v == 0x3F) {         /* enter UART mode */
            mpu.uart = true;
            mpu_push(0xFE);             /* ACK */
        }
        return true;
    }
    return false;
}
#else
bool pc_midi_receive(uint8_t byte) { (void)byte; return false; }
#endif

/* ---- PCI Configuration Mechanism #1 (0xCF8-0xCFF, 440FX + PIIX3 + SVGA LFB) ---- */
static uint32_t s_pci_addr;
static uint8_t s_pci_cfg[4][256];       /* 0: 440FX host, 1: PIIX3 ISA, 2: PIIX3 IDE, 3: SVGA */
static bool s_pci_inited;

static void pci_init_once(void)
{
    if (s_pci_inited) {
        return;
    }
    s_pci_inited = true;
    memset(s_pci_cfg, 0, sizeof(s_pci_cfg));
    /* Bus 0 Dev 0 Func 0: Intel 82441FX (440FX) Host Bridge */
    s_pci_cfg[0][0x00] = 0x86; s_pci_cfg[0][0x01] = 0x80;   /* Intel */
    s_pci_cfg[0][0x02] = 0x37; s_pci_cfg[0][0x03] = 0x12;   /* 440FX */
    s_pci_cfg[0][0x04] = 0x06; s_pci_cfg[0][0x06] = 0x80;   /* cmd/status */
    s_pci_cfg[0][0x0A] = 0x00; s_pci_cfg[0][0x0B] = 0x06;   /* Host bridge */
    /* Bus 0 Dev 1 Func 0: Intel 82371SB (PIIX3) ISA Bridge */
    s_pci_cfg[1][0x00] = 0x86; s_pci_cfg[1][0x01] = 0x80;
    s_pci_cfg[1][0x02] = 0x00; s_pci_cfg[1][0x03] = 0x70;   /* PIIX3 ISA */
    s_pci_cfg[1][0x04] = 0x07; s_pci_cfg[1][0x06] = 0x02;
    s_pci_cfg[1][0x0A] = 0x01; s_pci_cfg[1][0x0B] = 0x06;   /* ISA bridge */
    s_pci_cfg[1][0x0E] = 0x80;                              /* multi-function */
    s_pci_cfg[1][0x60] = 0x80; s_pci_cfg[1][0x61] = 0x80;   /* PIRQA-D disabled */
    s_pci_cfg[1][0x62] = 0x80; s_pci_cfg[1][0x63] = 0x80;
    /* Bus 0 Dev 1 Func 1: Intel 82371SB (PIIX3) IDE Interface */
    s_pci_cfg[2][0x00] = 0x86; s_pci_cfg[2][0x01] = 0x80;
    s_pci_cfg[2][0x02] = 0x10; s_pci_cfg[2][0x03] = 0x70;   /* PIIX3 IDE */
    s_pci_cfg[2][0x04] = 0x01;                              /* I/O space */
    s_pci_cfg[2][0x09] = 0x80; s_pci_cfg[2][0x0A] = 0x01; s_pci_cfg[2][0x0B] = 0x01; /* IDE */
    /* Bus 0 Dev 2 Func 0: SVGA PCI Display Controller (BAR0 = 0xE0000000 prefetchable LFB) */
    s_pci_cfg[3][0x00] = 0x34; s_pci_cfg[3][0x01] = 0x12;   /* VBE/SVGA */
    s_pci_cfg[3][0x02] = 0x11; s_pci_cfg[3][0x03] = 0x11;
    s_pci_cfg[3][0x04] = 0x03;                              /* I/O + Memory space */
    s_pci_cfg[3][0x0A] = 0x00; s_pci_cfg[3][0x0B] = 0x03;   /* VGA-compatible display */
    s_pci_cfg[3][0x10] = 0x08; s_pci_cfg[3][0x13] = 0xE0;   /* BAR0: 0xE0000008 (LFB) */
}

static int pci_slot(void)
{
    if (!(s_pci_addr & 0x80000000u)) {
        return -1;
    }
    uint8_t bus = (uint8_t)((s_pci_addr >> 16) & 0xFF);
    uint8_t dev = (uint8_t)((s_pci_addr >> 11) & 0x1F);
    uint8_t fn  = (uint8_t)((s_pci_addr >> 8) & 0x07);
    if (bus != 0) return -1;
    if (dev == 0 && fn == 0) return 0;
    if (dev == 1 && fn == 0) return 1;
    if (dev == 1 && fn == 1) return 2;
    if (dev == 2 && fn == 0 && pc.cfg.svga) return 3;
    return -1;
}

static bool pci_in(uint16_t port, uint8_t *v)
{
    if (pc.cfg.cpu < X86_80386 || port < 0xCF8 || port > 0xCFF) {
        return false;
    }
    pci_init_once();
    if (port < 0xCFC) {
        *v = (uint8_t)(s_pci_addr >> ((port - 0xCF8) * 8));
        return true;
    }
    int slot = pci_slot();
    if (slot < 0) {
        *v = 0xFF;
        return true;
    }
    uint8_t reg = (uint8_t)((s_pci_addr & 0xFC) + (port - 0xCFC));
    *v = s_pci_cfg[slot][reg];
    return true;
}

static bool pci_out(uint16_t port, uint8_t v)
{
    if (pc.cfg.cpu < X86_80386 || port < 0xCF8 || port > 0xCFF) {
        return false;
    }
    pci_init_once();
    if (port < 0xCFC) {
        int shift = (port - 0xCF8) * 8;
        s_pci_addr = (s_pci_addr & ~(0xFFu << shift)) | ((uint32_t)v << shift);
        s_pci_addr &= 0x80FFFFFCu;
        return true;
    }
    int slot = pci_slot();
    if (slot >= 0) {
        uint8_t reg = (uint8_t)((s_pci_addr & 0xFC) + (port - 0xCFC));
        if (reg >= 0x04 && reg != 0x08 && reg != 0x0A && reg != 0x0B && reg != 0x0E) {
            s_pci_cfg[slot][reg] = v;
        }
    }
    return true;
}

static uint8_t io_in(void *ctx, uint16_t port)
{
    (void)ctx;
    uint8_t v;
#ifndef ESP_PLATFORM
    if (pci_in(port, &v)) {
        return v;
    }
#endif
    port &= 0x3FF;                  /* the ISA bus decodes 10 address bits */
    if (port < 0x100) {
        /* The motherboards decode 32-port blocks */
        bool at = pc.cfg.board == PC_AT;
        switch (port & 0xE0) {
        case 0x00: return dma_read(port & 0x0F);
        case 0x20:
            if ((port & 0x1E) == 0x02 && pc.cfg.cpu >= X86_80386) {
                return 0xFF;            /* 22h/23h: the chipset's (Cyrix's index and data), see io_out() */
            }
            return pic_read(0, port & 1);
        case 0x40: return pit_read(port & 3);
        case 0x60:
            if (!at) {
                return ppi_read(port & 3);
            }
            if (port & 0x10) {
                return rtc_read(port & 1);          /* 70h-7Fh: the clock and CMOS */
            }
            if ((port & 0x0F) == 1) {
                return port61_read();
            }
            return (port & 0x0F) == 0 || (port & 0x0F) == 4 ? kbc_read(port & 0x0F) : 0xFF;
        case 0x80: return dma_read(0x80 | (port & 0x0F));
        case 0xA0: return at ? pic_read(1, port & 1) : 0xFF;
        case 0xC0: return dma_read(port);
        default:
            return 0xFF;
        }
    }
#ifndef ESP_PLATFORM
    if (mpu_in(port, &v)) {
        return v;
    }
    if (pc.cfg.board == PC_AT && (atapi_in(port, &v) || ne2000_in(port, &v))) {
        return v;
    }
#endif
    if (hdc_in(port, &v) || fdc_in(port, &v) || uart_in(port, &v) || lpt_in(port, &v) || sound_in(port, &v) ||
        video_in(port, &v)) {
        return v;
    }
    return 0xFF;
}

/* Words: the hard disk's data port takes them whole, the rest as two bytes */
static uint16_t io_inw(void *ctx, uint16_t port)
{
#ifndef ESP_PLATFORM
    if ((port & 0x3FF) == 0x170 && pc.cfg.board == PC_AT) {
        return atapi_read_word();
    }
    if (ne2000_data_port(port)) {
        return ne2000_read_word();
    }
#endif
    if ((port & 0x3FF) == 0x1F0 && pc.cfg.board == PC_AT) {
        return hdc_read_data();
    }
    return (uint16_t)(io_in(ctx, port) | io_in(ctx, (uint16_t)(port + 1)) << 8);
}

static void io_out(void *ctx, uint16_t port, uint8_t v)
{
    (void)ctx;
#ifndef ESP_PLATFORM
    if (pci_out(port, v)) {
        return;
    }
#endif
    port &= 0x3FF;
    if (port < 0x100) {
        bool at = pc.cfg.board == PC_AT;
        switch (port & 0xE0) {
        case 0x00: dma_write(port & 0x0F, v); break;
        case 0x20:
            /* The 386's and 486's boards leave 22h/23h to the chipset's
             * index and data (and a Cyrix CPU's configuration registers):
             * Windows 98's Setup probes Cyrix's CCRs and DIRs there, and on
             * the PIC's alias its FEh was an ICW1, the next byte ICW2: the
             * master's IRQs became vectors 0-7, the keyboard's the debug
             * exception. The IBM AT's 286 decodes the block whole. */
            if ((port & 0x1E) == 0x02 && pc.cfg.cpu >= X86_80386) {
                break;
            }
            pic_write(0, port & 1, v);
            break;
        case 0x40: pit_write(port & 3, v); break;
        case 0x60:
            if (!at) {
                ppi_write(port & 3, v);
            } else if (port & 0x10) {
                rtc_write(port & 1, v);             /* 70h-7Fh */
            } else if ((port & 0x0F) == 1) {
                port61_write(v);
            } else if ((port & 0x0F) == 0 || (port & 0x0F) == 4) {
                kbc_write(port & 0x0F, v);
            }
            break;
        case 0x80: dma_write(0x80 | (port & 0x0F), v); break;
        case 0xC0: dma_write(port, v); break;
        case 0xE0:
            if (at && (port & 0xFE) == 0xF0) {
                pic_irq(13, false);         /* F0h, F1h: the coprocessor's busy and error latch cleared */
            }
            break;
        case 0xA0:
            if (at) {
                pic_write(1, port & 1, v);
            } else {
                pc.nmi_mask = (v & 0x80) != 0;
            }
            break;
        default:
            break;
        }
        return;
    }
#ifndef ESP_PLATFORM
    if (mpu_out(port, v)) {
        return;
    }
    if (pc.cfg.board == PC_AT && (atapi_out(port, v) || ne2000_out(port, v))) {
        return;
    }
#endif
    if (!hdc_out(port, v) && !fdc_out(port, v) && !uart_out(port, v) && !lpt_out(port, v) && !sound_out(port, v)) {
        video_out(port, v);
    }
}

static void io_outw(void *ctx, uint16_t port, uint16_t v)
{
#ifndef ESP_PLATFORM
    if ((port & 0x3FF) == 0x170 && pc.cfg.board == PC_AT) {
        atapi_write_word(v);
        return;
    }
    if (ne2000_data_port(port)) {
        ne2000_write_word(v);
        return;
    }
#endif
    if ((port & 0x3FF) == 0x1F0 && pc.cfg.board == PC_AT) {
        hdc_write_data(v);
        return;
    }
    io_out(ctx, port, (uint8_t)v);
    io_out(ctx, (uint16_t)(port + 1), (uint8_t)(v >> 8));
}

static uint8_t inta(void *ctx)
{
    (void)ctx;
    return pic_inta();
}

void pc_cpu_reset(void)
{
    x86_reset(&pc.cpu);
}

static void shutdown(void *ctx, x86_t *c)
{
    (void)ctx;
    (void)c;
    pc_cpu_reset();                 /* the AT's motherboard resets a shut down CPU */
}

/* The coprocessor's error line: the AT's IRQ 13 (until a write to port F0h
 * clears it), the XT's NMI (if port A0h lets it through)
 */
static void fpu_error(void *ctx, bool on)
{
    (void)ctx;
    if (pc.cfg.board == PC_AT) {
        pic_irq(13, on);
    } else if (on && pc.nmi_mask) {
        x86_nmi(&pc.cpu);
    }
}

static const x86_bus_t s_bus = {
    .read = mem_read,
    .write = mem_write,
    .in = io_in,
    .out = io_out,
    .inw = io_inw,
    .outw = io_outw,
    .inta = inta,
    .trap = bios_trap,
    .shutdown = shutdown,
    .fpu_error = fpu_error,
};

/* ---- The debugger ---- */

#if EMUDBG_ENABLED
static emudbg_cpu_t s_dbg_cpu;

static void dbg_where(char *buf, size_t len)
{
    int line, dot, lines, dots;
    video_beam(&line, &dot, &lines, &dots);
    if (pc.cpu.model >= X86_80386 && pc.cpu.eip > 0xFFFF) {
        snprintf(buf, len, "frame %u, line %d, CS:EIP %04X:%08X", (unsigned)pc.frames, line,
                 pc.cpu.seg[X86_CS].sel, (unsigned)pc.cpu.eip);
        return;
    }
    snprintf(buf, len, "frame %u, line %d, CS:IP %04X:%04X", (unsigned)pc.frames, line,
             pc.cpu.seg[X86_CS].sel, pc.cpu.ip);
}

static const emudbg_machine_t s_dbg_machine = {
    .name = "IBM PC",
    .cpus = &s_dbg_cpu,
    .cpu_count = 1,
    .where = dbg_where,
    .reset = pc_reset,
    .screen = pc_screen_size,
    .render_line = pc_render_line_rgb565,
    .type = pc_type,
};
#endif

/* ---- Starting ---- */

bool pc_init(const pc_config_t *cfg)
{
    if (cfg->ram == NULL || cfg->page_table == NULL || cfg->conv_kb < 64 || cfg->conv_kb > 640 ||
        cfg->cpu_hz < 1000000) {
        return false;
    }
    pc.cfg = *cfg;
    pc.ram = cfg->ram;
    /* The CPU's clocks in a second of the machine's time (every time
     * reckoned in clocks: the timers, the frames, the disks). The AT's DRAM
     * refresh takes the bus 4 clocks (a transfer with its wait state, and
     * the hold's) every 18 PIT ticks (15.1 us): its 286 runs that much less,
     * 4.4% at 6 MHz, 2.2% at 12 (TOPBENCH's memory test against the real
     * ATs: esp32pc's TODO 2). The 386's and 486's DRAM times were fitted
     * against theirs with it inside (x86_set_dram() below).
     */
    pc.hz = cfg->cpu_hz;
    if (cfg->board == PC_AT && cfg->cpu == X86_80286) {
        pc.hz -= (uint32_t)(4 * (uint64_t)PIT_HZ / 18);
    }
    /* PIT ticks against CPU clocks: the XT's 4.77 MHz is exactly four */
    if (pc.hz >= 4772720 && pc.hz <= 4772730) {
        pc.pit_mul = 1u << 30;
        pc.pit_inv = 4u << 16;
    } else {
        pc.pit_mul = (uint32_t)(((uint64_t)PIT_HZ << 32) / pc.hz);
        pc.pit_inv = (uint32_t)(((uint64_t)pc.hz << 16) / PIT_HZ);
    }
    x86_bus_t bus = s_bus;
    if (cfg->board != PC_AT) {
        bus.shutdown = NULL;        /* the XT has nothing to reset it */
    }
    x86_init(&pc.cpu, cfg->cpu, &bus, cfg->page_table);
    x86_set_memory_pages(&pc.cpu, PC_PAGES_FOR(cfg->board, cfg->cpu, cfg->ext_kb));
    x86_set_fpu(&pc.cpu, cfg->fpu);
    if (cfg->cpu == X86_80286) {
        x86_set_wait(&pc.cpu, 1);   /* the IBM AT's memory: one wait state */
    } else if (cfg->cpu >= X86_80386) {
        /* A 386 board's page-mode DRAM: none in the page used last, ~100 ns
         * in another (TOPBENCH's 386DX-20 clones: their memory and effective
         * address times); 4 KB pages, the SX's 2 KB (its 16-bit bus). The ISA
         * bus's video memory: 360 ns a 16-bit transfer (three clocks of 8.33
         * MHz), less a DRAM transfer's two
         */
        int miss = (int)((cfg->cpu_hz / 1000 * 100 + 500000) / 1000000);
        x86_set_dram(&pc.cpu, cfg->cpu == X86_80386SX ? 11 : 12, 0, miss);
        int isa = (int)((cfg->cpu_hz / 1000 * 360 + 500000) / 1000000) - 2;
        x86_set_slow(&pc.cpu, 0xA0000, 0x20000, isa > 0 ? isa : 0);
        if (X86_IS486(cfg->cpu)) {
            /* A 486 board's memory behind its cache: a line's fill 3-2-2-2
             * bus clocks (~90 ns, then ~60 ns a burst: a second-level cache
             * and page-mode DRAM between them), a write 3 (the buffer hides
             * them); the DX2's core at twice the bus's clock. The ISA bus's
             * video memory as the 386's, less the first transfer
             */
            const int mul = cfg->cpu >= X86_80486DX2 ? 2 : 1;
            const uint32_t bus_hz = cfg->cpu_hz / (uint32_t)mul;
            const int first = pc_bus_clocks(bus_hz, X86_ISP5(cfg->cpu) ? 60 : 90, 2);
            const int burst = pc_bus_clocks(bus_hz, X86_ISP5(cfg->cpu) ? 30 : 60, 1);
            x86_set_cache_bus(&pc.cpu, first * mul, burst * mul, first * mul);
            int slow = (int)((cfg->cpu_hz / 1000 * 360 + 500000) / 1000000) - first * mul;
            x86_set_slow(&pc.cpu, 0xA0000, 0x20000, slow > 0 ? slow : 0);
        }
    }
    /* the BIOS's traps: in its ROM, or in our option ROMs beside a real one */
    pc.cpu.trap_lo = cfg->bios_rom ? 0xC0000 : 0xF0000;
    pc.cpu.trap_hi = cfg->bios_rom ? 0xD0000 : 0x100000;
    pc_reset();
#if EMUDBG_ENABLED
    s_dbg_cpu = (emudbg_cpu_t){
        .name = pc_cpu_name(cfg->cpu),
        .arch = cfg->cpu >= X86_80386 ? &emudbg_arch_x86_32 : &emudbg_arch_x86,
        .core = &pc.cpu,
    };
    emudbg_set_machine(&s_dbg_machine);
#endif
    PC_LOG("%s, %s at %u.%02u MHz, %u KB%s", cfg->board == PC_AT ? "PC/AT" : "PC/XT",
           pc_cpu_name(cfg->cpu),
           (unsigned)(cfg->cpu_hz / 1000000), (unsigned)(cfg->cpu_hz / 10000 % 100), cfg->conv_kb,
           cfg->board == PC_AT ? " + extended" : "");
    return true;
}

const char *pc_cpu_name(x86_model_t cpu)
{
    switch (cpu) {
    case X86_8088: return "8088";
    case X86_8086: return "8086";
    case X86_80286: return "80286";
    case X86_80386: return "80386";
    case X86_80386SX: return "80386SX";
    case X86_80486: return "80486DX";
    case X86_80486SX: return "80486SX";
    case X86_80486DX2: return "80486DX2";
    default: return "Pentium";
    }
}

/* A bus cycle's clocks at bus_hz for ns nanoseconds, at least `least` */
int pc_bus_clocks(uint32_t bus_hz, int ns, int least)
{
    int n = (int)(((uint64_t)bus_hz * (uint64_t)ns + 999999999u) / 1000000000u);
    return n > least ? n : least;
}

void pc_reset(void)
{
    /* Memory clear as at power-on (the BIOS's ROM goes back in) */
    memset(pc.ram, 0, PC_RAM_BYTES(pc.cfg.board == PC_AT ? pc.cfg.ext_kb : 0));
    map_memory();
    dma_reset();
    fdc_reset();
#ifndef ESP_PLATFORM
    atapi_reset();
    ne2000_reset();
#endif
    hdc_reset();
    uart_reset();
    lpt_reset();
    pc.nmi_mask = false;
    pc.base_clk = pc.cpu.cycles;
    pc.base_tick = 0;
    pc.base_frac = 0;
    pc.frame_start = pc.cpu.cycles;
    pic_reset();
    pit_reset();
    ppi_portb = 0;
    if (pc.cfg.board == PC_AT) {
        kbc_reset();
        rtc_set_shutdown_code(0);
        rtc_reset();
    } else {
        ppi_reset();
    }
    speaker_reset();
    sound_reset();
    video_reset();
    pc.cpu.bus.read = video_read_fn ? video_read_fn : mem_read;
    pc.cpu.bus.write = video_write_fn ? video_write_fn : mem_write;
    bios_init();
    x86_reset(&pc.cpu);
    emudbg_rearm();
}

bool pc_halted(void)
{
    return pc.cpu.stuck;
}

/* ---- The frame ---- */

void pc_run_frame(void)
{
    uint32_t insns = pc.cpu.insns;
    uint64_t end = pc.frame_start + video_frame_clocks();
    for (;;) {
        uint64_t now = pc_now();
        bool at = pc.cfg.board == PC_AT;
        pit_event(now);
        fdc_event(now);
        uart_event(now);
        sound_event(now);
        if (at) {
            kbc_event(now);
            rtc_event(now);
#ifndef ESP_PLATFORM
            atapi_event(now);
#endif
            hdc_event(now);
        } else {
            kbd_event(now);
        }
        if (now >= end) {
            break;
        }
        uint64_t until = end;
        uint64_t t = pit_next_event();
        if (t < until) {
            until = t;
        }
        t = at ? kbc_next_event() : kbd_next_event();
        if (t < until) {
            until = t;
        }
        t = at ? rtc_next_event() : NEVER;
        if (t < until) {
            until = t;
        }
        t = fdc_next_event();
        if (t < until) {
            until = t;
        }
#ifndef ESP_PLATFORM
        t = at ? atapi_next_event() : NEVER;
        if (t < until) {
            until = t;
        }
#endif
        t = at ? hdc_next_event() : NEVER;
        if (t < until) {
            until = t;
        }
        t = uart_next_event();
        if (t < until) {
            until = t;
        }
        t = sound_next_event();
        if (t < until) {
            until = t;
        }
        if (until <= now) {
            until = now + 1;
        }
        pc.run_until = until;
        x86_run(&pc.cpu, (int32_t)(until - now));
    }
    pc.run_until = 0;
    pc.frame_start = end;
    speaker_run();
    /* The PIT's base moves on with the frames (keeps its products small) */
    uint64_t span = (pc_now() - pc.base_clk) * (uint64_t)pc.pit_mul + pc.base_frac;
    pc.base_tick += span >> 32;
    pc.base_frac = (uint32_t)span;
    pc.base_clk = pc_now();
    pit_rebase();

    pc.frames++;
    pc.frame_insns = pc.cpu.insns - insns;
    speaker_frame();
    kbd_frame();
    uart_frame();
    video_frame_end();
}

/* ---- Status ---- */

/* DOS's memory control blocks: 'M' (or 'Z' for the last), the owner (0:
 * free), the size in paragraphs, each block after the one before. The
 * chain's start (in DOS's List of Lists, which only DOS knows) is found by
 * looking for a chain that reaches the top of conventional memory, then
 * kept while it still holds.
 */
static uint32_t s_first_mcb;

/* The last block held by the primary shell (its PSP its own parent), not its
 * PSP's block: MS-DOS's COMMAND.COM keeps the rest of memory for its
 * transient part while at its prompt and gives it to the program it starts.
 * Counted free: what a program run from the prompt gets.
 */
static bool shell_transient(const uint8_t *m, uint32_t seg, uint32_t owner)
{
    if (m[0] != 'Z' || owner == seg + 1 || owner < 0x40 || owner >= (uint32_t)pc.cfg.conv_kb * 64) {
        return false;
    }
    const uint8_t *psp = pc.ram + owner * 16;
    return psp[0] == 0xCD && psp[1] == 0x20 && (uint32_t)(psp[0x16] | psp[0x17] << 8) == owner;
}

static uint32_t s_top_owner;           /* the last block's, when a program holds it */
static uint32_t s_top_block;           /* ... and where that block is (its MCB's segment) */

/* A chain from seg up to top (a segment: the end of DOS's memory) */
static bool walk_mcbs_to(uint32_t seg, uint32_t top, uint32_t *free_p, uint32_t *largest_p)
{
    uint32_t free_p_sum = 0, largest = 0;
    s_top_owner = 0;
    s_top_block = 0;
    for (int n = 0; n < 2000 && seg < top; n++) {
        const uint8_t *m = pc.ram + seg * 16;
        if (m[0] != 'M' && m[0] != 'Z') {
            return false;
        }
        uint32_t owner = (uint32_t)(m[1] | m[2] << 8), size = (uint32_t)(m[3] | m[4] << 8);
        uint32_t end = seg + 1 + size;
        bool held = !(owner == 0 || shell_transient(m, seg, owner));
        if (m[0] == 'Z' && held && owner > 8) {
            s_top_owner = owner;
            s_top_block = seg;
        }
        if (!held) {
            uint32_t below = end <= top ? size : top - seg - 1;     /* (what's below the top) */
            free_p_sum += below;
            largest = below > largest ? below : largest;
        }
        if (m[0] == 'Z') {
            if (end + 1 < top) {
                return false;       /* (ends short of the top: not DOS's chain) */
            }
            *free_p = free_p_sum;
            *largest_p = largest;
            return true;
        }
        seg = end;
    }
    /* past the top through an 'M': upper memory blocks follow (DOS=UMB) */
    *free_p = free_p_sum;
    *largest_p = largest;
    return seg >= top;
}

static bool walk_mcbs(uint32_t seg, uint32_t *free_p, uint32_t *largest_p)
{
    return walk_mcbs_to(seg, (uint32_t)pc.cfg.conv_kb * 64, free_p, largest_p);
}

bool pc_dos_memory(uint32_t *free_kb, uint32_t *largest_kb, char holder[9])
{
    uint32_t f, l;
    bool found = s_first_mcb && walk_mcbs(s_first_mcb, &f, &l);
    for (uint32_t seg = 0x50; !found && seg < 0x2000; seg++) {
        if (pc.ram[seg * 16] == 'M' && walk_mcbs(seg, &f, &l)) {
            s_first_mcb = seg;
            found = true;
        }
    }
    if (!found) {
        s_first_mcb = 0;
        return false;
    }
    *free_kb = f / 64;
    *largest_kb = l / 64;
    /* the program holding the top of memory: its name in its PSP's block
     * (DOS 4 and later), as MEM shows it
     */
    holder[0] = 0;
    if (s_top_owner) {
        const uint8_t *name = pc.ram + (s_top_owner - 1) * 16 + 8;
        int n = 0;
        while (n < 8 && name[n] >= 0x21 && name[n] < 0x7F) {
            holder[n] = (char)(name[n] >= 'a' && name[n] <= 'z' ? name[n] - 32 : name[n]);
            n++;
        }
        holder[n] = 0;
    }
    return true;
}

/* An XMS driver's free extended memory, from its handle table: entries of
 * a flag (1 free, 2 used, 4 unused), a lock count, the block's start and
 * size in KB (four bytes each), as XMS 3.0's INT 2Fh AX=4309h describes
 * them to MEM.EXE. Where the driver keeps them (MS-DOS 6.22's HIMEM, with
 * DOS=HIGH: in the HMA) isn't written down anywhere this side can read, so
 * the table is found by what it holds: at least 8 such entries in a row,
 * every block within the extended memory and all of them no more than it;
 * looked for (in the HMA, then the driver's own memory) only while a
 * driver's device header (XMSXXXX0) is there, then kept while it holds.
 */
#define XMS_ENTRY       10
#define XMS_MIN_ENTRIES 8

static uint32_t s_xms_seg, s_xms_table;

static bool xms_table(uint32_t a, uint32_t end, uint32_t *free_kb, uint32_t *used_kb)
{
    const uint32_t lo = 1024, hi = 1024 + pc.cfg.ext_kb;
    uint32_t f = 0, u = 0, n = 0, blocks = 0;
    for (; n < 1024 && a + XMS_ENTRY <= end; n++, a += XMS_ENTRY) {
        const uint8_t *e = pc.ram + a;
        if (e[0] == 0x04) {
            continue;
        }
        if (e[0] != 0x01 && e[0] != 0x02) {
            break;
        }
        uint32_t base = (uint32_t)(e[2] | e[3] << 8 | e[4] << 16 | (uint32_t)e[5] << 24);
        uint32_t size = (uint32_t)(e[6] | e[7] << 8 | e[8] << 16 | (uint32_t)e[9] << 24);
        if (base < lo || base > hi || size > hi - base) {
            break;
        }
        if (e[0] == 0x01) {
            f += size;
        } else {
            u += size;
        }
        blocks++;
    }
    if (n < XMS_MIN_ENTRIES || blocks == 0 || f + u > pc.cfg.ext_kb) {
        return false;
    }
    *free_kb = f;
    *used_kb = u;
    return true;
}

bool pc_xms_memory(uint32_t *free_kb, uint32_t *used_kb)
{
    if (pc.cfg.board != PC_AT || pc.ram == NULL || pc.cfg.ext_kb < 64) {
        return false;
    }
    const uint32_t top = (uint32_t)pc.cfg.conv_kb * 1024, hma = 0x100000, hma_end = 0x10FFF0;
    /* the driver: its header's name (kept while it's still there) */
    if (!s_xms_seg || memcmp(pc.ram + s_xms_seg * 16 + 10, "XMSXXXX0", 8) != 0) {
        s_xms_seg = 0;
        s_xms_table = 0;
        for (uint32_t seg = 0x50; seg * 16 + 18 < top; seg++) {
            if (memcmp(pc.ram + seg * 16 + 10, "XMSXXXX0", 8) == 0) {
                s_xms_seg = seg;
                break;
            }
        }
        if (!s_xms_seg) {
            return false;
        }
    }
    if (s_xms_table) {
        uint32_t end = s_xms_table >= hma ? hma_end : top;
        if (xms_table(s_xms_table, end, free_kb, used_kb)) {
            return true;
        }
        s_xms_table = 0;
    }
    /* the table: the HMA first, then the driver's memory */
    for (uint32_t a = hma; a + XMS_ENTRY * XMS_MIN_ENTRIES <= hma_end; a++) {
        if ((pc.ram[a] == 0x01 || pc.ram[a] == 0x02) && xms_table(a, hma_end, free_kb, used_kb)) {
            s_xms_table = a;
            return true;
        }
    }
    uint32_t start = s_xms_seg * 16;
    for (uint32_t a = start; a < start + 0x10000 && a + XMS_ENTRY * XMS_MIN_ENTRIES <= top; a++) {
        if ((pc.ram[a] == 0x01 || pc.ram[a] == 0x02) && xms_table(a, top, free_kb, used_kb)) {
            s_xms_table = a;
            return true;
        }
    }
    return false;
}

/* Windows 3.0 and 3.1 in Standard Mode: the DOS extender took all of DOS's
 * and the XMS driver's free memory (the top of DOS's held by DOSX in 3.0,
 * by KRNL286 in 3.1, DOSX's block below it), and KRNL286 hands it out from
 * its global heap (3.1's the same: 3665 KB against About's 3667). Its arenas: 16 bytes before
 * each block (a lock count or signature, the owner: 0 free, FFFF a
 * sentinel; the size in paragraphs, flags: 08 discardable; the previous
 * and next arenas' selectors, ...), linked through the LDT (each selector's
 * base the arena), the first a sentinel at the start of the top block whose
 * previous is itself, the last one whose next is itself. Windows' own free
 * memory, as its About box shows it (GetFreeSpace): the free blocks and the
 * discardable ones not locked; came within 2 KB of it (1234 against 1236
 * KB, 3754 against 3756), each block with its arena. The LDT: the CPU's
 * when in protected mode (the extender drops back to real mode for DOS's
 * calls), kept. Every link is checked against the next arena's previous:
 * a heap being changed meanwhile gives no answer, not a wrong one.
 */
static uint32_t s_ldt_base, s_ldt_limit, s_win_first;
static uint16_t s_win_first_sel;

static bool ldt_base(uint16_t sel, uint32_t *base)
{
    const uint32_t ram_size = PC_RAM_BYTES(pc.cfg.ext_kb);
    uint32_t i = sel & ~7u;
    if (!(sel & 4) || i + 7 > s_ldt_limit || s_ldt_base + i + 8 > ram_size) {
        return false;
    }
    const uint8_t *d = pc.ram + s_ldt_base + i;
    *base = (uint32_t)(d[2] | d[3] << 8 | d[4] << 16);
    return *base + 16 <= ram_size;
}

static inline uint16_t rd16(uint32_t a)
{
    return (uint16_t)(pc.ram[a] | pc.ram[a + 1] << 8);
}

/* The first sentinel: owner FFFF, one paragraph, its previous itself */
static bool win_first(uint32_t a)
{
    uint32_t b;
    return rd16(a + 1) == 0xFFFF && rd16(a + 3) == 1 && ldt_base(rd16(a + 6), &b) && b == a;
}

bool pc_windows_holder(const char *holder)
{
    return strcmp(holder, "DOSX") == 0 || strcmp(holder, "KRNL286") == 0;
}

bool pc_windows_memory(uint32_t *free_kb, uint32_t *total_kb)
{
    if (pc.cfg.board != PC_AT || pc.ram == NULL) {
        return false;
    }
    uint32_t f, l;
    char holder[9];
    if (!pc_dos_memory(&f, &l, holder) || !pc_windows_holder(holder) || s_top_block == 0) {
        s_win_first = 0;
        return false;
    }
    if ((pc.cpu.msw & 1) && pc.cpu.ldtr.rhi >= 8 && pc.cpu.ldtr.rlo <= pc.cpu.ldtr.rhi) {
        s_ldt_base = pc.cpu.ldtr.base;
        s_ldt_limit = pc.cpu.ldtr.rhi;
    }
    if (s_ldt_limit == 0) {
        return false;
    }
    if (!s_win_first || !win_first(s_win_first)) {
        s_win_first = 0;
        uint32_t start = (s_top_block + 1) * 16;
        for (uint32_t a = start; a < start + 0x1000; a += 16) {
            if (win_first(a)) {
                s_win_first = a;
                s_win_first_sel = rd16(a + 6);
                break;
            }
        }
        if (!s_win_first) {
            return false;
        }
    }
    uint32_t a = s_win_first, free_b = 0, used_b = 0;
    uint16_t sel = s_win_first_sel;
    for (int n = 0; n < 8192; n++) {
        uint16_t owner = rd16(a + 1), next = rd16(a + 8);
        uint32_t bytes = (uint32_t)(rd16(a + 3) + 1) * 16;
        if (owner == 0 || ((pc.ram[a + 5] & 0x08) && pc.ram[a] == 0)) {
            free_b += bytes;                /* free, or discardable and not locked */
        } else if (owner < 0xFFF0) {
            used_b += bytes;                /* (not the sentinels) */
        }
        if (next == sel) {
            *free_kb = free_b / 1024;
            *total_kb = (free_b + used_b) / 1024;
            return free_b + used_b > 0;
        }
        uint32_t b;
        if (!ldt_base(next, &b) || rd16(b + 6) != sel) {
            return false;                   /* a link that doesn't hold */
        }
        a = b;
        sel = next;
    }
    return false;
}

/* OS/2 1.x's memory: its kernel keeps all of physical memory as one chain of
 * blocks, each behind a 32-byte header at a multiple of 32 bytes: 'G', the
 * flags word at 2 (1000h free), the block's size with its header at 8 (32
 * bits), the previous and next headers' physical addresses at 0Ch and 10h
 * (free blocks also on a list through 14h and 18h). A sentinel at each end:
 * 'g', flags 1Dxxh (the first, in low memory, its previous itself) and
 * 1Bxxh (the last, at the top, its next itself), words C0DEh FACEh at 4.
 * Read from OS/2 1.1's (Nokia's) memory at its desktop: the free blocks'
 * flags and their list agree to the byte. The DOS box's memory (RMSIZE) is
 * one of its blocks in use, below 640 KB, with DOS's chain of memory control
 * blocks in it (1.1's from 23FE:0 to the block's end).
 */
static uint32_t s_os2_first;
static uint32_t s_os2_box;          /* the DOS box's block (its header), 0: none found */

static inline uint32_t rd32(uint32_t a)
{
    return rd16(a) | (uint32_t)rd16(a + 2) << 16;
}

static bool os2_sentinel(uint32_t a, uint8_t kind)
{
    return pc.ram[a] == 'g' && pc.ram[a + 3] == kind && rd16(a + 4) == 0xC0DE && rd16(a + 6) == 0xFACE;
}

static bool os2_first(uint32_t a)
{
    return os2_sentinel(a, 0x1D) && rd32(a + 0x0C) == a;
}

bool pc_os2_running(void)
{
    if (pc.cfg.board != PC_AT || pc.ram == NULL) {
        return false;
    }
    if (s_os2_first && os2_first(s_os2_first)) {
        return true;
    }
    s_os2_first = 0;
    for (uint32_t a = 0x400; a < 0x10000; a += 0x20) {    /* (1.1's at 7C0h) */
        if (os2_first(a)) {
            s_os2_first = a;
            return true;
        }
    }
    return false;
}

bool pc_os2_memory(uint32_t *free_kb, uint32_t *largest_kb)
{
    if (!pc_os2_running()) {
        return false;
    }
    const uint32_t ram_size = PC_RAM_BYTES(pc.cfg.ext_kb);
    uint32_t a = s_os2_first, free_b = 0, largest = 0, box = 0;
    for (int n = 0; n < 16384; n++) {
        uint32_t next = rd32(a + 0x10);
        if (next == a) {
            if (!os2_sentinel(a, 0x1B)) {
                return false;
            }
            *free_kb = free_b / 1024;
            *largest_kb = largest / 1024;
            s_os2_box = box;
            return true;
        }
        if (next <= a || next + 0x20 > ram_size || rd32(next + 0x0C) != a || rd32(a + 8) != next - a) {
            return false;                   /* a link that doesn't hold (being changed) */
        }
        if (pc.ram[a] == 'G' && (rd16(a + 2) & 0x1000)) {
            free_b += next - a;
            largest = next - a > largest ? next - a : largest;
        } else if (pc.ram[a] == 'G' && next <= 0xA0000 && next - a >= 0x10000 && pc.ram[a + 0x20] == 'M') {
            box = a;                        /* (the DOS box: 64 KB at least, a DOS chain) */
        }
        a = next;
    }
    return false;
}

/* Its shell not started yet: OS/2 loads the box's COMMAND.COM at boot, but
 * the box runs only in front, so till the first switch to it the shell's
 * own block holds what it was loaded into, its PSP's parent and environment
 * still 0 (COMMAND.COM fills them in as it starts)
 */
static bool box_waiting(uint32_t seg, uint32_t top)
{
    for (int n = 0; n < 64 && seg < top; n++) {
        const uint8_t *m = pc.ram + seg * 16;
        uint32_t owner = (uint32_t)(m[1] | m[2] << 8), size = (uint32_t)(m[3] | m[4] << 8);
        const uint8_t *psp = pc.ram + owner * 16;
        if (owner == seg + 1 && psp[0] == 0xCD && psp[1] == 0x20 && !(psp[0x16] | psp[0x17])
            && !(psp[0x2C] | psp[0x2D])) {
            return true;
        }
        if (m[0] != 'M') {
            break;
        }
        seg += 1 + size;
    }
    return false;
}

bool pc_os2_dos_box(uint32_t *free_kb, uint32_t *largest_kb, uint32_t *size_kb, bool *waiting)
{
    uint32_t f, l;
    if (!pc_os2_running() || (!s_os2_box && !pc_os2_memory(&f, &l)) || !s_os2_box) {
        return false;
    }
    uint32_t a = s_os2_box, next = rd32(a + 0x10);
    if (pc.ram[a] != 'G' || next > 0xA0000 || next <= a + 0x20 || rd32(a + 8) != next - a
        || !walk_mcbs_to((a + 0x20) / 16, next / 16, &f, &l)) {
        s_os2_box = 0;                      /* (found again with the next pc_os2_memory()) */
        return false;
    }
    *free_kb = f / 64;
    *largest_kb = l / 64;
    *size_kb = (next - a - 0x20) / 1024;
    *waiting = box_waiting((a + 0x20) / 16, next / 16);
    return true;
}

void pc_get_machine(pc_machine_t *m)
{
    memset(m, 0, sizeof(*m));
    if (pc.ram == NULL) {
        return;
    }
    m->protected_mode = pc.cfg.board == PC_AT && (pc.cpu.msw & 1);
    m->v86 = pc.cfg.cpu >= X86_80386 && (pc.cpu.eflags & X86_VM);
    m->paging = pc.cfg.cpu >= X86_80386 && (pc.cpu.cr0 & X86_CR0_PG);
    m->a20 = pc.cfg.board == PC_AT && (pc.cpu.addr_mask & 0x100000);
    m->bios_mode = *bda(0x49) & 0x7F;
    m->page = *bda(0x62) & 7;
    m->cursor_col = bda(0x50 + m->page * 2)[0];
    m->cursor_row = bda(0x50 + m->page * 2)[1];
    m->shift_flags = *bda(0x17);
    m->palette_count = video_palette(m->palette);
    uint8_t mode;
    m->timer_reload = pit_reload(0, &mode);
    m->speaker_reload = pit_reload(2, &m->speaker_mode);
    m->port61 = ppi_portb;
    m->irq_masked = pic_masks();
    sound_state(m);
    uart_state(&m->com1_divisor, &m->com1_lcr, &m->com1_mcr);
}

void pc_get_status(pc_status_t *s)
{
    memset(s, 0, sizeof(*s));
    s->frames = pc.frames;
    s->insns = pc.frame_insns;
    s->cs = pc.cpu.seg[X86_CS].sel;
    s->ip = pc.cpu.ip;
    pc_screen_size(&s->width, &s->height);
    s->mode = video_mode_name();
    s->light = -1;
    for (int d = 0; d < PC_FLOPPIES + PC_HARD_DISKS; d++) {
        s->reads[d] = disks[d].reads;
        s->writes[d] = disks[d].writes;
        s->cylinder[d] = disks[d].cylinder;
        if (disks[d].present && disks[d].last_used && pc.frames - disks[d].last_used < 20) {
            s->light = d;
        }
    }
}
