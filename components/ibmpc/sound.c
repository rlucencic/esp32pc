/*
 * Sound cards: an AdLib (the YM3812, OPL2, at 388h-389h) and a Sound
 * Blaster 2.0 at 220h (its DSP's 8-bit sound through DMA channel 1 and
 * IRQ 7, and the same OPL2 at 228h-229h): BLASTER=A220 I7 D1 T3
 *
 * The OPL2's timers and status run here, on the machine's time, as games
 * find the card by them; its sound is emu8950's (../esp32emu, MIT) on the
 * speaker's task: the register writes go there in a ring, each stamped with
 * the sound ring's sample it happened at, and sound_mix() applies them as
 * it reaches those samples. The chip runs at its own 49,716 Hz, resampled
 * to 44.1 kHz.
 *
 * The DSP (version 2.01: Creative's "Sound Blaster Series Hardware
 * Programming Guide" has its commands) takes its bytes from DMA as
 * speaker.c makes each 44.1 kHz sample (sound_sample()): a sample period
 * at the time constant's rate, held between them. Only bytes the DMA
 * channel gives count: while it's masked (or ran out) the DSP waits, and
 * its interrupt waits with it, as detection routines that try each channel
 * expect. A block's last byte raises IRQ 7 (an event wakes speaker.c for
 * it), then auto-init goes on, a single-cycle block programmed meanwhile
 * follows, or the DSP stops. High-speed blocks (90h, 91h, 98h, 99h) take
 * no commands till the block ends (91h, 99h) or a reset, which then leaves
 * the time constant, block size and speaker as they were; MIDI UART mode
 * (34h-37h) the same, its bytes for pc_config_t.midi, as 38h's. Creative's
 * ADPCM (4, 2.6 and 2 bits a sample, after a reference byte) decoded;
 * direct DAC output, the speaker switch, pause and continue, the version,
 * the test register and the forced interrupt as detection routines use
 * them; recording gives silence (no input, MIDI's neither).
 */
#include "pc_internal.h"
#include "emu8950.h"
#ifndef ESP_PLATFORM
#include "opl3.h"
#endif

#define OPL_CLOCK       3579545
#define OPL_RATE        (OPL_CLOCK / 72)                /* 49,716 Hz */
#define QUEUE           1024                            /* register writes */
#define SB_BASE         0x220
#define SB_IRQ          7
#define SB_DMA          1
#define SB_DMA16        5
#define SB_LEVEL        40                              /* a DSP step's size in the mix */
#define OPL_GAIN        4                               /* the AdLib's in the mix */

/* ---- The OPL2: the machine's side ---- */

static struct {
    uint16_t index;                 /* 0x000-0x0FF bank 0, 0x100-0x1FF bank 1 (OPL3) */
    uint8_t status;                 /* IRQ, timer 1, timer 2 (bits 7-5) */
    uint8_t reg[512];               /* as written (a resync's copy) */
    bool t1_on, t2_on;
    uint64_t t1_start, t2_start;    /* CPU clocks */
} o;

/* The writes for the speaker's task: reg 0x200 resets the chip */
static struct {
    uint32_t stamp;
    uint16_t reg;
    uint8_t value;
} s_queue[QUEUE];
static uint32_t s_head, s_tail;     /* head: the machine's, tail: the speaker's task's */
static volatile bool s_resync;      /* writes were lost: all registers again */

static void queue(uint16_t reg, uint8_t value)
{
    uint32_t head = s_head;
    if (head - __atomic_load_n(&s_tail, __ATOMIC_ACQUIRE) >= QUEUE) {
        s_resync = true;            /* (the speaker's task isn't taking them: sound off) */
        return;
    }
    s_queue[head % QUEUE].stamp = speaker_position();
    s_queue[head % QUEUE].reg = reg;
    s_queue[head % QUEUE].value = value;
    __atomic_store_n(&s_head, head + 1, __ATOMIC_RELEASE);
}

static uint64_t us(uint32_t n)
{
    return (uint64_t)n * pc.hz / 1000000;
}

/* The status: the timers that ran out since they started (and aren't masked) */
static uint8_t opl_status(void)
{
    uint64_t now = pc_now();
    if (o.t1_on && !(o.reg[4] & 0x40) && now - o.t1_start >= us((256u - o.reg[2]) * 80u)) {
        o.status |= 0xC0;
    }
    if (o.t2_on && !(o.reg[4] & 0x20) && now - o.t2_start >= us((256u - o.reg[3]) * 320u)) {
        o.status |= 0xA0;
    }
    /* OPL3 reports low bits 00h; YM3812 (OPL2) reports 06h */
    return (uint8_t)(pc.cfg.sb16 ? (o.status & 0xE0) : (o.status | 0x06));
}

static void opl_write(uint8_t v)
{
    uint16_t r = o.index & 0x1FF;
    if (r == 4) {
        if (v & 0x80) {
            o.status = 0;           /* the IRQ reset: the flags clear, nothing else */
            return;
        }
        if ((v & 1) && !o.t1_on) {
            o.t1_start = pc_now();
        }
        if ((v & 2) && !o.t2_on) {
            o.t2_start = pc_now();
        }
        o.t1_on = v & 1;
        o.t2_on = v & 2;
    }
    o.reg[r] = v;
    queue(r, v);
}

/* ---- The OPL2 / OPL3: the speaker's task's side ---- */

static OPL *s_opl;
#ifndef ESP_PLATFORM
static opl3_t *s_opl3;
static volatile bool s_use_opl3;
#endif
static int32_t s_opl_prev[2], s_opl_cur[2];
static uint32_t s_opl_frac;         /* 16.16: where between them */
static uint32_t s_quiet;            /* samples in a row with nothing: then it rests */
static bool s_opl_on;
static uint8_t s_fm_gain[2] = { 255, 255 }; /* CT1745 Master * FM L/R gain (0-255) */

