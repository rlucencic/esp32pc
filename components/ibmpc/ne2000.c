/*
 * An NE2000: a National DP8390 network controller with 16 KB of buffer
 * memory on a 16-bit ISA card, at I/O 300h-31Fh and IRQ 3 (off the boards,
 * as the CD-ROM). The frames go out through pc_config_t.net_send and come in
 * through pc_net_receive(); the host's side (sdlpc's usernet) is the cable.
 *
 * 300h-30Fh the DP8390's registers in three pages (CR's PS bits), 310h-317h
 * the data port (remote DMA into the card's memory: the address PROM at
 * 0000h-001Fh, each byte twice, "WW" at its end as NE2000s have it; the
 * buffer at 4000h-7FFFh), 318h-31Fh the reset port. Transmits and remote
 * DMA finish at once; frames are received into the ring between PSTART and
 * PSTOP behind a 4-byte header (status, next page, length), filtered by the
 * station address, broadcast and multicast hash and promiscuous mode, and
 * internal loopback (TCR) gives a frame sent back to the card.
 */
#include "pc_internal.h"
#include <string.h>

#define NE_BASE     0x300
#define NE_IRQ      3
#define MEM_START   0x4000
#define MEM_SIZE    0x4000

enum { CR_STP = 0x01, CR_STA = 0x02, CR_TXP = 0x04 };
enum { ISR_PRX = 0x01, ISR_PTX = 0x02, ISR_OVW = 0x10, ISR_RDC = 0x40, ISR_RST = 0x80 };
enum { RCR_AB = 0x04, RCR_AM = 0x08, RCR_PRO = 0x10, RCR_MON = 0x20 };

static struct {
    bool present;
    uint8_t cr, isr, imr, dcr, tcr, rcr, tsr, rsr, ncr;
    uint8_t pstart, pstop, bnry, tpsr, curr;
    uint16_t tbcr, rsar, rbcr, crda;
    uint8_t par[6], mar[8], cntr[3];
    uint8_t prom[32];
    uint8_t *mem;
    uint32_t sent, received;
} ne;

static void update_irq(void)
{
    pic_irq(NE_IRQ, (ne.isr & ne.imr & 0x7F) != 0);
}

void ne2000_reset(void)
{
    ne.present = pc.cfg.board == PC_AT && pc.cfg.net_send != NULL;
    if (!ne.present) {
        return;
    }
    if (!ne.mem) {
        ne.mem = pc_calloc(1, MEM_SIZE);
        if (!ne.mem) {
            ne.present = false;
            return;
        }
    }
    for (int i = 0; i < 6; i++) {
        ne.prom[2 * i] = ne.prom[2 * i + 1] = pc.cfg.net_mac[i];
    }
    memset(ne.prom + 12, 0, 16);
    memset(ne.prom + 28, 0x57, 4);          /* "WW": an NE2000 (16 bits), not an NE1000 */
    ne.cr = 0x21;                           /* stopped, remote DMA aborted */
    ne.isr = ISR_RST;
    ne.imr = ne.dcr = ne.tcr = ne.rcr = ne.tsr = ne.rsr = ne.ncr = 0;
    ne.rbcr = 0;
    update_irq();
}

bool pc_net_present(void)
{
    return ne.present;
}

void pc_net_counts(uint32_t *sent, uint32_t *received)
{
    *sent = ne.sent;
    *received = ne.received;
}

static uint8_t mem_read(uint16_t a)
{
    if (a < 32) {
        return ne.prom[a];
    }
    if (a >= MEM_START && a < MEM_START + MEM_SIZE) {
        return ne.mem[a - MEM_START];
    }
    return 0xFF;
}

static void mem_write(uint16_t a, uint8_t v)
{
    if (a >= MEM_START && a < MEM_START + MEM_SIZE) {
        ne.mem[a - MEM_START] = v;
    }
}

static bool ring_valid(void)
{
    return ne.pstart >= MEM_START / 256 && ne.pstop <= (MEM_START + MEM_SIZE) / 256 && ne.pstart < ne.pstop;
}

/* The multicast filter: the top 6 bits of the destination's CRC-32
 * (MSB first, as the DP8390 computes it) index MAR0-7 */
static bool multicast_ok(const uint8_t *dst)
{
    uint32_t crc = 0xFFFFFFFFu;
    for (int i = 0; i < 6; i++) {
        uint8_t b = dst[i];
        for (int k = 0; k < 8; k++, b >>= 1) {
            bool top = (crc >> 31) ^ (b & 1);
            crc <<= 1;
            if (top) {
                crc ^= 0x04C11DB7u;
            }
        }
    }
    int index = (int)(crc >> 26);
    return (ne.mar[index >> 3] >> (index & 7)) & 1;
}

