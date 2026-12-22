/* Secondary IDE master, IRQ 15. Read-only data CDs, 12-byte packets,
 * PIO only. The drive is there from power-on with pc_config_t.cdrom (empty:
 * NOT READY), else it appears when the first image is attached. */
#include "pc_internal.h"
#include <string.h>

enum { ERR = 1, DRQ = 8, READY = 0x40, BUSY = 0x80, BLOCK = 2048 };
enum phase { IDLE, PACKET, EXECUTE, DATA, IDENTIFY, NEXT, FINISH };

static struct {
    FILE *file;
    char path[512];
    uint32_t blocks, reads;
    bool present, changed, tray, irq;
    uint8_t control, select, feature, error, reason, sector, status;
    uint16_t count, limit;
    uint8_t key, asc, packet[12], buf[BLOCK];
    enum phase phase;
    uint64_t when, swapped;             /* (a disc for another: the tray out till then) */
    uint32_t lba, remaining;
    unsigned pos, end, len;
} cd;

static void irq(bool on)
{
    cd.irq = on;
    pic_irq(15, on && !(cd.control & 2));
}

static void signature(void)
{
    cd.reason = cd.sector = 1;
    cd.count = 0xEB14;
    cd.error = 1;
    cd.status = READY;
    cd.phase = IDLE;
    cd.when = NEVER;
    cd.remaining = 0;
    irq(false);
}

void atapi_reset(void)
{
    if (pc.cfg.cdrom && pc.cfg.board == PC_AT) {
        cd.present = true;
    }
    cd.select = 0xA0;
    cd.control = cd.feature = cd.key = cd.asc = 0;
    cd.changed = false;
    signature();
}

bool pc_cd_insert(const char *path)
{
    if (!path || strlen(path) >= sizeof(cd.path)) {
        return false;
    }
    FILE *f = fopen(path, "rb");
    if (!f) {
        return false;
    }
    long size = fseek(f, 0, SEEK_END) == 0 ? ftell(f) : -1;
    if (size <= 0 || size % BLOCK || (unsigned long)size / BLOCK > UINT32_MAX) {
        fclose(f);
        return false;
    }
    if (cd.file) {
        /* Another disc for the one in: out and in again, as by hand, the
         * drive empty for 4.5 s (NT 4.0 polls every 4: seeing it empty it lets
         * the old volume go, and mounts the new one as into an empty drive;
         * the change found by a program's request instead said "The volume
         * ... has been externally altered" or "The wrong diskette is in the
         * drive") */
        fclose(cd.file);
        cd.swapped = pc_now() + pc.hz * 9 / 2;
    }
    cd.file = f;
    cd.blocks = (uint32_t)(size / BLOCK);
    cd.reads = 0;
    strcpy(cd.path, path);
    cd.tray = false;
    if (!cd.present) {
        cd.present = true;
        atapi_reset();
    } else {
        cd.changed = true;
    }
    return true;
}

/* Out: NOT READY from now on, without the UNIT ATTENTION a disc going in
 * gives (an ATAPI drive's, SFF-8020i: NT 4.0's CDFS said "The parameter is
 * incorrect" for an empty drive after one) */
void pc_cd_eject(void)
{
    cd.swapped = 0;
    if (cd.file) {
        fclose(cd.file);
        cd.file = NULL;
        cd.blocks = 0;
        cd.tray = true;
    }
}

const char *pc_cd_path(void) { return cd.file ? cd.path : NULL; }
uint32_t pc_cd_blocks(void) { return cd.blocks; }
uint32_t pc_cd_reads(void) { return cd.reads; }

static unsigned be16(const uint8_t *p)
{
    return (unsigned)p[0] << 8 | p[1];
}

static uint32_t be32(const uint8_t *p)
{
    return (uint32_t)be16(p) << 16 | be16(p + 2);
}

static void store32(uint8_t *p, uint32_t n)
{
    p[0] = (uint8_t)(n >> 24);
    p[1] = (uint8_t)(n >> 16);
    p[2] = (uint8_t)(n >> 8);
    p[3] = (uint8_t)n;
}