void sound_mix(int16_t *dst, int n, uint32_t first)
{
#ifndef ESP_PLATFORM
    bool use_opl3 = __atomic_load_n(&s_use_opl3, __ATOMIC_ACQUIRE);
    opl3_t *opl3 = use_opl3 ? __atomic_load_n(&s_opl3, __ATOMIC_ACQUIRE) : NULL;
    if (use_opl3 && opl3 == NULL) {
        return;
    }
    if (!use_opl3 && __atomic_load_n(&s_opl, __ATOMIC_ACQUIRE) == NULL) {
        return;
    }
#else
    if (__atomic_load_n(&s_opl, __ATOMIC_ACQUIRE) == NULL) {
        return;
    }
#endif
    static const uint32_t step = (uint32_t)(((uint64_t)OPL_RATE << 16) / PC_AUDIO_HZ);
    for (int i = 0; i < n; i++) {
        uint32_t at = first + (uint32_t)i;
        uint32_t head = __atomic_load_n(&s_head, __ATOMIC_ACQUIRE);
        if (s_resync) {
            s_resync = false;
            s_tail = head;
#ifndef ESP_PLATFORM
            if (use_opl3) {
                for (uint16_t r = 1; r < 0x200; r++) {
                    opl3_write(opl3, r, o.reg[r]);
                }
            } else
#endif
            {
                for (int r = 1; r < 0xF6; r++) {
                    OPL_writeReg(s_opl, (uint32_t)r, o.reg[r]);
                }
            }
            s_opl_on = true;
        }
        while (s_tail != head && (int32_t)(s_queue[s_tail % QUEUE].stamp - at) <= 0) {
            uint16_t reg = s_queue[s_tail % QUEUE].reg;
            uint8_t val = s_queue[s_tail % QUEUE].value;
#ifndef ESP_PLATFORM
            if (use_opl3) {
                if (reg == 0x200) {
                    opl3_reset(opl3);
                } else {
                    opl3_write(opl3, reg, val);
                }
            } else
#endif
            {
                if (reg == 0x200) {
                    OPL_reset(s_opl);
                } else if (reg < 0x100) {
                    OPL_writeReg(s_opl, reg, val);
                }
            }
            __atomic_store_n(&s_tail, s_tail + 1, __ATOMIC_RELEASE);
            s_opl_on = true;
            s_quiet = 0;
        }
        if (!s_opl_on) {
            continue;
        }
        s_opl_frac += step;
        while (s_opl_frac >= 0x10000) {
            s_opl_frac -= 0x10000;
            s_opl_prev[0] = s_opl_cur[0];
            s_opl_prev[1] = s_opl_cur[1];
#ifndef ESP_PLATFORM
            if (use_opl3) {
                opl3_calc(opl3, &s_opl_cur[0], &s_opl_cur[1]);
            } else
#endif
            {
                int32_t m = OPL_calc(s_opl);
                s_opl_cur[0] = s_opl_cur[1] = m;
            }
        }
        int32_t vl = s_opl_prev[0] + (int32_t)(((int64_t)(s_opl_cur[0] - s_opl_prev[0]) * s_opl_frac) >> 16);
        int32_t vr = s_opl_prev[1] + (int32_t)(((int64_t)(s_opl_cur[1] - s_opl_prev[1]) * s_opl_frac) >> 16);
        if (vl == 0 && vr == 0 && s_opl_cur[0] == 0 && s_opl_cur[1] == 0) {
            if (++s_quiet > (uint32_t)PC_AUDIO_HZ) {
                s_opl_on = false;   /* a second of silence: it rests till the next write */
            }
            continue;
        }
        s_quiet = 0;
#ifndef ESP_PLATFORM
        int32_t gain = use_opl3 ? 2 : OPL_GAIN;
#else
        int32_t gain = OPL_GAIN;
#endif
        int32_t chv[2] = { vl * gain, vr * gain };
        for (int c = 0; c < 2; c++) {
            int32_t vc = (chv[c] * (int32_t)__atomic_load_n(&s_fm_gain[c], __ATOMIC_RELAXED) + 128) >> 8;
            int32_t m = dst[2 * i + c] + vc;
            dst[2 * i + c] = (int16_t)(m < -32768 ? -32768 : m > 32767 ? 32767 : m);
        }
    }
}

/* ---- The Sound Blaster's DSP (2.01, or SB16 4.05 when pc.cfg.sb16) ---- */

enum { DSP_IDLE, DSP_SINGLE, DSP_AUTO };
/* What a block's bytes are */
enum { K_PCM, K_ADPCM4, K_ADPCM3, K_ADPCM2, K_SILENCE, K_RECORD, K_SB16 };