static bool accepted(const uint8_t *dst)
{
    if (ne.rcr & RCR_PRO) {
        return true;
    }
    if (dst[0] & 1) {
        static const uint8_t bcast[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
        if (!memcmp(dst, bcast, 6)) {
            return (ne.rcr & RCR_AB) != 0;
        }
        return (ne.rcr & RCR_AM) && multicast_ok(dst);
    }
    return memcmp(dst, ne.par, 6) == 0;
}

/* A frame into the ring: 1 taken (or filtered out, or the card stopped), 0
 * no room yet (the driver hasn't freed enough pages: the host keeps it) */
static int receive(const uint8_t *frame, int len)
{
    if (!ne.present || (ne.cr & CR_STP) || !(ne.cr & CR_STA) || (ne.rcr & RCR_MON) || !ring_valid() ||
        len < 6 || len > 1514) {
        return 1;
    }
    if (!accepted(frame)) {
        return 1;
    }
    int n = len < 60 ? 60 : len;
    int total = n + 4, pages = (total + 255) / 256;
    int ring = ne.pstop - ne.pstart;
    int used = (ne.curr - ne.bnry + ring) % ring;   /* pages between BNRY and CURR */
    if (pages >= ring - used) {
        return 0;
    }
    uint8_t status = (uint8_t)(0x01 | ((frame[0] & 1) ? 0x20 : 0));
    int next = ne.curr + pages;
    if (next >= ne.pstop) {
        next -= ring;
    }
    uint16_t a = (uint16_t)(ne.curr << 8);
    uint8_t header[4] = { status, (uint8_t)next, (uint8_t)total, (uint8_t)(total >> 8) };
    for (int i = 0; i < total; i++) {
        mem_write(a, i < 4 ? header[i] : i - 4 < len ? frame[i - 4] : 0);
        if (++a >= ne.pstop << 8) {
            a = (uint16_t)(ne.pstart << 8);
        }
    }
    ne.curr = (uint8_t)next;
    ne.rsr = status;
    ne.isr |= ISR_PRX;
    ne.received++;
    update_irq();
    return 1;
}

int pc_net_receive(const uint8_t *frame, int len)
{
    return receive(frame, len);
}

static void transmit(void)
{
    uint8_t frame[1514];
    int len = ne.tbcr > sizeof(frame) ? (int)sizeof(frame) : ne.tbcr;
    for (int i = 0; i < len; i++) {
        frame[i] = mem_read((uint16_t)((ne.tpsr << 8) + i));
    }
    if (ne.tcr & 0x06) {
        receive(frame, len);                /* loopback: back to the card */
    } else if (len >= 14) {
        pc.cfg.net_send(frame, len);
        ne.sent++;
    }
    ne.tsr = 0x01;                          /* transmitted */
    ne.ncr = 0;
    ne.cr &= (uint8_t)~CR_TXP;
    ne.isr |= ISR_PTX;
    update_irq();
}

static void command(uint8_t v)
{
    if (v & CR_STP) {
        ne.cr = (uint8_t)((ne.cr & ~CR_STA) | CR_STP);
        ne.isr |= ISR_RST;
    } else if (v & CR_STA) {
        ne.cr = (uint8_t)((ne.cr & ~CR_STP) | CR_STA);
        ne.isr &= (uint8_t)~ISR_RST;
    }
    ne.cr = (uint8_t)((ne.cr & (CR_STP | CR_STA | CR_TXP)) | (v & 0xF8));
    int rd = (v >> 3) & 7;
    if (rd == 1 || rd == 2) {               /* remote read, write */
        ne.crda = ne.rsar;
        if (ne.rbcr == 0) {
            ne.isr |= ISR_RDC;
        }
    } else if (rd == 3) {                   /* send packet: the frame at BNRY by remote read */
        ne.rsar = ne.crda = (uint16_t)(ne.bnry << 8);
        ne.rbcr = (uint16_t)(mem_read((uint16_t)(ne.crda + 2)) | mem_read((uint16_t)(ne.crda + 3)) << 8);
    } else if (rd >= 4 && ne.rbcr == 0 && !(v & CR_STP)) {
        /* "Abort/complete remote DMA" with no bytes left completes it: RDC.
         * Windows NT 3.51's NE2000 check (MSNCDET) clears the byte count,
         * unmasks every interrupt and writes 22h, its IRQ trapped, and
         * without an interrupt Setup said "The current netcard parameters
         * are not verifiably correct"; Linux's ne.c acknowledges RDC after
         * writing 22h, before its own transfers, for the same reason */
        ne.isr |= ISR_RDC;
    }
    if ((v & CR_TXP) && (ne.cr & CR_STA)) {
        ne.cr |= CR_TXP;
        transmit();
    }
    update_irq();
}

/* The remote DMA's next byte, the address wrapping at PSTOP as the ring does */
static void dma_advance(void)
{
    ne.crda++;
    if (ring_valid() && ne.crda == ne.pstop << 8) {
        ne.crda = (uint16_t)(ne.pstart << 8);
    }
    if (ne.rbcr && --ne.rbcr == 0) {
        ne.isr |= ISR_RDC;
        update_irq();
    }
}

static uint8_t data_read(void)
{
    uint8_t v = mem_read(ne.crda);
    dma_advance();
    return v;
}

static void data_write(uint8_t v)
{
    mem_write(ne.crda, v);
    dma_advance();
}

/* In word mode (DCR's WTS) every access to the data port is a 16-bit
 * transfer, a byte IN its low byte (Crynwr's driver reads the PROM so, a
 * byte at a time from every other address); in byte mode a word IN is two
 * transfers */
uint16_t ne2000_read_word(void)
{
    uint16_t lo = data_read();
    return (uint16_t)(lo | data_read() << 8);
}

void ne2000_write_word(uint16_t v)
{
    data_write((uint8_t)v);
    data_write((uint8_t)(v >> 8));
}

static uint8_t data_read_byte(void)
{
    return (ne.dcr & 1) ? (uint8_t)ne2000_read_word() : data_read();
}

static void data_write_byte(uint8_t v)
{
    if (ne.dcr & 1) {
        ne2000_write_word(v);
    } else {
        data_write(v);
    }
}

bool ne2000_data_port(uint16_t port)
{
    return ne.present && (port & 0x3F8) == NE_BASE + 0x10;
}

bool ne2000_in(uint16_t port, uint8_t *v)
{
    if (!ne.present || (port & 0x3E0) != NE_BASE) {
        return false;
    }
    int r = port & 0x1F;
    if (r >= 0x18) {                        /* the reset port */
        ne2000_reset();
        *v = 0;
        return true;
    }
    if (r >= 0x10) {
        *v = data_read_byte();
        return true;
    }
    int page = ne.cr >> 6;
    if (r == 0) {
        *v = ne.cr;
    } else if (page == 0) {
        switch (r) {
        case 0x03: *v = ne.bnry; break;
        case 0x04: *v = ne.tsr; break;
        case 0x05: *v = ne.ncr; break;
        case 0x07: *v = ne.isr; break;
        case 0x08: *v = (uint8_t)ne.crda; break;
        case 0x09: *v = (uint8_t)(ne.crda >> 8); break;
        case 0x0C: *v = ne.rsr; break;
        case 0x0D: case 0x0E: case 0x0F: *v = ne.cntr[r - 0x0D]; break;
        case 0x0A: case 0x0B: *v = 0xFF; break;
        default: *v = 0; break;             /* CLDA, FIFO */
        }
    } else if (page == 1) {
        *v = r <= 6 ? ne.par[r - 1] : r == 7 ? ne.curr : ne.mar[r - 8];
    } else if (page == 2) {
        switch (r) {
        case 0x01: *v = ne.pstart; break;
        case 0x02: *v = ne.pstop; break;
        case 0x04: *v = ne.tpsr; break;
        case 0x0C: *v = ne.rcr | 0xC0; break;
        case 0x0D: *v = ne.tcr | 0xE0; break;
        case 0x0E: *v = ne.dcr | 0x80; break;
        case 0x0F: *v = ne.imr | 0x80; break;
        default: *v = 0; break;
        }
    } else {
        *v = 0xFF;
    }
    return true;
}

bool ne2000_out(uint16_t port, uint8_t v)
{
    if (!ne.present || (port & 0x3E0) != NE_BASE) {
        return false;
    }
    int r = port & 0x1F;
    if (r >= 0x18) {
        ne2000_reset();
        return true;
    }
    if (r >= 0x10) {
        data_write_byte(v);
        return true;
    }
    if (r == 0) {
        command(v);
        return true;
    }
    int page = ne.cr >> 6;
    if (page == 0) {
        switch (r) {
        case 0x01: ne.pstart = v; break;
        case 0x02: ne.pstop = v; break;
        case 0x03: ne.bnry = v; break;
        case 0x04: ne.tpsr = v; break;
        case 0x05: ne.tbcr = (uint16_t)((ne.tbcr & 0xFF00) | v); break;
        case 0x06: ne.tbcr = (uint16_t)((ne.tbcr & 0x00FF) | v << 8); break;
        case 0x07: ne.isr &= (uint8_t)~(v & 0x7F); update_irq(); break;     /* (RST isn't cleared so) */
        case 0x08: ne.rsar = (uint16_t)((ne.rsar & 0xFF00) | v); ne.crda = ne.rsar; break;
        case 0x09: ne.rsar = (uint16_t)((ne.rsar & 0x00FF) | v << 8); ne.crda = ne.rsar; break;
        case 0x0A: ne.rbcr = (uint16_t)((ne.rbcr & 0xFF00) | v); break;
        case 0x0B: ne.rbcr = (uint16_t)((ne.rbcr & 0x00FF) | v << 8); break;
        case 0x0C: ne.rcr = v & 0x3F; break;
        case 0x0D: ne.tcr = v & 0x1F; break;
        case 0x0E: ne.dcr = v & 0x7F; break;
        case 0x0F: ne.imr = v & 0x7F; update_irq(); break;
        }
    } else if (page == 1) {
        if (r <= 6) {
            ne.par[r - 1] = v;
        } else if (r == 7) {
            ne.curr = v;
        } else {
            ne.mar[r - 8] = v;
        }
    }
    return true;
}