static void later(enum phase phase)
{
    cd.phase = phase;
    cd.status = BUSY;
    cd.when = pc_now() + pc.hz / 50000;
    pc_schedule(cd.when);
}

static void complete(uint8_t error)
{
    cd.phase = IDLE;
    cd.status = READY | (error ? ERR : 0);
    cd.reason = 3;
    cd.error = error;
    cd.remaining = 0;
    irq(true);
}

static void fail(uint8_t key, uint8_t asc)
{
    cd.key = key;
    cd.asc = asc;
    complete((uint8_t)(key << 4));
}

/* One interrupt per data phase, respecting the host's byte count even
 * when it wants several phases per sector. */
static void data_in(void)
{
    unsigned n = cd.len - cd.pos;
    if (n > cd.limit) {
        n = cd.limit;
    }
    cd.end = cd.pos + n;
    cd.count = (uint16_t)n;
    cd.reason = 2;
    cd.phase = DATA;
    cd.status = READY | DRQ;
    irq(true);
}

static void reply(unsigned size, unsigned allocation)
{
    cd.pos = 0;
    cd.len = size < allocation ? size : allocation;
    if (cd.len) {
        data_in();
    } else {
        complete(0);
    }
}

static void next_block(void)
{
    if (!cd.file || cd.tray || cd.changed || cd.swapped) {
        fail(2, 0x3A);
    } else if (fseek(cd.file, (long)cd.lba * BLOCK, SEEK_SET) ||
               fread(cd.buf, 1, BLOCK, cd.file) != BLOCK) {
        fail(3, 0x11);
    } else {
        cd.lba++;
        cd.remaining--;
        cd.reads++;
        reply(BLOCK, BLOCK);
    }
}

static void toc_address(uint8_t *p, uint32_t block, bool msf)
{
    if (msf) {
        block += 150;
        p[1] = (uint8_t)(block / 4500);
        p[2] = (uint8_t)(block / 75 % 60);
        p[3] = (uint8_t)(block % 75);
    } else {
        store32(p, block);
    }
}

