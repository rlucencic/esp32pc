/* Secondary IDE master, IRQ 15. Read-only data and audio CDs (.iso and
 * .cue/.bin), 12-byte packets, PIO only. The drive is there from power-on
 * with pc_config_t.cdrom (empty: NOT READY), else it appears when the first
 * image is attached. */
#include "pc_internal.h"
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

enum {
    ERR = 1, DRQ = 8, READY = 0x40, BUSY = 0x80,
    BLOCK = 2048, RAW_SECTOR = 2352, CDDA_SAMPLES = 588,
    MAX_TRACKS = 99, MAX_FILES = 99,
};
enum {
    AUDIO_PLAYING = 0x11, AUDIO_PAUSED = 0x12,
    AUDIO_COMPLETED = 0x13, AUDIO_NONE = 0x15,
};
enum phase { IDLE, PACKET, EXECUTE, DATA, DATA_OUT, IDENTIFY, NEXT, FINISH };

typedef struct {
    FILE *data_fp;
    FILE *audio_fp;
    uint64_t size;
} cd_file_t;

typedef struct {
    uint8_t num;            /* 1..99 */
    bool audio;             /* true = CD-DA (2352B), false = data */
    uint16_t sector_size;   /* 2048 or 2352 */
    uint16_t data_offset;   /* 0 (MODE1/2048 or AUDIO), 16 (MODE1/2352), 24 (MODE2/2352) */
    uint32_t pregap_lba;    /* disc LBA of INDEX 00 (or start_lba) */
    uint32_t start_lba;     /* disc LBA of INDEX 01 */
    uint32_t length;        /* sectors from start_lba to next track's pregap_lba / disc end */
    uint64_t file_offset;   /* byte offset in file of INDEX 01 */
    int file_idx;
} cd_track_t;

static struct {
    cd_file_t files[MAX_FILES];
    int n_files;
    cd_track_t tracks[MAX_TRACKS];
    int n_tracks;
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

    /* CD-DA playback (shared with audio thread under audio_lock) */
    volatile uint8_t audio_lock;
    uint8_t audio_status;
    uint8_t audio_vol[2];               /* channel 0, 1 volume (0..255) */
    uint32_t audio_lba, audio_end;
    int16_t audio_sec[CDDA_SAMPLES * 2];
    unsigned audio_sec_pos;
} cd;

static void audio_lock(void)
{
    while (__atomic_test_and_set(&cd.audio_lock, __ATOMIC_ACQUIRE)) {
    }
}

static void audio_unlock(void)
{
    __atomic_clear(&cd.audio_lock, __ATOMIC_RELEASE);
}

static void audio_stop(uint8_t new_status)
{
    audio_lock();
    cd.audio_status = new_status;
    cd.audio_sec_pos = CDDA_SAMPLES;
    audio_unlock();
}

static bool has_media(void)
{
    return cd.n_files > 0 && cd.n_tracks > 0;
}

static void close_media(void)
{
    audio_lock();
    cd.audio_status = AUDIO_NONE;
    cd.audio_sec_pos = CDDA_SAMPLES;
    for (int i = 0; i < cd.n_files; i++) {
        if (cd.files[i].data_fp) {
            fclose(cd.files[i].data_fp);
            cd.files[i].data_fp = NULL;
        }
        if (cd.files[i].audio_fp) {
            fclose(cd.files[i].audio_fp);
            cd.files[i].audio_fp = NULL;
        }
        cd.files[i].size = 0;
    }
    cd.n_files = 0;
    cd.n_tracks = 0;
    cd.blocks = 0;
    audio_unlock();
}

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
    cd.audio_vol[0] = cd.audio_vol[1] = 0xFF;
    audio_stop(AUDIO_NONE);
    signature();
}

/* ---- CUE/BIN and ISO loader ---- */

static bool parse_msf(const char *s, uint32_t *out)
{
    unsigned m = 0, sec = 0, f = 0;
    if (sscanf(s, "%u:%u:%u", &m, &sec, &f) != 3 || sec >= 60 || f >= 75) {
        return false;
    }
    *out = m * 4500u + sec * 75u + f;
    return true;
}

