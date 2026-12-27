/*
 * Host unit test for Sound Blaster 16 (DSP 4.05, 16-bit/8-bit stereo DMA,
 * CT1745 mixer, 8-bit/16-bit IRQ status & ack).
 */
#include "pc_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void x86_host_hook(x86_t *c) { (void)c; }

static int s_checks, s_fails;
static uint8_t s_midi_buf[32];
static int s_midi_n;

static void test_midi_cb(uint8_t b)
{
    if (s_midi_n < (int)sizeof(s_midi_buf)) {
        s_midi_buf[s_midi_n++] = b;
    }
}

#define CHECK(cond, msg) do { \
    s_checks++; \
    if (!(cond)) { \
        fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, msg); \
        s_fails++; \
    } \
} while (0)

static uint8_t io_in(uint16_t port)
{
    uint8_t v = 0xFF;
    sound_in(port, &v);
    return v;
}

static void io_out(uint16_t port, uint8_t v)
{
    sound_out(port, v);
}

static uint8_t mix_rd(uint8_t reg)
{
    io_out(0x224, reg);
    return io_in(0x225);
}

static void mix_wr(uint8_t reg, uint8_t v)
{
    io_out(0x224, reg);
    io_out(0x225, v);
}

static uint8_t dsp_rd(void)
{
    CHECK((io_in(0x22E) & 0x80) != 0, "DSP read status ready");
    return io_in(0x22A);
}

static void dsp_wr(uint8_t v)
{
    CHECK((io_in(0x22C) & 0x80) == 0, "DSP write status ready");
    io_out(0x22C, v);
}

static void advance_samples(int samples)
{
    uint64_t dt = (uint64_t)samples * pc.hz / PC_AUDIO_HZ + 1000;
    pc.cpu.cycles += dt;
    speaker_run();
}

static void setup_dma16_ch5(uint32_t phys, uint16_t words, bool auto_init)
{
    uint16_t waddr = (uint16_t)((phys >> 1) & 0xFFFF);
    uint8_t page = (uint8_t)((phys >> 16) & 0xFE);
    uint16_t count = (uint16_t)(words - 1);
    dma_write(0xD4, 0x05);                          /* mask ch 5 (bit 0 + mask 4) */
    dma_write(0xD8, 0x00);                          /* clear flip-flop */
    dma_write(0xD6, auto_init ? 0x59 : 0x49);       /* ch 5, single, read (from mem) */
    dma_write(0x8B, page);                          /* ch 5 page register */
    dma_write(0xC4, (uint8_t)(waddr & 0xFF));
    dma_write(0xC4, (uint8_t)(waddr >> 8));
    dma_write(0xC6, (uint8_t)(count & 0xFF));
    dma_write(0xC6, (uint8_t)(count >> 8));
    dma_write(0xD4, 0x01);                          /* unmask ch 5 */
}

static void setup_dma8_ch1(uint32_t phys, uint16_t bytes, bool auto_init)
{
    uint16_t addr = (uint16_t)(phys & 0xFFFF);
    uint8_t page = (uint8_t)((phys >> 16) & 0xFF);
    uint16_t count = (uint16_t)(bytes - 1);
    dma_write(0x0A, 0x05);                          /* mask ch 1 */
    dma_write(0x0C, 0x00);                          /* clear flip-flop */
    dma_write(0x0B, auto_init ? 0x59 : 0x49);       /* ch 1, single, read */
    dma_write(0x83, page);                          /* ch 1 page register */
    dma_write(0x02, (uint8_t)(addr & 0xFF));
    dma_write(0x02, (uint8_t)(addr >> 8));
    dma_write(0x03, (uint8_t)(count & 0xFF));
    dma_write(0x03, (uint8_t)(count >> 8));
    dma_write(0x0A, 0x01);                          /* unmask ch 1 */
}

static void opl_wr0(uint8_t reg, uint8_t val)
{
    io_out(0x388, reg);
    io_out(0x389, val);
}

static void opl_wr1(uint8_t reg, uint8_t val)
{
    io_out(0x38A, reg);
    io_out(0x38B, val);
}

static void peak_stereo(const int16_t *pcm, int frames, int *pl, int *pr)
{
    int ml = 0, mr = 0;
    for (int i = 0; i < frames; i++) {
        int al = pcm[2 * i] < 0 ? -pcm[2 * i] : pcm[2 * i];
        int ar = pcm[2 * i + 1] < 0 ? -pcm[2 * i + 1] : pcm[2 * i + 1];
        if (al > ml) ml = al;
        if (ar > mr) mr = ar;
    }
    *pl = ml;
    *pr = mr;
}