static void execute(void)
{
    const uint8_t *p = cd.packet;
    uint8_t *b = cd.buf;
    memset(b, 0, BLOCK);
    if (p[0] == 0x12) {                 /* INQUIRY */
        b[0] = 5; b[1] = 0x80; b[2] = 2; b[3] = 2; b[4] = 31;
        memcpy(b + 8, "SDLPC   ATAPI CD-ROM    1.00", 28);
        reply(36, p[4]);
        return;
    }
    if (p[0] == 3) {                    /* REQUEST SENSE */
        b[0] = 0x70; b[2] = cd.key; b[7] = 10; b[12] = cd.asc;
        cd.key = cd.asc = 0;
        reply(18, p[4]);
        return;
    }
    if (p[0] == 0x1B) {                 /* START STOP UNIT */
        if (p[4] & 2) {
            cd.tray = !(p[4] & 1);
            cd.changed = true;
        }
        complete(0);
        return;
    }
    if (p[0] == 0x5A) {                 /* MODE SENSE(10), capabilities */
        unsigned page = p[2] & 63;
        if (page != 0x2A && page != 0x3F) {
            fail(5, 0x24);
            return;
        }
        b[1] = 26; b[8] = 0x2A; b[9] = 18;
        b[14] = 0x28;                   /* tray, eject */
        b[16] = b[22] = 0x02; b[17] = b[23] = 0x58; /* 600 KB/s */
        reply(28, be16(p + 7));
        return;
    }
    if (cd.swapped && pc_now() < cd.swapped) {
        fail(2, 0x3A);                  /* (the tray out) */
        return;
    }
    cd.swapped = 0;
    if (cd.changed) {
        cd.changed = false;
        fail(6, 0x28);
        return;
    }
    if (!cd.file || cd.tray) {
        fail(2, 0x3A);
        return;
    }
    switch (p[0]) {
    case 0:                             /* TEST UNIT READY */
    case 0x1E:                          /* PREVENT/ALLOW */
        complete(0);
        break;
    case 0x2B:                          /* SEEK(10): nothing to wait for */
        if (be32(p + 2) >= cd.blocks) {
            fail(5, 0x21);
        } else {
            complete(0);
        }
        break;
    case 0x42: {                        /* READ SUB-CHANNEL: no audio, at the start */
        /* MSCDEX asks it for its audio status; ILLEGAL REQUEST made UDVD2
         * reset the drive each time */
        unsigned format = p[3];
        b[1] = 0x15;                    /* no current audio status */
        if (!(p[2] & 0x40)) {           /* the header alone */
            reply(4, be16(p + 7));
        } else if (format == 1) {       /* the current position: track 1, index 1 */
            b[3] = 12;
            b[4] = 1; b[5] = 0x14; b[6] = 1; b[7] = 1;
            toc_address(b + 8, 0, (p[1] & 2) != 0);     /* (the relative address 0) */
            reply(16, be16(p + 7));
        } else if (format == 2 || format == 3) {  /* no catalogue number or ISRC */
            b[3] = 20;
            b[4] = (uint8_t)format;
            reply(24, be16(p + 7));
        } else {
            fail(5, 0x24);
        }
        break;
    }
    case 0x25:                          /* READ CAPACITY */
        store32(b, cd.blocks - 1);
        store32(b + 4, BLOCK);
        reply(8, 8);
        break;
    case 0x28: case 0xA8:               /* READ(10), READ(12) */
        cd.lba = be32(p + 2);
        cd.remaining = p[0] == 0x28 ? be16(p + 7) : be32(p + 6);
        if (!cd.remaining) {
            complete(0);
        } else if (cd.lba >= cd.blocks || cd.remaining > cd.blocks - cd.lba) {
            fail(5, 0x21);
        } else {
            next_block();
        }
        break;
    case 0x43: {                        /* READ TOC, single data track */
        unsigned format = (p[2] & 15) ? p[2] & 15 : p[9] >> 6;
        if (format > 1 || (p[6] > 1 && p[6] != 0xAA)) {
            fail(5, 0x24);
            break;
        }
        bool lead = p[6] == 0xAA, msf = (p[1] & 2) != 0;
        b[2] = b[3] = 1;
        b[5] = 0x14; b[6] = lead ? 0xAA : 1;
        toc_address(b + 8, lead ? cd.blocks : 0, msf);
        if (!lead && !format) {
            b[13] = 0x14; b[14] = 0xAA;
            toc_address(b + 16, cd.blocks, msf);
        }
        b[1] = lead || format ? 10 : 18;
        reply(b[1] + 2, be16(p + 7));
        break;
    }
    default:
        fail(5, 0x20);
    }
}

uint64_t atapi_next_event(void) { return cd.present ? cd.when : NEVER; }

void atapi_event(uint64_t now)
{
    if (!cd.present || now < cd.when) {
        return;
    }
    cd.when = NEVER;
    switch (cd.phase) {
    case EXECUTE: execute(); break;
    case NEXT:
        if (cd.pos < cd.len) {
            data_in();
        } else {
            next_block();
        }
        break;
    case FINISH: complete(0); break;
    default: break;
    }
}

static void identify(void)
{
    uint8_t *b = cd.buf;
    memset(b, 0, 512);
    b[0] = 0x80; b[1] = 0x85;           /* removable CD, 12-byte DRQ by polling */
    memset(b + 20, ' ', 20);
    memset(b + 46, ' ', 48);
    const char *model = "SDLPC ATAPI CD-ROM", *firmware = "1.00";
    for (unsigned i = 0; model[i]; i++) {
        b[54 + (i ^ 1)] = (uint8_t)model[i];
    }
    for (unsigned i = 0; firmware[i]; i++) {
        b[46 + (i ^ 1)] = (uint8_t)firmware[i];
    }
    b[99] = 2;                          /* LBA, no DMA */
    cd.phase = IDENTIFY;
    cd.pos = 0;
    cd.end = 512;
    cd.status = READY | DRQ;
    irq(true);
}