static void resolve_cue_file(const char *cue_path, const char *name, char *out, size_t out_sz)
{
    if (name[0] == '/' || name[0] == '\\' || (isalpha((unsigned char)name[0]) && name[1] == ':')) {
        snprintf(out, out_sz, "%s", name);
        return;
    }
    const char *slash = strrchr(cue_path, '/');
    const char *bslash = strrchr(cue_path, '\\');
    if (bslash && (!slash || bslash > slash)) {
        slash = bslash;
    }
    if (slash) {
        size_t dir_len = (size_t)(slash - cue_path + 1);
        if (dir_len + strlen(name) < out_sz) {
            memcpy(out, cue_path, dir_len);
            strcpy(out + dir_len, name);
            return;
        }
    }
    snprintf(out, out_sz, "%s", name);
}

static bool open_bin_file(const char *path, cd_file_t *out)
{
    FILE *df = fopen(path, "rb");
    if (!df) {
        return false;
    }
    if (fseeko(df, 0, SEEK_END) != 0) {
        fclose(df);
        return false;
    }
    off_t sz = ftello(df);
    if (sz <= 0) {
        fclose(df);
        return false;
    }
    FILE *af = fopen(path, "rb");
    if (!af) {
        fclose(df);
        return false;
    }
    out->data_fp = df;
    out->audio_fp = af;
    out->size = (uint64_t)sz;
    return true;
}

typedef struct {
    cd_file_t files[MAX_FILES];
    int n_files;
    cd_track_t tracks[MAX_TRACKS];
    int n_tracks;
    uint32_t total_blocks;
} parsed_cd_t;

static void free_parsed(parsed_cd_t *p)
{
    for (int i = 0; i < p->n_files; i++) {
        if (p->files[i].data_fp) fclose(p->files[i].data_fp);
        if (p->files[i].audio_fp) fclose(p->files[i].audio_fp);
    }
    memset(p, 0, sizeof(*p));
}