static struct {
    uint8_t cmd, need, got;         /* the command being taken, its parameter bytes */
    uint8_t param[3];
    uint8_t out[64];                /* its answers (22Ah; 64 for 0xE3 copyright string) */
    int out_head, out_count;
    bool reset;                     /* 226h's bit 0 */
    int mode;                       /* playing: DSP_SINGLE or DSP_AUTO */
    uint8_t kind;                   /* the block's bytes (K_...) */
    bool ref;                       /* its next byte is ADPCM's reference */
    bool paused, speaker, exit_auto;
    bool high;                      /* high-speed: no commands till the block ends (91h, 99h) or a reset */
    bool uart;                      /* MIDI UART mode: the bytes written are MIDI's, till a reset */
    bool next;                      /* a single-cycle block programmed during auto-init: after this one */
    uint8_t next_kind;
    bool next_ref;
    uint32_t next_left;
    bool is16, stereo, is_signed, is_record;   /* SB16 0xB0/0xC0 format flags */
    uint32_t rate;                  /* sample periods a second */
    uint32_t phase;                 /* x PC_AUDIO_HZ: towards the next sample period */
    uint32_t block;                 /* the auto-init and high-speed length (48h / Bx / Cx) */
    uint32_t left;                  /* this block's samples/bytes still to come from DMA */
    uint8_t byte, byte_kind;        /* the byte being played (SB 2.0 path) */
    uint8_t codes;                  /* its samples still to come */
    bool ending;                    /* the last block's last sample played: back to the middle */
    uint8_t level;                  /* the 8-bit DAC's */
    int16_t out_l, out_r;           /* the SB16 stereo 16-bit DAC's */
    uint8_t step;                   /* ADPCM's (0-3; 0-4 for 2.6 bits, 0-5 for 2) */
    uint8_t test;
    bool irq8, irq16;               /* 8-bit/MIDI IRQ and 16-bit IRQ pending */
    uint8_t irq_line;               /* configured IRQ (default 7) */
    uint8_t dma8, dma16;            /* configured DMA channels (default 1, 5) */
    uint32_t midi_bytes;            /* MIDI bytes sent (the machine card) */
    /* CT1745 mixer (SB16) */
    uint8_t mix_addr;
    uint8_t mix[256];
} d;

/* MPU-401 UART MIDI (330h-331h, SB16; independent of DSP reset) */
static struct {
    bool uart;
    uint8_t out[16];
    int head, count;
} mpu;

static void mpu_push(uint8_t v)
{
    if (mpu.count < (int)sizeof(mpu.out)) {
        mpu.out[(mpu.head + mpu.count++) % (int)sizeof(mpu.out)] = v;
    }
}

static void mpu_reset(void)
{
    mpu.uart = false;
    mpu.head = mpu.count = 0;
}

static void mixer_update_fm(void)
{
    if (!pc.cfg.sb16) {
        __atomic_store_n(&s_fm_gain[0], 255, __ATOMIC_RELAXED);
        __atomic_store_n(&s_fm_gain[1], 255, __ATOMIC_RELAXED);
        return;
    }
    uint32_t gl = (uint32_t)(d.mix[0x30] >> 3) * (uint32_t)(d.mix[0x34] >> 3) * 255u / (31u * 31u);
    uint32_t gr = (uint32_t)(d.mix[0x31] >> 3) * (uint32_t)(d.mix[0x35] >> 3) * 255u / (31u * 31u);
    __atomic_store_n(&s_fm_gain[0], (uint8_t)gl, __ATOMIC_RELAXED);
    __atomic_store_n(&s_fm_gain[1], (uint8_t)gr, __ATOMIC_RELAXED);
}

static int dsp_dma(void)
{
    return d.is16 ? d.dma16 : d.dma8;
}

static void dsp_update_irq(void)
{
    pic_irq(d.irq_line, d.irq8 || d.irq16);
}

static void mixer_reset(void)
{
    memset(d.mix, 0, sizeof(d.mix));
    d.mix_addr = 0;
    d.mix[0x30] = d.mix[0x31] = 0xF8;   /* Master L/R: full */
    d.mix[0x32] = d.mix[0x33] = 0xF8;   /* Voice L/R: full */
    d.mix[0x34] = d.mix[0x35] = 0xF8;   /* FM L/R: full */
    d.mix[0x36] = d.mix[0x37] = 0xF8;   /* CD L/R: full */
    d.mix[0x3C] = 0x1F;                 /* Output switches: all on */
    d.mix[0x44] = d.mix[0x45] = 0x80;   /* Treble L/R: flat */
    d.mix[0x46] = d.mix[0x47] = 0x80;   /* Bass L/R: flat */
    d.mix[0x80] = 0x04;                 /* IRQ 7 */
    d.mix[0x81] = 0x22;                 /* 8-bit DMA 1, 16-bit DMA 5 */
    d.irq_line = SB_IRQ;
    d.dma8 = SB_DMA;
    d.dma16 = SB_DMA16;
    mixer_update_fm();
}

static uint8_t mixer_read(uint8_t r)
{
    switch (r) {
    case 0x04: return (uint8_t)((d.mix[0x32] & 0xF0) | (d.mix[0x33] >> 4));
    case 0x0E: return d.mix[0x0E];
    case 0x22: return (uint8_t)((d.mix[0x30] & 0xF0) | (d.mix[0x31] >> 4));
    case 0x26: return (uint8_t)((d.mix[0x34] & 0xF0) | (d.mix[0x35] >> 4));
    case 0x28: return (uint8_t)((d.mix[0x36] & 0xF0) | (d.mix[0x37] >> 4));
    case 0x2E: return (uint8_t)((d.mix[0x38] & 0xF0) | (d.mix[0x39] >> 4));
    case 0x82: return (uint8_t)(0x20 | (d.irq8 ? 1 : 0) | (d.irq16 ? 2 : 0));
    default:   return d.mix[r];
    }
}