static void command(uint8_t cmd)
{
    irq(false);
    cd.when = NEVER;
    cd.error = 0;
    cd.remaining = cd.pos = 0;
    switch (cmd) {
    case 0x08: signature(); break;
    case 0x90: signature(); irq(true); break;
    case 0xEC: signature(); complete(4); cd.reason = 1; break;
    case 0xA1: identify(); break;
    case 0xA0:
        if (cd.feature & 1) {
            complete(4);
            break;
        }
        cd.limit = cd.count ? cd.count & 0xFFFE : 0xFFFE;
        if (!cd.limit) {
            complete(4);
            break;
        }
        cd.phase = PACKET;
        cd.reason = 1;
        cd.status = READY | DRQ;
        break;
    case 0xEF:                          /* SET FEATURES, PIO mode */
        complete(cd.feature == 3 && cd.reason < 16 ? 0 : 4);
        break;
    default: complete(4);
    }
}

static uint8_t read_data(void)
{
    if (cd.phase != IDENTIFY && cd.phase != DATA) {
        return 0xFF;
    }
    uint8_t v = cd.buf[cd.pos++];
    if (cd.pos == cd.end) {
        irq(false);
        if (cd.phase == IDENTIFY) {
            cd.phase = IDLE;
            cd.status = READY;
        } else {
            later(cd.pos < cd.len || cd.remaining ? NEXT : FINISH);
        }
    }
    return v;
}

uint16_t atapi_read_word(void)
{
    if (!cd.present || (cd.select & 16)) {
        return 0xFFFF;
    }
    uint16_t lo = read_data();
    return lo | (uint16_t)read_data() << 8;
}

static void write_data(uint8_t v)
{
    if (cd.phase == PACKET) {
        cd.packet[cd.pos++] = v;
        if (cd.pos == 12) {
            later(EXECUTE);
        }
    }
}

void atapi_write_word(uint16_t v)
{
    if (cd.present && !(cd.select & 16)) {
        write_data((uint8_t)v);
        write_data((uint8_t)(v >> 8));
    }
}

bool atapi_in(uint16_t port, uint8_t *v)
{
    if (!cd.present || ((port & 0xFFF8) != 0x170 && port != 0x376)) {
        return false;
    }
    if (cd.select & 16) {
        *v = 0;
        return true;
    }
    switch (port) {
    case 0x170: *v = read_data(); break;
    case 0x171: *v = cd.error; break;
    case 0x172: *v = cd.reason; break;
    case 0x173: *v = cd.sector; break;
    case 0x174: *v = (uint8_t)cd.count; break;
    case 0x175: *v = (uint8_t)(cd.count >> 8); break;
    case 0x176: *v = cd.select; break;
    case 0x177: irq(false); /* fall through */
    default: *v = cd.status;
    }
    return true;
}

bool atapi_out(uint16_t port, uint8_t v)
{
    if (!cd.present || ((port & 0xFFF8) != 0x170 && port != 0x376)) {
        return false;
    }
    if (port == 0x376) {
        bool reset = (cd.control & 4) != 0;
        cd.control = v;
        if (v & 4) {
            signature();
            cd.status = BUSY;
        } else if (reset) {
            cd.select = 0xA0;
            signature();
        } else {
            irq(cd.irq);
        }
    } else if (port == 0x176) {
        cd.select = v;
    } else if (!(cd.select & 16) && !(cd.control & 4)) {
        switch (port) {
        case 0x170: write_data(v); break;
        case 0x171: cd.feature = v; break;
        case 0x172: cd.reason = v; break;
        case 0x173: cd.sector = v; break;
        case 0x174: cd.count = (cd.count & 0xFF00) | v; break;
        case 0x175: cd.count = (cd.count & 0xFF) | (uint16_t)v << 8; break;
        case 0x177: command(v); break;
        }
    }
    return true;
}