static bool parse_cue(const char *cue_path, parsed_cd_t *out)
{
    memset(out, 0, sizeof(*out));
    FILE *f = fopen(cue_path, "r");
    if (!f) {
        return false;
    }
    /* Per-track raw parsed metadata before resolving lengths and LBAs */
    struct {
        uint8_t num;
        bool audio;
        uint16_t sector_size, data_offset;
        int file_idx;
        bool has_idx0, has_idx1;
        uint32_t idx0, idx1, pregap;
    } raw[MAX_TRACKS];
    int nt = 0, cur_file = -1;
    char line[1024];

    while (fgets(line, sizeof(line), f)) {
        char *p = line;
        while (*p && isspace((unsigned char)*p)) p++;
        if (!*p || !strncasecmp(p, "REM", 3)) {
            continue;
        }
        if (!strncasecmp(p, "FILE", 4) && isspace((unsigned char)p[4])) {
            p += 4;
            while (*p && isspace((unsigned char)*p)) p++;
            char fname[512];
            size_t len = 0;
            if (*p == '"') {
                p++;
                while (*p && *p != '"' && len + 1 < sizeof(fname)) {
                    fname[len++] = *p++;
                }
                fname[len] = 0;
            } else {
                while (*p && !isspace((unsigned char)*p) && len + 1 < sizeof(fname)) {
                    fname[len++] = *p++;
                }
                fname[len] = 0;
            }
            if (!fname[0] || out->n_files >= MAX_FILES) {
                fclose(f);
                free_parsed(out);
                return false;
            }
            char resolved[1024];
            resolve_cue_file(cue_path, fname, resolved, sizeof(resolved));
            if (!open_bin_file(resolved, &out->files[out->n_files])) {
                fclose(f);
                free_parsed(out);
                return false;
            }
            cur_file = out->n_files++;
        } else if (!strncasecmp(p, "TRACK", 5) && isspace((unsigned char)p[5])) {
            unsigned num = 0;
            char mode[32] = { 0 };
            if (cur_file < 0 || nt >= MAX_TRACKS || sscanf(p + 5, "%u %31s", &num, mode) != 2 ||
                num < 1 || num > 99) {
                fclose(f);
                free_parsed(out);
                return false;
            }
            memset(&raw[nt], 0, sizeof(raw[nt]));
            raw[nt].num = (uint8_t)num;
            raw[nt].file_idx = cur_file;
            if (!strcasecmp(mode, "AUDIO")) {
                raw[nt].audio = true;
                raw[nt].sector_size = RAW_SECTOR;
                raw[nt].data_offset = 0;
            } else if (!strcasecmp(mode, "MODE1/2048")) {
                raw[nt].audio = false;
                raw[nt].sector_size = BLOCK;
                raw[nt].data_offset = 0;
            } else if (!strcasecmp(mode, "MODE1/2352")) {
                raw[nt].audio = false;
                raw[nt].sector_size = RAW_SECTOR;
                raw[nt].data_offset = 16;
            } else if (!strcasecmp(mode, "MODE2/2352")) {
                raw[nt].audio = false;
                raw[nt].sector_size = RAW_SECTOR;
                raw[nt].data_offset = 24;
            } else {
                fclose(f);
                free_parsed(out);
                return false;
            }
            nt++;
        } else if (!strncasecmp(p, "PREGAP", 6) && isspace((unsigned char)p[6]) && nt > 0) {
            uint32_t pg = 0;
            if (parse_msf(p + 6, &pg)) {
                raw[nt - 1].pregap = pg;
            }
        } else if (!strncasecmp(p, "INDEX", 5) && isspace((unsigned char)p[5]) && nt > 0) {
            unsigned idx = 0;
            char ts[32] = { 0 };
            uint32_t frames = 0;
            if (sscanf(p + 5, "%u %31s", &idx, ts) == 2 && parse_msf(ts, &frames)) {
                if (idx == 0) {
                    raw[nt - 1].has_idx0 = true;
                    raw[nt - 1].idx0 = frames;
                } else if (idx == 1) {
                    raw[nt - 1].has_idx1 = true;
                    raw[nt - 1].idx1 = frames;
                }
            }
        }
    }
    fclose(f);

    if (nt == 0) {
        free_parsed(out);
        return false;
    }

    /* Compute each track's disc LBA, file byte offset, and sector length */
    uint32_t cur_lba = 0;
    for (int i = 0; i < nt; i++) {
        cd_track_t *t = &out->tracks[i];
        t->num = raw[i].num;
        t->audio = raw[i].audio;
        t->sector_size = raw[i].sector_size;
        t->data_offset = raw[i].data_offset;
        t->file_idx = raw[i].file_idx;

        bool same_file_prev = i > 0 && raw[i].file_idx == raw[i - 1].file_idx;
        if (!same_file_prev) {
            /* Track starts in a new FILE */
            uint32_t idx0 = raw[i].has_idx0 ? raw[i].idx0 : 0;
            uint32_t idx1 = raw[i].has_idx1 ? raw[i].idx1 : idx0;
            uint32_t pg = raw[i].pregap + (idx1 > idx0 ? idx1 - idx0 : 0);
            t->pregap_lba = cur_lba;
            t->start_lba = cur_lba + pg;
            t->file_offset = (uint64_t)idx1 * t->sector_size;
        } else {
            /* Track shares FILE with previous track */
            uint32_t idx0 = raw[i].has_idx0 ? raw[i].idx0 : raw[i].idx1;
            uint32_t idx1 = raw[i].has_idx1 ? raw[i].idx1 : idx0;
            uint32_t prev_idx1 = raw[i - 1].has_idx1 ? raw[i - 1].idx1 : 0;
            uint32_t prev_sectors = idx0 > prev_idx1 ? idx0 - prev_idx1 : 0;
            uint32_t pg_in_file = idx1 > idx0 ? idx1 - idx0 : 0;
            out->tracks[i - 1].length = prev_sectors;
            cur_lba = out->tracks[i - 1].start_lba + prev_sectors;
            t->pregap_lba = cur_lba;
            t->start_lba = cur_lba + raw[i].pregap + pg_in_file;
            t->file_offset = out->tracks[i - 1].file_offset +
                             (uint64_t)prev_sectors * out->tracks[i - 1].sector_size +
                             (uint64_t)pg_in_file * t->sector_size;
        }

        /* If this is the last track in its file, compute its length from file size */
        bool last_in_file = (i + 1 == nt) || (raw[i + 1].file_idx != raw[i].file_idx);
        if (last_in_file) {
            uint64_t fsz = out->files[t->file_idx].size;
            if (t->file_offset > fsz) {
                free_parsed(out);
                return false;
            }
            t->length = (uint32_t)((fsz - t->file_offset) / t->sector_size);
            cur_lba = t->start_lba + t->length;
        }
    }

    out->n_tracks = nt;
    out->total_blocks = cur_lba;
    return out->total_blocks > 0;
}