static void mixer_write(uint8_t r, uint8_t v)
{
    switch (r) {
    case 0x00:
        mixer_reset();
        return;
    case 0x04:
        d.mix[0x32] = (uint8_t)((v & 0xF0) | 0x08);
        d.mix[0x33] = (uint8_t)(((v & 0x0F) << 4) | 0x08);
        return;
    case 0x0E:                      /* SB Pro output stereo / filter control */
        d.mix[0x0E] = v;
        return;
    case 0x22:
        d.mix[0x30] = (uint8_t)((v & 0xF0) | 0x08);
        d.mix[0x31] = (uint8_t)(((v & 0x0F) << 4) | 0x08);
        mixer_update_fm();
        return;
    case 0x26:
        d.mix[0x34] = (uint8_t)((v & 0xF0) | 0x08);
        d.mix[0x35] = (uint8_t)(((v & 0x0F) << 4) | 0x08);
        mixer_update_fm();
        return;
    case 0x28:
        d.mix[0x36] = (uint8_t)((v & 0xF0) | 0x08);
        d.mix[0x37] = (uint8_t)(((v & 0x0F) << 4) | 0x08);
        return;
    case 0x2E:                      /* SB Pro line-in volume */
        d.mix[0x38] = (uint8_t)((v & 0xF0) | 0x08);
        d.mix[0x39] = (uint8_t)(((v & 0x0F) << 4) | 0x08);
        return;
    case 0x80: {
        uint8_t old_irq = d.irq_line;
        d.mix[0x80] = v & 0x0F;
        d.irq_line = (v & 0x04) ? 7 : (v & 0x02) ? 5 : (v & 0x08) ? 10 : (v & 0x01) ? 9 : SB_IRQ;
        if (d.irq_line != old_irq) {
            pic_irq(old_irq, false);
            dsp_update_irq();
        }
        return;
    }
    case 0x81:
        d.mix[0x81] = v & 0xEB;
        d.dma8  = (v & 0x02) ? 1 : (v & 0x08) ? 3 : (v & 0x01) ? 0 : SB_DMA;
        d.dma16 = (v & 0x20) ? 5 : (v & 0x40) ? 6 : (v & 0x80) ? 7 : SB_DMA16;
        return;
    case 0x82:
        return;                     /* read-only IRQ status */
    default:
        d.mix[r] = v;
        if (r == 0x30 || r == 0x31 || r == 0x34 || r == 0x35) {
            mixer_update_fm();
        }
        return;
    }
}

/* A byte's samples (sample periods) */
static unsigned samples_of(uint8_t kind)
{
    return kind == K_ADPCM4 ? 2 : kind == K_ADPCM3 ? 3 : kind == K_ADPCM2 ? 4 : 1;
}

static void dsp_answer(uint8_t v)
{
    if (d.out_count < (int)sizeof(d.out)) {
        d.out[(d.out_head + d.out_count++) % (int)sizeof(d.out)] = v;
    }
}

static void dsp_irq(void)
{
    if (d.is16) {
        d.irq16 = true;
    } else {
        d.irq8 = true;
    }
    dsp_update_irq();
}

static void midi_out(uint8_t v)
{
    d.midi_bytes++;
    if (pc.cfg.midi) {
        pc.cfg.midi(v);
    }
}

/* The current block's end, for the event */
static void wake_for_block(void)
{
    pc_schedule(sound_next_event());
}

static void dsp_start(int mode, uint8_t kind, uint32_t bytes, bool ref, bool high)
{
    speaker_run();                  /* (what came before at the old settings) */
    if (d.mode == DSP_AUTO && mode == DSP_SINGLE && kind != K_SILENCE && !high) {
        /* "The DSP will, at the end of the current block transfer, exit
         * auto-init mode and process the new DMA mode I/O command"
         */
        d.next = true;
        d.next_kind = kind;
        d.next_ref = ref;
        d.next_left = bytes;
        return;
    }
    d.mode = mode;
    d.kind = kind;
    d.left = bytes;
    d.ref = ref;
    d.high = high;
    d.is16 = false;
    d.stereo = false;
    d.is_signed = false;
    d.is_record = (kind == K_RECORD);
    d.next = false;
    d.paused = false;
    d.exit_auto = false;
    d.ending = false;
    d.codes = 0;
    d.phase = 0;
    wake_for_block();
}

static void dsp_start_sb16(bool is16, bool auto_init, bool record, uint8_t fmt, uint32_t count)
{
    speaker_run();
    d.mode = auto_init ? DSP_AUTO : DSP_SINGLE;
    d.kind = K_SB16;
    d.is16 = is16;
    d.stereo = (fmt & 0x20) != 0;
    d.is_signed = (fmt & 0x10) != 0;
    d.is_record = record;
    d.block = count;
    d.left = count;
    d.ref = false;
    d.high = false;
    d.next = false;
    d.paused = false;
    d.exit_auto = false;
    d.ending = false;
    d.codes = 0;
    d.phase = 0;
    wake_for_block();
}

/* A block's last byte came: the interrupt, and what follows */
static void dsp_block_end(void)
{
    dsp_irq();
    if (d.next) {
        d.next = false;
        d.mode = DSP_SINGLE;
        d.kind = d.next_kind;
        d.ref = d.next_ref;
        d.left = d.next_left;
    } else if (d.mode == DSP_AUTO && !d.exit_auto) {
        d.left = d.block;
    } else {
        d.mode = DSP_IDLE;
        d.high = false;             /* (91h, 99h: high-speed mode ends with its block) */
    }
}

/* The block's next byte, at the start of its first sample period; false
 * while the DMA channel doesn't give it (masked, or its count ran out)
 */
static bool dsp_fetch(void)
{
    uint8_t b = 0x80;               /* (a verify transfer moves nothing) */
    bool tc;
    if (d.kind == K_SILENCE) {
        d.level = 0x80;
    } else if (dma_transfer(d.dma8, &b, 1, d.kind == K_RECORD, &tc) == 0) {
        return false;
    }
    if (d.ref) {
        d.ref = false;              /* the reference: the level to start from */
        d.level = b;
        d.step = 0;
        d.codes = 0;
    } else {
        d.byte = b;
        d.byte_kind = d.kind;
        d.codes = (uint8_t)samples_of(d.kind);
    }
    if (--d.left == 0) {
        dsp_block_end();
    }
    return true;
}

/* Creative's ADPCM: a code's top bit the sign, the rest a magnitude m
 * that the step scales (m, 2m + 1, 4m + 2, 8m + 4, ...: (2m + 1) x 2^step
 * / 2; 2.6 bits' fifth step 5(2m + 1)), clamped to the DAC's range; the
 * step goes up after a code at the top magnitudes, down after a 0. The
 * steps as DOSBox decodes them (its behaviour, not its code; MultimediaWiki's
 * "Creative 8 bits ADPCM" is a rougher guess); not compared with a card.
 */
