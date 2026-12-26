/* Host unit test for ATAPI CUE/BIN multi-track & CD-DA audio playback. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pc.h"
#include "pc_internal.h"

#define CHECK(cond, msg) do { \
    checks++; \
    if (!(cond)) { \
        fprintf(stderr, "FAIL: %s\n", msg); \
        fails++; \
    } \
} while (0)

static int checks, fails;

void x86_host_hook(x86_t *c) { (void)c; }

static void step_events(void)
{
    uint64_t t = atapi_next_event();
    if (t != NEVER) {
        pc.cpu.cycles = t;
        atapi_event(t);
    }
}

static uint8_t rd(uint16_t port)
{
    uint8_t v = 0xFF;
    atapi_in(port, &v);
    return v;
}

static void wr(uint16_t port, uint8_t v)
{
    atapi_out(port, v);
}

/* Send a 12-byte ATAPI packet; if data_out, send out_buf; else read into in_buf.
 * Returns final status byte (bit 0 = ERR). */
static uint8_t send_packet(const uint8_t pkt[12], uint8_t *in_buf, unsigned in_max, unsigned *got,
                           const uint8_t *out_buf, unsigned out_len)
{
    if (got) *got = 0;
    wr(0x176, 0xA0);
    wr(0x171, 0);
    wr(0x174, 0x00);
    wr(0x175, 0x08);                /* byte count limit = 2048 */
    wr(0x177, 0xA0);                /* PACKET */
    for (int i = 0; i < 6; i++) {
        uint16_t w = (uint16_t)pkt[2 * i] | ((uint16_t)pkt[2 * i + 1] << 8);
        atapi_write_word(w);
    }
    step_events();
    unsigned total = 0;
    while (rd(0x177) & 0x08) {      /* DRQ */
        uint16_t cnt = (uint16_t)rd(0x174) | ((uint16_t)rd(0x175) << 8);
        uint8_t reason = rd(0x172);
        if (reason & 2) {           /* data in */
            for (unsigned i = 0; i < cnt; i += 2) {
                uint16_t w = atapi_read_word();
                if (in_buf && total + 1 < in_max) {
                    in_buf[total] = (uint8_t)w;
                    in_buf[total + 1] = (uint8_t)(w >> 8);
                }
                total += 2;
            }
        } else {                    /* data out */
            for (unsigned i = 0; i < cnt; i += 2) {
                uint16_t w = 0;
                if (out_buf && i + 1 < out_len) {
                    w = (uint16_t)out_buf[i] | ((uint16_t)out_buf[i + 1] << 8);
                }
                atapi_write_word(w);
            }
        }
        step_events();
    }
    if (got) *got = total;
    return rd(0x177);
}

static void request_sense(uint8_t *key, uint8_t *asc)
{
    uint8_t pkt[12] = { 0x03, 0, 0, 0, 18, 0 };
    uint8_t buf[18];
    send_packet(pkt, buf, sizeof(buf), NULL, NULL, 0);
    *key = buf[2];
    *asc = buf[12];
}

/* Measure dominant frequency of mono/left channel via zero-crossing rate */
static double measure_hz(const int16_t *stereo, int frames)
{
    int crossings = 0;
    for (int i = 1; i < frames; i++) {
        if (stereo[2 * (i - 1)] <= 0 && stereo[2 * i] > 0) {
            crossings++;
        }
    }
    return (double)crossings * PC_AUDIO_HZ / frames;
}

static int peak_abs(const int16_t *stereo, int frames, int ch)
{
    int p = 0;
    for (int i = 0; i < frames; i++) {
        int v = abs(stereo[2 * i + ch]);
        if (v > p) p = v;
    }
    return p;
}

static void make_test_cd(void)
{
    /* File 1: Track 1 (4 MODE1/2352 sectors) + Track 2 (75 AUDIO sectors, 440 Hz) */
    FILE *f1 = fopen("/tmp/test_cd1.bin", "wb");
    for (int s = 0; s < 4; s++) {
        uint8_t sec[2352];
        memset(sec, 0, sizeof(sec));
        for (int i = 0; i < 2048; i++) {
            sec[16 + i] = (uint8_t)((s * 37 + i) & 0xFF);
        }
        fwrite(sec, 1, sizeof(sec), f1);
    }
    for (int i = 0; i < 75 * 588; i++) {
        int16_t v = (int16_t)(16000.0 * sin(2.0 * M_PI * 440.0 * i / 44100.0));
        uint8_t b[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)v, (uint8_t)(v >> 8) };
        fwrite(b, 1, 4, f1);
    }
    fclose(f1);

    /* File 2: Track 3 (75 AUDIO sectors, 880 Hz) */
    FILE *f2 = fopen("/tmp/test_cd2.bin", "wb");
    for (int i = 0; i < 75 * 588; i++) {
        int16_t v = (int16_t)(16000.0 * sin(2.0 * M_PI * 880.0 * i / 44100.0));
        uint8_t b[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)v, (uint8_t)(v >> 8) };
        fwrite(b, 1, 4, f2);
    }
    fclose(f2);

    FILE *cue = fopen("/tmp/test_cd.cue", "w");
    fprintf(cue,
        "FILE \"test_cd1.bin\" BINARY\n"
        "  TRACK 01 MODE1/2352\n"
        "    INDEX 01 00:00:00\n"
        "  TRACK 02 AUDIO\n"
        "    INDEX 01 00:00:04\n"
        "FILE \"test_cd2.bin\" BINARY\n"
        "  TRACK 03 AUDIO\n"
        "    INDEX 01 00:00:00\n");
    fclose(cue);

    /* Plain 2048-byte ISO for backwards-compatibility check */
    FILE *iso = fopen("/tmp/test_cd.iso", "wb");
    uint8_t blk[2048];
    memset(blk, 0xA5, sizeof(blk));
    fwrite(blk, 1, sizeof(blk), iso);
    fclose(iso);
}