static bool is_cue_path(const char *path)
{
    size_t n = strlen(path);
    return n > 4 && !strcasecmp(path + n - 4, ".cue");
}

bool pc_cd_insert(const char *path)
{
    if (!path || strlen(path) >= sizeof(cd.path)) {
        return false;
    }
    parsed_cd_t parsed;
    if (is_cue_path(path)) {
        if (!parse_cue(path, &parsed)) {
            return false;
        }
    } else {
        memset(&parsed, 0, sizeof(parsed));
        if (!open_bin_file(path, &parsed.files[0])) {
            return false;
        }
        if (parsed.files[0].size % BLOCK || parsed.files[0].size / BLOCK > UINT32_MAX) {
            free_parsed(&parsed);
            return false;
        }
        parsed.n_files = 1;
        parsed.n_tracks = 1;
        parsed.tracks[0].num = 1;
        parsed.tracks[0].audio = false;
        parsed.tracks[0].sector_size = BLOCK;
        parsed.tracks[0].data_offset = 0;
        parsed.tracks[0].pregap_lba = 0;
        parsed.tracks[0].start_lba = 0;
        parsed.tracks[0].length = (uint32_t)(parsed.files[0].size / BLOCK);
        parsed.tracks[0].file_offset = 0;
        parsed.tracks[0].file_idx = 0;
        parsed.total_blocks = parsed.tracks[0].length;
    }

    bool had_media = has_media();
    close_media();
    if (had_media) {
        /* Another disc for the one in: out and in again, as by hand, the
         * drive empty for 4.5 s (NT 4.0 polls every 4: seeing it empty it lets
         * the old volume go, and mounts the new one as into an empty drive) */
        cd.swapped = pc_now() + pc.hz * 9 / 2;
    }

    audio_lock();
    memcpy(cd.files, parsed.files, (size_t)parsed.n_files * sizeof(cd_file_t));
    cd.n_files = parsed.n_files;
    memcpy(cd.tracks, parsed.tracks, (size_t)parsed.n_tracks * sizeof(cd_track_t));
    cd.n_tracks = parsed.n_tracks;
    cd.blocks = parsed.total_blocks;
    cd.audio_status = AUDIO_NONE;
    cd.audio_sec_pos = CDDA_SAMPLES;
    audio_unlock();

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
    if (has_media()) {
        close_media();
        cd.tray = true;
    }
}

const char *pc_cd_path(void) { return has_media() ? cd.path : NULL; }
uint32_t pc_cd_blocks(void) { return cd.blocks; }
uint32_t pc_cd_reads(void) { return cd.reads; }

/* ---- Track lookup & CD-DA audio mixing ---- */

static const cd_track_t *track_for_lba(uint32_t lba)
{
    for (int i = 0; i < cd.n_tracks; i++) {
        const cd_track_t *t = &cd.tracks[i];
        uint32_t end = (i + 1 < cd.n_tracks) ? cd.tracks[i + 1].pregap_lba : cd.blocks;
        if (lba >= t->pregap_lba && lba < end) {
            return t;
        }
    }
    return NULL;
}