static void adpcm(unsigned code, unsigned bits, unsigned top, unsigned max_step)
{
    unsigned m = code & ((1u << (bits - 1)) - 1);
    unsigned twice = bits == 3 && d.step == 4 ? 10u : 1u << d.step;     /* twice the step */
    int delta = (int)(((2u * m + 1u) * twice) >> 1);
    int v = (int)d.level + ((code >> (bits - 1)) & 1 ? -delta : delta);
    d.level = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
    if (m >= top) {
        if (d.step < max_step) {
            d.step++;
        }
    } else if (m == 0 && d.step > 0) {
        d.step--;
    }
}

/* The byte's next sample: codes from its top bits down; 2.6 bits are two
 * of 3 and one of 2 (a 3-bit code with its low bit 0)
 */
static void dsp_code(void)
{
    unsigned b = d.byte, k = samples_of(d.byte_kind) - d.codes;
    switch (d.byte_kind) {
    case K_PCM:
        d.level = d.byte;
        break;
    case K_ADPCM4:
        adpcm(k == 0 ? b >> 4 : b & 15, 4, 5, 3);
        break;
    case K_ADPCM3:
        adpcm(k == 0 ? b >> 5 : k == 1 ? (b >> 2) & 7 : (b & 3) << 1, 3, 3, 4);
        break;
    case K_ADPCM2:
        adpcm((b >> (6 - 2 * k)) & 3, 2, 1, 5);
        break;
    default:                        /* silence, recording: the level as it is */
        break;
    }
    d.codes--;
}

/* Fetch one SB16 mono/stereo 8-bit or 16-bit sample from DMA */
static bool dsp_fetch_sb16_one(int16_t *out)
{
    bool tc;
    if (d.is16) {
        uint8_t raw[2] = { 0, d.is_signed ? 0 : 0x80 };
        if (dma_transfer(d.dma16, raw, 2, d.is_record, &tc) < 2) {
            return false;
        }
        uint16_t w = (uint16_t)(raw[0] | (raw[1] << 8));
        *out = d.is_record ? 0 : (d.is_signed ? (int16_t)w : (int16_t)(w ^ 0x8000u));
    } else {
        uint8_t b = d.is_signed ? 0 : 0x80;
        if (dma_transfer(d.dma8, &b, 1, d.is_record, &tc) == 0) {
            return false;
        }
        *out = d.is_record ? 0 : (d.is_signed ? (int16_t)((int8_t)b << 8) : (int16_t)(((int)b - 0x80) << 8));
    }
    if (--d.left == 0) {
        dsp_block_end();
    }
    return true;
}

/* One sample period */
static void dsp_period(void)
{
    if (d.kind == K_SB16) {
        if (d.mode == DSP_IDLE) {
            d.ending = false;
            d.out_l = d.out_r = 0;
            return;
        }
        int16_t sl = 0, sr = 0;
        if (!dsp_fetch_sb16_one(&sl)) {
            return;
        }
        if (d.stereo && d.mode != DSP_IDLE) {
            if (!dsp_fetch_sb16_one(&sr)) {
                d.out_l = sl;
                return;
            }
        } else {
            sr = sl;
        }
        d.out_l = sl;
        d.out_r = sr;
        if (d.mode == DSP_IDLE) {
            d.ending = true;
        }
        return;
    }
    if (d.codes == 0) {
        if (d.mode == DSP_IDLE) {
            d.ending = false;
            d.level = 0x80;
            return;
        }
        if (!dsp_fetch()) {
            return;                 /* waiting for the DMA */
        }
        if (d.codes == 0 && d.mode != DSP_IDLE && !dsp_fetch()) {
            return;                 /* (the reference byte has no sample of its own) */
        }
    }
    if (d.codes) {
        dsp_code();
    }
    if (d.mode == DSP_IDLE && d.codes == 0) {
        d.ending = true;
    }
}

void sound_sample(int32_t *l, int32_t *r)
{
    if ((d.mode != DSP_IDLE || d.codes || d.ending) && !d.paused && !d.reset && d.rate) {
        d.phase += d.rate;
        while (d.phase >= PC_AUDIO_HZ) {
            d.phase -= PC_AUDIO_HZ;
            dsp_period();
        }
    }
    int32_t sl, sr;
    if (d.kind == K_SB16) {
        sl = ((int32_t)d.out_l * SB_LEVEL) >> 8;
        sr = ((int32_t)d.out_r * SB_LEVEL) >> 8;
    } else if (d.speaker || pc.cfg.sb16) {
        sl = sr = ((int32_t)d.level - 0x80) * SB_LEVEL;
    } else {
        return;
    }
    if (pc.cfg.sb16) {
        int32_t ml = (d.mix[0x30] >> 3) * (d.mix[0x32] >> 3);
        int32_t mr = (d.mix[0x31] >> 3) * (d.mix[0x33] >> 3);
        sl = (sl * ml) / (31 * 31);
        sr = (sr * mr) / (31 * 31);
    }
    *l += sl;
    *r += sr;
}

static uint32_t length(void)
{
    return (uint32_t)(d.param[0] | d.param[1] << 8) + 1u;
}