int main(void)
{
    uint8_t *ram = NULL;
    uintptr_t *pt = calloc(X86_PAGES, sizeof(uintptr_t));
    if (posix_memalign((void **)&ram, 4096, 2 * 1024 * 1024) != 0 || !pt) {
        return 1;
    }
    memset(ram, 0, 2 * 1024 * 1024);
    pc_config_t cfg = {
        .board = PC_AT, .cpu = X86_80386, .cpu_hz = 33000000,
        .conv_kb = 640, .ext_kb = 1024, .video = PC_VGA, .cdrom = true,
        .ram = ram, .page_table = pt,
    };
    CHECK(pc_init(&cfg), "pc_init");
    make_test_cd();

    CHECK(pc_cd_insert("/tmp/test_cd.cue"), "insert .cue");
    CHECK(pc_cd_blocks() == 154, "total blocks == 4 + 75 + 75");

    /* Clear UNIT ATTENTION */
    uint8_t tur[12] = { 0 };
    uint8_t st = send_packet(tur, NULL, 0, NULL, NULL, 0);
    CHECK(st & 1, "initial UNIT ATTENTION");
    uint8_t key = 0, asc = 0;
    request_sense(&key, &asc);
    CHECK(key == 6 && asc == 0x28, "sense 06/28 media changed");
    st = send_packet(tur, NULL, 0, NULL, NULL, 0);
    CHECK(!(st & 1), "TEST UNIT READY ok");

    /* MODE SENSE(10) page 2A: Audio Play bit set */
    uint8_t ms2a[12] = { 0x5A, 0, 0x2A, 0, 0, 0, 0, 0, 28, 0 };
    uint8_t buf[2048];
    unsigned got = 0;
    st = send_packet(ms2a, buf, sizeof(buf), &got, NULL, 0);
    CHECK(!(st & 1) && got == 28 && (buf[12] & 1), "MODE SENSE 2A audio play bit");

    /* READ TOC (LBA): 3 tracks + lead-out */
    uint8_t toc[12] = { 0x43, 0, 0, 0, 0, 0, 0, 0, 64, 0 };
    st = send_packet(toc, buf, sizeof(buf), &got, NULL, 0);
    CHECK(!(st & 1) && got == 36, "READ TOC size 36 (4 + 4*8)");
    CHECK(buf[2] == 1 && buf[3] == 3, "TOC tracks 1..3");
    CHECK(buf[5] == 0x14 && buf[6] == 1 && buf[11] == 0, "Track 1 data at LBA 0");
    CHECK(buf[13] == 0x10 && buf[14] == 2 && buf[19] == 4, "Track 2 audio at LBA 4");
    CHECK(buf[21] == 0x10 && buf[22] == 3 && buf[27] == 79, "Track 3 audio at LBA 79");
    CHECK(buf[30] == 0xAA && buf[35] == 154, "Lead-out 0xAA at LBA 154");

    /* READ(10) Track 1 LBA 2: MODE1/2352 data extracted at offset +16 */
    uint8_t rd10[12] = { 0x28, 0, 0, 0, 0, 2, 0, 0, 1, 0 };
    st = send_packet(rd10, buf, sizeof(buf), &got, NULL, 0);
    CHECK(!(st & 1) && got == 2048, "READ(10) Track 1 LBA 2");
    bool data_ok = true;
    for (int i = 0; i < 2048; i++) {
        if (buf[i] != (uint8_t)((2 * 37 + i) & 0xFF)) { data_ok = false; break; }
    }
    CHECK(data_ok, "MODE1/2352 payload matches byte-for-byte");

    /* READ(10) on audio track 2 -> 05/64 ILLEGAL MODE */
    rd10[5] = 4;
    st = send_packet(rd10, buf, sizeof(buf), &got, NULL, 0);
    request_sense(&key, &asc);
    CHECK((st & 1) && key == 5 && asc == 0x64, "READ(10) audio track -> 05/64");

    /* PLAY AUDIO MSF on Track 2 (LBA 4..79 => MSF 00:02:04 .. 00:03:04) */
    uint8_t play_msf[12] = { 0x47, 0, 0, 0, 2, 4, 0, 3, 4, 0 };
    st = send_packet(play_msf, NULL, 0, NULL, NULL, 0);
    CHECK(!(st & 1), "PLAY AUDIO MSF Track 2");

    /* Mix 4410 stereo samples (0.1 s = 7.5 sectors) and verify 440 Hz */
    int16_t pcm[4410 * 2];
    memset(pcm, 0, sizeof(pcm));
    atapi_audio_mix(pcm, 4410);
    double hz2 = measure_hz(pcm, 4410);
    CHECK(hz2 > 430.0 && hz2 < 450.0, "Track 2 audio frequency ~440 Hz");
    CHECK(peak_abs(pcm, 4410, 0) > 15000, "Track 2 audio amplitude");

    /* READ SUB-CHANNEL: playing, Track 2, Index 1 */
    uint8_t subq[12] = { 0x42, 0x02, 0x40, 0x01, 0, 0, 0, 0, 16, 0 };
    st = send_packet(subq, buf, sizeof(buf), &got, NULL, 0);
    CHECK(!(st & 1) && buf[1] == 0x11 && buf[6] == 2 && buf[7] == 1, "SUBQ playing Track 2 Index 1");

    /* PAUSE -> status 0x12, silent; RESUME -> status 0x11 */
    uint8_t pause[12] = { 0x4B, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
    st = send_packet(pause, NULL, 0, NULL, NULL, 0);
    CHECK(!(st & 1), "PAUSE");
    memset(pcm, 0, sizeof(pcm));
    atapi_audio_mix(pcm, 588);
    CHECK(peak_abs(pcm, 588, 0) == 0, "Paused audio is silent");
    st = send_packet(subq, buf, sizeof(buf), &got, NULL, 0);
    CHECK(buf[1] == 0x12, "SUBQ paused (0x12)");

    pause[8] = 1;
    st = send_packet(pause, NULL, 0, NULL, NULL, 0);
    CHECK(!(st & 1), "RESUME");
    st = send_packet(subq, buf, sizeof(buf), &got, NULL, 0);
    CHECK(buf[1] == 0x11, "SUBQ resumed (0x11)");

    /* MODE SELECT(10) page 0x0E: L=0x80 (~50%), R=0x40 (~25%) */
    uint8_t msel[12] = { 0x55, 0x10, 0, 0, 0, 0, 0, 0, 24, 0 };
    uint8_t msel_data[24] = { 0 };
    msel_data[8] = 0x0E; msel_data[9] = 14; msel_data[10] = 4;
    msel_data[16] = 1; msel_data[17] = 0x80;
    msel_data[18] = 2; msel_data[19] = 0x40;
    st = send_packet(msel, NULL, 0, NULL, msel_data, sizeof(msel_data));
    CHECK(!(st & 1), "MODE SELECT page 0E");
    memset(pcm, 0, sizeof(pcm));
    atapi_audio_mix(pcm, 588);
    int pl = peak_abs(pcm, 588, 0), pr = peak_abs(pcm, 588, 1);
    CHECK(pl > 7500 && pl < 8500 && pr > 3700 && pr < 4300, "MODE SELECT volume scaling L=50% R=25%");

    /* PLAY AUDIO(10) on Track 3 (multi-BIN, LBA 79, len 10 sectors) -> 880 Hz then COMPLETED */
    uint8_t play10[12] = { 0x45, 0, 0, 0, 0, 79, 0, 0, 10, 0 };
    st = send_packet(play10, NULL, 0, NULL, NULL, 0);
    CHECK(!(st & 1), "PLAY AUDIO(10) Track 3 (multi-BIN)");
    memset(pcm, 0, sizeof(pcm));
    atapi_audio_mix(pcm, 4410);
    double hz3 = measure_hz(pcm, 4410);
    CHECK(hz3 > 860.0 && hz3 < 900.0, "Track 3 audio frequency ~880 Hz");
    /* Finish remaining sectors -> AUDIO_COMPLETED (0x13) */
    atapi_audio_mix(pcm, 4410);
    st = send_packet(subq, buf, sizeof(buf), &got, NULL, 0);
    CHECK(buf[1] == 0x13, "SUBQ completed (0x13)");

    /* STOP PLAY/SCAN -> AUDIO_NONE (0x15) */
    uint8_t stop[12] = { 0x4E, 0 };
    st = send_packet(stop, NULL, 0, NULL, NULL, 0);
    CHECK(!(st & 1), "STOP PLAY/SCAN");
    st = send_packet(subq, buf, sizeof(buf), &got, NULL, 0);
    CHECK(buf[1] == 0x15, "SUBQ no status (0x15)");

    /* Plain .iso still works */
    pc_cd_eject();
    CHECK(pc_cd_insert("/tmp/test_cd.iso"), "insert plain .iso");
    CHECK(pc_cd_blocks() == 1, "plain .iso blocks == 1");

    printf("atapi_audio_test: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