void atapi_audio_mix(int16_t *dst, int n)
{
    if (n <= 0) {
        return;
    }
    audio_lock();
    if (cd.audio_status != AUDIO_PLAYING || !has_media()) {
        audio_unlock();
        return;
    }
    int vol_l = cd.audio_vol[0];
    int vol_r = cd.audio_vol[1];
    for (int i = 0; i < n; i++) {
        if (cd.audio_sec_pos >= CDDA_SAMPLES) {
            if (cd.audio_lba >= cd.audio_end) {
                cd.audio_status = AUDIO_COMPLETED;
                break;
            }
            const cd_track_t *t = track_for_lba(cd.audio_lba);
            bool ok = false;
            if (t && t->audio && cd.audio_lba >= t->start_lba) {
                uint64_t off = t->file_offset + (uint64_t)(cd.audio_lba - t->start_lba) * RAW_SECTOR;
                FILE *fp = cd.files[t->file_idx].audio_fp;
                uint8_t raw[RAW_SECTOR];
                if (fp && fseeko(fp, (off_t)off, SEEK_SET) == 0 &&
                    fread(raw, 1, RAW_SECTOR, fp) == RAW_SECTOR) {
                    for (int s = 0; s < CDDA_SAMPLES * 2; s++) {
                        cd.audio_sec[s] = (int16_t)((uint16_t)raw[2 * s] | ((uint16_t)raw[2 * s + 1] << 8));
                    }
                    ok = true;
                }
            }
            if (!ok) {
                memset(cd.audio_sec, 0, sizeof(cd.audio_sec));
            }
            cd.audio_lba++;
            cd.audio_sec_pos = 0;
        }
        int32_t l = (int32_t)cd.audio_sec[2 * cd.audio_sec_pos] * vol_l / 255;
        int32_t r = (int32_t)cd.audio_sec[2 * cd.audio_sec_pos + 1] * vol_r / 255;
        cd.audio_sec_pos++;
        int32_t ml = (int32_t)dst[2 * i] + l;
        int32_t mr = (int32_t)dst[2 * i + 1] + r;
        dst[2 * i] = (int16_t)(ml < -32768 ? -32768 : ml > 32767 ? 32767 : ml);
        dst[2 * i + 1] = (int16_t)(mr < -32768 ? -32768 : mr > 32767 ? 32767 : mr);
    }
    audio_unlock();
}

/* ---- ATAPI protocol ---- */

static unsigned be16(const uint8_t *p)
{
    return (unsigned)p[0] << 8 | p[1];
}

static uint32_t be32(const uint8_t *p)
{
    return (uint32_t)be16(p) << 16 | be16(p + 2);
}

static void store16(uint8_t *p, uint16_t n)
{
    p[0] = (uint8_t)(n >> 8);
    p[1] = (uint8_t)n;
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
    if (!has_media() || cd.tray || cd.changed || cd.swapped) {
        fail(2, 0x3A);
        return;
    }
    const cd_track_t *t = track_for_lba(cd.lba);
    if (!t || t->audio || cd.lba < t->start_lba) {
        fail(5, 0x64);                  /* ILLEGAL MODE FOR THIS TRACK */
        return;
    }
    uint64_t off = t->file_offset + (uint64_t)(cd.lba - t->start_lba) * t->sector_size + t->data_offset;
    FILE *fp = cd.files[t->file_idx].data_fp;
    if (!fp || fseeko(fp, (off_t)off, SEEK_SET) != 0 || fread(cd.buf, 1, BLOCK, fp) != BLOCK) {
        fail(3, 0x11);
    } else {
        cd.lba++;
        cd.remaining--;
        cd.reads++;
        reply(BLOCK, BLOCK);
    }
}

static void toc_address(uint8_t *p, uint32_t block, bool msf, bool relative)
{
    if (msf) {
        if (!relative) {
            block += 150;
        }
        p[0] = 0;
        p[1] = (uint8_t)(block / 4500);
        p[2] = (uint8_t)(block / 75 % 60);
        p[3] = (uint8_t)(block % 75);
    } else {
        store32(p, block);
    }
}

static uint32_t msf_to_lba(uint8_t m, uint8_t s, uint8_t f)
{
    uint32_t total = (uint32_t)m * 4500u + (uint32_t)s * 75u + f;
    return total >= 150 ? total - 150 : 0;
}