static void dsp_command(void)
{
    switch (d.cmd) {
    case 0x10:                      /* direct DAC */
        speaker_run();
        d.level = d.param[0];
        break;
    case 0x14:                      /* 8-bit single-cycle DMA out */
        dsp_start(DSP_SINGLE, K_PCM, length(), false, false);
        break;
    case 0x16: case 0x17:           /* 2-bit ADPCM (17h: with its reference byte) */
        dsp_start(DSP_SINGLE, K_ADPCM2, length(), d.cmd == 0x17, false);
        break;
    case 0x74: case 0x75:           /* 4-bit ADPCM */
        dsp_start(DSP_SINGLE, K_ADPCM4, length(), d.cmd == 0x75, false);
        break;
    case 0x76: case 0x77:           /* 2.6-bit ADPCM */
        dsp_start(DSP_SINGLE, K_ADPCM3, length(), d.cmd == 0x77, false);
        break;
    case 0x1C:                      /* 8-bit auto-init DMA out */
        dsp_start(DSP_AUTO, K_PCM, d.block, false, false);
        break;
    case 0x1F:                      /* ADPCM auto-init, from a reference byte */
        dsp_start(DSP_AUTO, K_ADPCM2, d.block, true, false);
        break;
    case 0x7D:
        dsp_start(DSP_AUTO, K_ADPCM4, d.block, true, false);
        break;
    case 0x7F:
        dsp_start(DSP_AUTO, K_ADPCM3, d.block, true, false);
        break;
    case 0x90:                      /* high speed: auto-init and single-cycle, out and in */
        dsp_start(DSP_AUTO, K_PCM, d.block, false, true);
        break;
    case 0x91:
        dsp_start(DSP_SINGLE, K_PCM, d.block, false, true);
        break;
    case 0x98:
        dsp_start(DSP_AUTO, K_RECORD, d.block, false, true);
        break;
    case 0x99:
        dsp_start(DSP_SINGLE, K_RECORD, d.block, false, true);
        break;
    case 0x20:                      /* direct ADC: silence */
        dsp_answer(0x80);
        break;
    case 0x24:                      /* 8-bit single-cycle DMA in: silence */
        dsp_start(DSP_SINGLE, K_RECORD, length(), false, false);
        break;
    case 0x2C:                      /* auto-init DMA in */
        dsp_start(DSP_AUTO, K_RECORD, d.block, false, false);
        break;
    case 0x30:                      /* MIDI in, polling and interrupt mode: nothing comes */
    case 0x31:
        break;
    case 0x34: case 0x35: case 0x36: case 0x37:     /* MIDI UART mode (with time stamps) */
        d.uart = true;
        break;
    case 0x38:                      /* a MIDI byte out */
        midi_out(d.param[0]);
        break;
    case 0x40:                      /* the time constant */
        speaker_run();
        d.rate = 1000000u / (256u - d.param[0]);
        break;
    case 0x41: case 0x42:           /* SB16: set output / input sample rate (big-endian Hz) */
        if (pc.cfg.sb16) {
            speaker_run();
            uint32_t hz = ((uint32_t)d.param[0] << 8) | d.param[1];
            if (hz >= 5000 && hz <= 48000) {
                d.rate = hz;
            }
        }
        break;
    case 0x48:                      /* the block length */
        d.block = length();
        break;
    case 0x80:                      /* silence, then the interrupt */
        dsp_start(DSP_SINGLE, K_SILENCE, length(), false, false);
        break;
    case 0xD0:                      /* pause 8-bit */
        speaker_run();
        if (!d.is16) {
            d.paused = true;
        }
        break;
    case 0xD4:                      /* continue 8-bit */
        speaker_run();
        if (!d.is16) {
            d.paused = false;
            wake_for_block();
        }
        break;
    case 0xD5:                      /* SB16: pause 16-bit */
        if (pc.cfg.sb16) {
            speaker_run();
            if (d.is16) {
                d.paused = true;
            }
        }
        break;
    case 0xD6:                      /* SB16: continue 16-bit */
        if (pc.cfg.sb16) {
            speaker_run();
            if (d.is16) {
                d.paused = false;
                wake_for_block();
            }
        }
        break;
    case 0xD1:                      /* the speaker on, off */
    case 0xD3:
        speaker_run();
        d.speaker = d.cmd == 0xD1;
        break;
    case 0xD8:
        dsp_answer(d.speaker ? 0xFF : 0x00);
        break;
    case 0xD9:                      /* SB16: exit 16-bit auto-init */
        if (pc.cfg.sb16 && d.is16) {
            d.exit_auto = true;
        }
        break;
    case 0xDA:                      /* auto-init: this block is the last */
        if (!d.is16) {
            d.exit_auto = true;
        }
        break;
    case 0xE0:                      /* identification: the byte inverted */
        dsp_answer((uint8_t)~d.param[0]);
        break;
    case 0xE1:                      /* the version: 4.05 (SB16) or 2.01 */
        dsp_answer(pc.cfg.sb16 ? 0x04 : 0x02);
        dsp_answer(pc.cfg.sb16 ? 0x05 : 0x01);
        break;
    case 0xE3:                      /* SB16: copyright string */
        if (pc.cfg.sb16) {
            static const char copy[] = "COPYRIGHT (C) CREATIVE TECHNOLOGY LTD, 1992.";
            for (size_t i = 0; i <= sizeof(copy) - 1; i++) {
                dsp_answer((uint8_t)copy[i]);
            }
        }
        break;
    case 0xE4:
        d.test = d.param[0];
        break;
    case 0xE8:
        dsp_answer(d.test);
        break;
    case 0xF2:                      /* trigger 8-bit interrupt now */
        d.irq8 = true;
        dsp_update_irq();
        break;
    case 0xF3:                      /* SB16: trigger 16-bit interrupt now */
        if (pc.cfg.sb16) {
            d.irq16 = true;
            dsp_update_irq();
        }
        break;
    case 0xF8:
        dsp_answer(0x00);
        break;
    default:
        if (pc.cfg.sb16 && ((d.cmd & 0xF0) == 0xB0 || (d.cmd & 0xF0) == 0xC0)) {
            bool is16 = (d.cmd & 0xF0) == 0xB0;
            bool record = (d.cmd & 0x08) != 0;
            bool auto_init = (d.cmd & 0x04) != 0;
            uint32_t count = ((uint32_t)d.param[1] | ((uint32_t)d.param[2] << 8)) + 1u;
            dsp_start_sb16(is16, auto_init, record, d.param[0], count);
        }
        break;
    }
}