int main(void)
{
    uint8_t *ram = NULL;
    if (posix_memalign((void **)&ram, 4096, 4 * 1024 * 1024) != 0) {
        return 1;
    }
    memset(ram, 0, 4 * 1024 * 1024);
    uintptr_t *pt = calloc(PC_PAGES_FOR(PC_AT, X86_80386, 1024), sizeof(uintptr_t));
    pc_config_t cfg = {
        .board = PC_AT,
        .cpu = X86_80386,
        .cpu_hz = 33000000,
        .conv_kb = 640,
        .ext_kb = 1024,
        .video = PC_VGA,
        .ram = ram,
        .page_table = pt,
        .midi = test_midi_cb,
        .sb16 = true,
    };
    CHECK(pc_init(&cfg), "pc_init with sb16=true");
    pc_audio_enable(true);

    /* 1. Reset & DSP version 4.05 + copyright string */
    io_out(0x226, 1);
    io_out(0x226, 0);
    CHECK(dsp_rd() == 0xAA, "DSP reset returns 0xAA");
    dsp_wr(0xE1);
    CHECK(dsp_rd() == 0x04, "SB16 DSP major == 4");
    CHECK(dsp_rd() == 0x05, "SB16 DSP minor == 5");
    dsp_wr(0xE3);
    char copy[64] = { 0 };
    for (int i = 0; i < 63; i++) {
        uint8_t c = dsp_rd();
        copy[i] = (char)c;
        if (c == 0) {
            break;
        }
    }
    CHECK(strstr(copy, "CREATIVE TECHNOLOGY") != NULL, "0xE3 copyright string");

    /* 2. CT1745 mixer defaults, SB Pro aliases, IRQ/DMA registers */
    CHECK(mix_rd(0x80) == 0x04, "Mixer 0x80 default IRQ 7 (0x04)");
    CHECK(mix_rd(0x81) == 0x22, "Mixer 0x81 default DMA 1 + 5 (0x22)");
    CHECK(mix_rd(0x30) == 0xF8 && mix_rd(0x31) == 0xF8, "Master L/R default 0xF8");
    CHECK(mix_rd(0x32) == 0xF8 && mix_rd(0x33) == 0xF8, "Voice L/R default 0xF8");
    mix_wr(0x22, 0xA6);
    CHECK(mix_rd(0x30) == 0xA8 && mix_rd(0x31) == 0x68, "SB Pro 0x22 writes Master 0x30/0x31");
    CHECK(mix_rd(0x22) == 0xA6, "SB Pro 0x22 reads back");
    mix_wr(0x00, 0x00);
    CHECK(mix_rd(0x30) == 0xF8 && mix_rd(0x31) == 0xF8, "Mixer 0x00 resets defaults");

    /* 3. Forced 8-bit (0xF2) & 16-bit (0xF3) IRQs and separate acks */
    dsp_wr(0xF2);
    CHECK((mix_rd(0x82) & 0x03) == 0x01, "0xF2 sets 8-bit IRQ bit in 0x82");
    dsp_wr(0xF3);
    CHECK((mix_rd(0x82) & 0x03) == 0x03, "0xF3 sets 16-bit IRQ bit in 0x82");
    (void)io_in(0x22E);
    CHECK((mix_rd(0x82) & 0x03) == 0x02, "Reading 0x22E clears 8-bit IRQ only");
    (void)io_in(0x22F);
    CHECK((mix_rd(0x82) & 0x03) == 0x00, "Reading 0x22F clears 16-bit IRQ");

    /* 4. 16-bit signed stereo DMA on ch 5 at 44100 Hz */
    uint32_t buf16 = 0x20000;
    int16_t *p16 = (int16_t *)(ram + buf16);
    for (int i = 0; i < 64; i++) {
        p16[2 * i]     =  16384;    /* Left  positive */
        p16[2 * i + 1] = -16384;    /* Right negative */
    }
    /* Drain any prior audio */
    int16_t pcm[512];
    pc_audio_render(pcm, 256);

    setup_dma16_ch5(buf16, 128, false);             /* 128 words = 64 stereo frames */
    dsp_wr(0x41); dsp_wr(0xAC); dsp_wr(0x44);       /* 44100 Hz */
    dsp_wr(0xB0); dsp_wr(0x30); dsp_wr(127); dsp_wr(0); /* 16-bit single, signed stereo, 128 samples */
    advance_samples(64);
    int got = pc_audio_render(pcm, 256);
    CHECK(got >= 60, "Rendered >= 60 frames of 16-bit stereo");
    /* Expected: +/-16384 * 40 / 256 = +/-2560 */
    CHECK(pcm[20] > 2000 && pcm[21] < -2000, "16-bit stereo L positive, R negative");
    CHECK((mix_rd(0x82) & 0x02) != 0, "16-bit DMA end raised 16-bit IRQ");
    (void)io_in(0x22F);
    CHECK((mix_rd(0x82) & 0x02) == 0, "16-bit IRQ acknowledged via 0x22F");

    /* 5. Mixer L/R attenuation (mute right voice channel) */
    mix_wr(0x33, 0x00);                             /* Voice R = 0 */
    setup_dma16_ch5(buf16, 128, false);
    dsp_wr(0xB0); dsp_wr(0x30); dsp_wr(127); dsp_wr(0);
    advance_samples(64);
    got = pc_audio_render(pcm, 256);
    CHECK(got >= 60, "Rendered >= 60 frames with muted R");
    CHECK(pcm[20] > 2000 && pcm[21] == 0, "Voice R=0 mutes right while left stays active");
    (void)io_in(0x22F);
    mix_wr(0x33, 0xF8);

    /* 6. 16-bit auto-init + pause (0xD5) + continue (0xD6) + exit auto (0xD9) */
    setup_dma16_ch5(buf16, 64, true);               /* 32 stereo frames auto-init */
    dsp_wr(0xB6); dsp_wr(0x30); dsp_wr(63); dsp_wr(0);
    advance_samples(34);
    CHECK((mix_rd(0x82) & 0x02) != 0, "Auto-init 16-bit fires IRQ at block 1 end");
    (void)io_in(0x22F);
    dsp_wr(0xD5);                                   /* pause 16-bit */
    advance_samples(40);
    CHECK((mix_rd(0x82) & 0x02) == 0, "Paused 16-bit does not fire IRQ");
    dsp_wr(0xD6);                                   /* continue 16-bit */
    dsp_wr(0xD9);                                   /* exit auto-init at end of block */
    advance_samples(40);
    CHECK((mix_rd(0x82) & 0x02) != 0, "Resumed 16-bit fires final block IRQ");
    (void)io_in(0x22F);
    advance_samples(40);
    CHECK((mix_rd(0x82) & 0x02) == 0, "After 0xD9 exit auto-init, no further IRQ");

    /* 7. 8-bit signed stereo DMA on ch 1 at 22050 Hz */
    uint32_t buf8 = 0x22000;
    int8_t *p8 = (int8_t *)(ram + buf8);
    for (int i = 0; i < 64; i++) {
        p8[2 * i]     =  96;                        /* Left  positive */
        p8[2 * i + 1] = -96;                        /* Right negative */
    }
    pc_audio_render(pcm, 256);
    setup_dma8_ch1(buf8, 128, false);               /* 128 bytes = 64 stereo frames */
    dsp_wr(0x41); dsp_wr(0x56); dsp_wr(0x22);       /* 22050 Hz */
    dsp_wr(0xC0); dsp_wr(0x30); dsp_wr(127); dsp_wr(0); /* 8-bit single, signed stereo */
    advance_samples(140);
    got = pc_audio_render(pcm, 256);
    CHECK(got >= 120, "Rendered >= 120 frames of 8-bit stereo at 22050 Hz");
    CHECK(pcm[40] > 3000 && pcm[41] < -3000, "8-bit stereo L positive, R negative");
    CHECK((mix_rd(0x82) & 0x01) != 0, "8-bit DMA end raised 8-bit IRQ");
    (void)io_in(0x22E);
    CHECK((mix_rd(0x82) & 0x01) == 0, "8-bit IRQ acknowledged via 0x22E");

    /* 8. MPU-401 UART MIDI at 0x330/0x331 */
    s_midi_n = 0;
    io_out(0x331, 0xFF);                            /* reset */
    CHECK((io_in(0x331) & 0x80) == 0, "MPU-401 DSR ready after reset");
    CHECK(io_in(0x330) == 0xFE, "MPU-401 reset returns 0xFE ACK");
    CHECK((io_in(0x331) & 0x80) != 0, "MPU-401 queue empty after reading ACK");
    io_out(0x331, 0x3F);                            /* enter UART mode */
    CHECK(io_in(0x330) == 0xFE, "MPU-401 0x3F UART returns 0xFE ACK");
    io_out(0x330, 0x90);
    io_out(0x330, 0x3C);
    io_out(0x330, 0x7F);
    CHECK(s_midi_n == 3 && s_midi_buf[0] == 0x90 && s_midi_buf[1] == 0x3C && s_midi_buf[2] == 0x7F,
          "MPU-401 UART forwards MIDI bytes to callback");
    io_out(0x331, 0xFF);                            /* exit UART mode */
    CHECK(io_in(0x330) == 0xFE, "MPU-401 exit UART returns 0xFE ACK");
    io_out(0x330, 0x80);                            /* ignored outside UART mode */
    CHECK(s_midi_n == 3, "MPU-401 data ignored when not in UART mode");

    /* 9. OPL3 (YMF262) detection, Bank 0/1 stereo panning, 4-op mode, and mixer FM L/R */
    CHECK((io_in(0x388) & 0x06) == 0x00, "OPL3 status low bits == 0x00 at 0x388");
    CHECK((io_in(0x220) & 0x06) == 0x00, "OPL3 status low bits == 0x00 at 0x220");
    opl_wr1(0x05, 0x01);                            /* NEW=1 (enable OPL3 mode) */

    /* Bank 0 ch 0: Left-only (0xC0 = 0x10), fast attack, sustain, 440 Hz */
    opl_wr0(0x20, 0x21); opl_wr0(0x40, 0x3F);       /* mod silent */
    opl_wr0(0x60, 0xF0); opl_wr0(0x80, 0x0F);
    opl_wr0(0x23, 0x21); opl_wr0(0x43, 0x00);       /* carrier full */
    opl_wr0(0x63, 0xF0); opl_wr0(0x83, 0x0F);
    opl_wr0(0xC0, 0x10);                            /* Left only */
    opl_wr0(0xA0, 0x41); opl_wr0(0xB0, 0x32);       /* key-on */
    advance_samples(200);
    int pl = 0, pr = 0;
    got = pc_audio_render(pcm, 256);
    peak_stereo(pcm, got, &pl, &pr);
    CHECK(pl > 1000 && pr == 0, "OPL3 Bank 0 Left-only panning produces L only");
    opl_wr0(0xB0, 0x12);                            /* key-off */
    advance_samples(200);
    pc_audio_render(pcm, 256);

    /* Bank 1 ch 0 (ch 9) via 0x222/0x223: Right-only (0x1C0 = 0x20), waveform 6 (square) */
    io_out(0x222, 0x23); io_out(0x223, 0x21);
    io_out(0x222, 0x43); io_out(0x223, 0x00);
    io_out(0x222, 0x63); io_out(0x223, 0xF0);
    io_out(0x222, 0x83); io_out(0x223, 0x0F);
    io_out(0x222, 0xE3); io_out(0x223, 0x06);       /* OPL3 square waveform */
    io_out(0x222, 0xC0); io_out(0x223, 0x20);       /* Right only */
    io_out(0x222, 0xA0); io_out(0x223, 0x41);
    io_out(0x222, 0xB0); io_out(0x223, 0x32);       /* key-on */
    advance_samples(200);
    got = pc_audio_render(pcm, 256);
    peak_stereo(pcm, got, &pl, &pr);
    CHECK(pl == 0 && pr > 1000, "OPL3 Bank 1 Right-only square wave produces R only");
    io_out(0x222, 0xB0); io_out(0x223, 0x12);       /* key-off */
    advance_samples(200);
    pc_audio_render(pcm, 256);

    /* 4-operator FM pair 0 (ch 0 + ch 3), both L+R, then mute FM Left via mixer 0x34 */
    opl_wr1(0x04, 0x01);                            /* 4-op enable on ch 0+3 */
    opl_wr0(0x2B, 0x21); opl_wr0(0x4B, 0x00);       /* ch 3 carrier full */
    opl_wr0(0x6B, 0xF0); opl_wr0(0x8B, 0x0F);
    opl_wr0(0xC0, 0x30); opl_wr0(0xC3, 0x00);       /* FM-FM, L+R */
    opl_wr0(0xA0, 0x41); opl_wr0(0xB0, 0x32);       /* key-on 4-op pair */
    advance_samples(200);
    got = pc_audio_render(pcm, 256);
    peak_stereo(pcm, got, &pl, &pr);
    CHECK(pl > 1000 && pr > 1000, "OPL3 4-op mode produces L and R output");
    mix_wr(0x34, 0x00);                             /* mute FM Left */
    advance_samples(200);
    got = pc_audio_render(pcm, 256);
    peak_stereo(pcm, got, &pl, &pr);
    CHECK(pl == 0 && pr > 1000, "CT1745 mixer 0x34=0 mutes FM Left while FM Right plays");
    mix_wr(0x34, 0xF8);

    /* 10. Verify sb16=false preserves SB 2.01 version, OPL2 0x06 status, and unmaps MPU-401 */
    cfg.sb16 = false;
    CHECK(pc_init(&cfg), "pc_init with sb16=false");
    CHECK((io_in(0x388) & 0x06) == 0x06, "OPL2 status low bits == 0x06 when sb16=false");
    uint8_t dummy = 0;
    CHECK(!sound_in(0x331, &dummy), "MPU-401 unmapped when sb16=false");
    io_out(0x226, 1);
    io_out(0x226, 0);
    CHECK(dsp_rd() == 0xAA, "SB 2.01 reset returns 0xAA");
    dsp_wr(0xE1);
    CHECK(dsp_rd() == 0x02 && dsp_rd() == 0x01, "SB 2.01 reports version 2.01");

    free(pt);
    free(ram);
    printf("sb16_test: %d checks, %d failed\n", s_checks, s_fails);
    return s_fails ? 1 : 0;
}