static void start_audio(uint32_t start, uint32_t end)
{
    if (start >= cd.blocks || start > end) {
        fail(5, 0x24);
        return;
    }
    if (start == end) {
        audio_stop(AUDIO_NONE);
        complete(0);
        return;
    }
    if (end > cd.blocks) {
        end = cd.blocks;
    }
    const cd_track_t *t = track_for_lba(start);
    if (!t || !t->audio) {
        fail(5, 0x64);                  /* ILLEGAL MODE FOR THIS TRACK */
        return;
    }
    audio_lock();
    cd.audio_lba = start;
    cd.audio_end = end;
    cd.audio_sec_pos = CDDA_SAMPLES;
    cd.audio_status = AUDIO_PLAYING;
    audio_unlock();
    complete(0);
}

static void apply_mode_select(void)
{
    /* Parse 8-byte Mode Parameter Header(10) + mode pages */
    unsigned pos = 8;
    if (cd.len < 8) {
        complete(0);
        return;
    }
    unsigned bd_len = be16(cd.buf + 6);
    pos += bd_len;
    while (pos + 2 <= cd.len) {
        uint8_t page = cd.buf[pos] & 0x3F;
        unsigned plen = cd.buf[pos + 1];
        if (pos + 2 + plen > cd.len) {
            break;
        }
        if (page == 0x0E && plen >= 14) {
            audio_lock();
            cd.audio_vol[0] = cd.buf[pos + 9];
            cd.audio_vol[1] = cd.buf[pos + 11];
            audio_unlock();
        }
        pos += 2 + plen;
    }
    complete(0);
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
            audio_stop(AUDIO_NONE);
        } else if (!(p[4] & 1)) {
            audio_stop(AUDIO_NONE);
        }
        complete(0);
        return;
    }
    if (p[0] == 0x5A) {                 /* MODE SENSE(10) */
        unsigned page = p[2] & 63;
        unsigned pos = 8;
        if (page == 0x0E || page == 0x3F) {
            b[pos + 0] = 0x0E; b[pos + 1] = 14;
            b[pos + 2] = 0x04;          /* IMMED=1 */
            b[pos + 8] = 0x01; b[pos + 9] = cd.audio_vol[0];
            b[pos + 10] = 0x02; b[pos + 11] = cd.audio_vol[1];
            pos += 16;
        }
        if (page == 0x2A || page == 0x3F) {
            b[pos + 0] = 0x2A; b[pos + 1] = 18;
            b[pos + 4] = 0x01;          /* Audio Play supported */
            b[pos + 6] = 0x28;          /* tray, eject */
            b[pos + 8] = b[pos + 14] = 0x02;
            b[pos + 9] = b[pos + 15] = 0x58;    /* 600 KB/s */
            pos += 20;
        }
        if (pos == 8) {
            fail(5, 0x24);
            return;
        }
        store16(b, (uint16_t)(pos - 2));
        reply(pos, be16(p + 7));
        return;
    }
    if (p[0] == 0x55) {                 /* MODE SELECT(10) */
        unsigned len = be16(p + 7);
        if (len == 0) {
            complete(0);
            return;
        }
        if (len > BLOCK) {
            fail(5, 0x24);
            return;
        }
        cd.pos = 0;
        cd.len = len;
        cd.end = len;
        cd.count = (uint16_t)len;
        cd.reason = 0;                  /* CoD=0, IO=0 (host to device) */
        cd.phase = DATA_OUT;
        cd.status = READY | DRQ;
        irq(true);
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
    if (!has_media() || cd.tray) {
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
            audio_stop(AUDIO_NONE);
            complete(0);
        }
        break;
    case 0x42: {                        /* READ SUB-CHANNEL */
        unsigned format = p[3];
        bool msf = (p[1] & 2) != 0;
        audio_lock();
        uint8_t astat = cd.audio_status;
        uint32_t alva = (astat == AUDIO_PLAYING || astat == AUDIO_PAUSED || astat == AUDIO_COMPLETED)
                        ? cd.audio_lba : 0;
        audio_unlock();
        b[1] = astat;
        if (!(p[2] & 0x40)) {           /* the header alone */
            reply(4, be16(p + 7));
        } else if (format == 1) {       /* current position */
            if (alva >= cd.blocks && cd.blocks > 0) {
                alva = cd.blocks - 1;
            }
            const cd_track_t *t = track_for_lba(alva);
            if (!t) {
                t = &cd.tracks[0];
            }
            uint32_t rel = alva >= t->start_lba ? alva - t->start_lba : t->start_lba - alva;
            b[3] = 12;
            b[4] = 1;
            b[5] = t->audio ? 0x10 : 0x14;
            b[6] = t->num;
            b[7] = alva < t->start_lba ? 0 : 1;
            toc_address(b + 8, alva, msf, false);
            toc_address(b + 12, rel, msf, true);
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
        audio_stop(AUDIO_NONE);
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
    case 0x43: {                        /* READ TOC */
        unsigned format = (p[2] & 15) ? p[2] & 15 : p[9] >> 6;
        bool msf = (p[1] & 2) != 0;
        uint8_t start_track = p[6];
        if (format == 1) {              /* multi-session: single session */
            b[2] = 1;
            b[3] = 1;
            b[5] = cd.tracks[0].audio ? 0x10 : 0x14;
            b[6] = cd.tracks[0].num;
            toc_address(b + 8, cd.tracks[0].start_lba, msf, false);
            store16(b, 10);
            reply(12, be16(p + 7));
            break;
        }
        if (format != 0) {
            fail(5, 0x24);
            break;
        }
        uint8_t first = cd.tracks[0].num;
        uint8_t last = cd.tracks[cd.n_tracks - 1].num;
        if (start_track != 0 && start_track != 0xAA && start_track > last) {
            fail(5, 0x24);
            break;
        }
        b[2] = first;
        b[3] = last;
        unsigned pos = 4;
        if (start_track != 0xAA) {
            for (int i = 0; i < cd.n_tracks && pos + 8 <= BLOCK - 8; i++) {
                if (cd.tracks[i].num < start_track) {
                    continue;
                }
                b[pos + 1] = cd.tracks[i].audio ? 0x10 : 0x14;
                b[pos + 2] = cd.tracks[i].num;
                toc_address(b + pos + 4, cd.tracks[i].start_lba, msf, false);
                pos += 8;
            }
        }
        /* Lead-out (0xAA) */
        b[pos + 1] = cd.tracks[cd.n_tracks - 1].audio ? 0x10 : 0x14;
        b[pos + 2] = 0xAA;
        toc_address(b + pos + 4, cd.blocks, msf, false);
        pos += 8;
        store16(b, (uint16_t)(pos - 2));
        reply(pos, be16(p + 7));
        break;
    }
    case 0x45: {                        /* PLAY AUDIO (10) */
        uint32_t start = be32(p + 2);
        uint32_t len = be16(p + 7);
        if (len == 0) {
            complete(0);
        } else {
            start_audio(start, start + len);
        }
        break;
    }
    case 0x47: {                        /* PLAY AUDIO MSF */
        uint32_t start = msf_to_lba(p[3], p[4], p[5]);
        uint32_t end = msf_to_lba(p[6], p[7], p[8]);
        start_audio(start, end);
        break;
    }
    case 0x4B: {                        /* PAUSE / RESUME */
        bool resume = (p[8] & 1) != 0;
        audio_lock();
        uint8_t st = cd.audio_status;
        if (resume && st == AUDIO_PAUSED) {
            cd.audio_status = AUDIO_PLAYING;
            audio_unlock();
            complete(0);
        } else if (!resume && st == AUDIO_PLAYING) {
            cd.audio_status = AUDIO_PAUSED;
            audio_unlock();
            complete(0);
        } else if ((resume && st == AUDIO_PLAYING) || (!resume && st == AUDIO_PAUSED)) {
            audio_unlock();
            complete(0);
        } else {
            audio_unlock();
            fail(5, 0x2C);              /* COMMAND SEQUENCE ERROR */
        }
        break;
    }
    case 0x4E:                          /* STOP PLAY / SCAN */
        audio_stop(AUDIO_NONE);
        complete(0);
        break;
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
    } else if (cd.phase == DATA_OUT) {
        cd.buf[cd.pos++] = v;
        if (cd.pos == cd.end) {
            irq(false);
            apply_mode_select();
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
            audio_stop(AUDIO_NONE);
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
        case 0x175: cd.count = (cd.count & 0x00FF) | (uint16_t)v << 8; break;
        case 0x177: command(v); break;
        }
    }
    return true;
}