static uint8_t params(uint8_t cmd)
{
    if (pc.cfg.sb16) {
        if (cmd == 0x41 || cmd == 0x42) {
            return 2;
        }
        if ((cmd & 0xF0) == 0xB0 || (cmd & 0xF0) == 0xC0) {
            return 3;
        }
    }
    switch (cmd) {
    case 0x10: case 0x38: case 0x40: case 0xE0: case 0xE2: case 0xE4:
        return 1;
    case 0x14: case 0x16: case 0x17: case 0x24: case 0x48:
    case 0x74: case 0x75: case 0x76: case 0x77: case 0x80:
        return 2;
    default:
        return 0;
    }
}

static void dsp_write(uint8_t v)
{
    if (d.reset) {
        return;
    }
    if (d.uart) {
        midi_out(v);
        return;
    }
    if (d.high) {
        return;                     /* "In high-speed mode, the DSP will not accept any other commands" */
    }
    if (d.need) {
        d.param[d.got++] = v;
        if (d.got == d.need) {
            d.need = 0;
            dsp_command();
        }
        return;
    }
    d.cmd = v;
    d.got = 0;
    d.need = params(v);
    if (d.need == 0) {
        dsp_command();
    }
}

/* The reset's end. From high-speed or MIDI UART mode it ends that mode and
 * "restores all the DSP parameters to their states prior to entering" it:
 * the time constant, the block size and the speaker stay
 */
static void dsp_reset(void)
{
    speaker_run();
    bool keep = d.high || d.uart;
    uint32_t rate = d.rate ? d.rate : 11025, block = d.block, midi = d.midi_bytes;
    bool speaker = d.speaker;
    uint8_t irq_line = d.irq_line ? d.irq_line : SB_IRQ;
    uint8_t dma8 = d.dma8 ? d.dma8 : SB_DMA;
    uint8_t dma16 = d.dma16 ? d.dma16 : SB_DMA16;
    uint8_t mix_addr = d.mix_addr;
    uint8_t mix[256];
    memcpy(mix, d.mix, sizeof(mix));
    memset(&d, 0, sizeof(d));
    d.rate = rate;
    d.block = keep ? block : 0x800;
    d.speaker = pc.cfg.sb16 || (keep && speaker);
    d.midi_bytes = midi;
    d.level = 0x80;
    d.irq_line = irq_line;
    d.dma8 = dma8;
    d.dma16 = dma16;
    d.mix_addr = mix_addr;
    memcpy(d.mix, mix, sizeof(mix));
    pic_irq(d.irq_line, false);
}

uint64_t sound_next_event(void)
{
    if (d.mode == DSP_IDLE || d.paused || d.reset || d.rate == 0 || d.left == 0) {
        return NEVER;
    }
    if (d.kind != K_SILENCE && !dma_ready(dsp_dma())) {
        return NEVER;               /* waiting for the DMA (its writes wake this) */
    }
    uint64_t periods;
    if (d.kind == K_SB16) {
        periods = d.stereo ? (d.left + 1u) / 2u : d.left;
    } else {
        /* the sample periods till the block's last byte: after the byte
         * playing, a byte's samples each (the reference byte comes with the
         * first one)
         */
        uint64_t per = samples_of(d.kind);
        if (d.ref) {
            periods = d.codes + 1u + (d.left > 1 ? (uint64_t)(d.left - 2) * per : 0);
        } else {
            periods = d.codes + 1u + (uint64_t)(d.left - 1) * per;
        }
    }
    uint64_t need = periods * PC_AUDIO_HZ;
    uint64_t samples = need > d.phase ? (need - d.phase + d.rate - 1) / d.rate : 1;
    return speaker_clock_after((uint32_t)(samples < 0x7FFFFFFF ? samples : 0x7FFFFFFF));
}

void sound_event(uint64_t now)
{
    if (now >= sound_next_event()) {
        speaker_run();
    }
}

/* The DMA controller's registers changed (dma.c, after speaker_run()): a
 * channel unmasked lets a waiting DSP go on
 */
void sound_dma_changed(void)
{
    wake_for_block();
}

/* ---- Ports ---- */

bool sound_in(uint16_t port, uint8_t *v)
{
    if (port == 0x388 || port == SB_BASE + 8) {
        *v = opl_status();
        return true;
    }
    if (port == 0x389 || port == SB_BASE + 9) {
        *v = 0xFF;
        return true;
    }
    if (pc.cfg.sb16 && (port == 0x38A || port == 0x38B)) {
        *v = 0xFF;
        return true;
    }
    if (pc.cfg.sb16 && (port == 0x330 || port == 0x331)) {
        if (port == 0x331) {        /* MPU-401 status: bit 7 DSR (0=data ready), bit 6 DRR (0=write ready) */
            *v = (uint8_t)(mpu.count ? 0x3F : 0xBF);
        } else if (mpu.count) {
            *v = mpu.out[mpu.head];
            mpu.head = (mpu.head + 1) % (int)sizeof(mpu.out);
            mpu.count--;
        } else {
            *v = 0xFF;
        }
        return true;
    }
    if (port < SB_BASE || port > SB_BASE + 0x0F) {
        return false;
    }
    switch (port - SB_BASE) {
    case 0x00:                      /* SB16 FM status mirror */
        *v = pc.cfg.sb16 ? opl_status() : 0xFF;
        break;
    case 0x05:                      /* CT1745 mixer data */
        *v = pc.cfg.sb16 ? mixer_read(d.mix_addr) : 0xFF;
        break;
    case 0x0A:                      /* read data */
        if (d.out_count) {
            *v = d.out[d.out_head];
            d.out_head = (d.out_head + 1) % (int)sizeof(d.out);
            d.out_count--;
        } else {
            *v = 0xFF;
        }
        break;
    case 0x0C:                      /* write status: ready */
        *v = 0x7F;
        break;
    case 0x0E:                      /* read status (data there?), and 8-bit IRQ acknowledge */
        *v = (uint8_t)(d.out_count ? 0xFF : 0x7F);
        if (d.irq8) {
            d.irq8 = false;
            dsp_update_irq();
        }
        break;
    case 0x0F:                      /* SB16 16-bit IRQ acknowledge */
        *v = 0xFF;
        if (pc.cfg.sb16 && d.irq16) {
            d.irq16 = false;
            dsp_update_irq();
        }
        break;
    default:
        *v = 0xFF;
        break;
    }
    return true;
}

bool sound_out(uint16_t port, uint8_t v)
{
    if (port == 0x388 || port == SB_BASE + 8) {
        o.index = v;
        return true;
    }
    if (port == 0x389 || port == SB_BASE + 9) {
        opl_write(v);
        return true;
    }
    if (pc.cfg.sb16 && port == 0x38A) {
        o.index = (uint16_t)(0x100 | v);
        return true;
    }
    if (pc.cfg.sb16 && port == 0x38B) {
        opl_write(v);
        return true;
    }
    if (pc.cfg.sb16 && (port == 0x330 || port == 0x331)) {
        if (port == 0x330) {        /* MPU-401 data */
            if (mpu.uart) {
                midi_out(v);
            }
        } else {                    /* MPU-401 command */
            if (v == 0xFF) {
                mpu_reset();
                mpu_push(0xFE);
            } else if (v == 0x3F) {
                mpu.uart = true;
                mpu_push(0xFE);
            } else if (!mpu.uart) {
                mpu_push(0xFE);
                if (v == 0xAC) {
                    mpu_push(0x15);
                } else if (v == 0xAD) {
                    mpu_push(0x01);
                }
            }
        }
        return true;
    }
    if (port < SB_BASE || port > SB_BASE + 0x0F) {
        return false;
    }
    switch (port - SB_BASE) {
    case 0x00:                      /* SB16 FM bank 0 address mirror */
        if (pc.cfg.sb16) {
            o.index = v;
        }
        break;
    case 0x01:                      /* SB16 FM bank 0 data mirror */
        if (pc.cfg.sb16) {
            opl_write(v);
        }
        break;
    case 0x02:                      /* SB16 OPL3 bank 1 address */
        if (pc.cfg.sb16) {
            o.index = (uint16_t)(0x100 | v);
        }
        break;
    case 0x03:                      /* SB16 OPL3 bank 1 data */
        if (pc.cfg.sb16) {
            opl_write(v);
        }
        break;
    case 0x04:                      /* CT1745 mixer address */
        if (pc.cfg.sb16) {
            d.mix_addr = v;
        }
        break;
    case 0x05:                      /* CT1745 mixer data */
        if (pc.cfg.sb16) {
            speaker_run();
            mixer_write(d.mix_addr, v);
        }
        break;
    case 0x06:                      /* reset: 1 (the DSP stops) then 0, then AAh to read */
        if ((v & 1) && !d.reset) {
            speaker_run();
            d.reset = true;
        } else if (!(v & 1) && d.reset) {
            dsp_reset();
            dsp_answer(0xAA);
        }
        break;
    case 0x0C:
        dsp_write(v);
        break;
    default:
        break;
    }
    return true;
}

void sound_state(pc_machine_t *m)
{
    m->adlib_keys = 0;
    for (int ch = 0; ch < 9; ch++) {
        m->adlib_keys |= (o.reg[0xB0 + ch] & 0x20) ? 1u << ch : 0;
    }
    m->adlib_rhythm = o.reg[0xBD] & 0x3F;
    m->sb_playing = d.mode != DSP_IDLE && !d.paused && !d.reset;
    m->sb_auto = d.mode == DSP_AUTO;
    m->sb_speaker = d.speaker;
    m->sb_rate = d.rate;
    m->sb_high = d.high;
    m->sb_adpcm = d.kind == K_ADPCM4 ? 4 : d.kind == K_ADPCM3 ? 3 : d.kind == K_ADPCM2 ? 2 : 0;
    m->sb_record = d.kind == K_RECORD || d.is_record;
    m->sb_waiting = m->sb_playing && d.kind != K_SILENCE && !dma_ready(dsp_dma());
    m->sb_uart = d.uart;
    m->sb_midi_bytes = d.midi_bytes;
}

void sound_reset(void)
{
    if (s_opl == NULL) {
        OPL *opl = OPL_new(OPL_CLOCK, OPL_RATE);    /* (its own rate: no converter) */
        if (opl) {
            OPL_setChipType(opl, 2);                /* the YM3812 */
            OPL_reset(opl);
            __atomic_store_n(&s_opl, opl, __ATOMIC_RELEASE);
        }
    }
#ifndef ESP_PLATFORM
    if (pc.cfg.sb16 && s_opl3 == NULL) {
        opl3_t *o3 = opl3_new();
        if (o3) {
            __atomic_store_n(&s_opl3, o3, __ATOMIC_RELEASE);
        }
    }
    __atomic_store_n(&s_use_opl3, pc.cfg.sb16, __ATOMIC_RELEASE);
#endif
    memset(&o, 0, sizeof(o));
    queue(0x200, 0);                /* the chip's reset, in turn */
    d.rate = 0;
    d.uart = d.high = false;        /* (a power-on's reset: everything to its defaults) */
    d.midi_bytes = 0;
    mixer_reset();
    mpu_reset();
    dsp_reset();
}
