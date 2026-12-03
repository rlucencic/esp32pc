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

#define OPL_CLOCK       3579545
#define OPL_RATE        (OPL_CLOCK / 72)                /* 49,716 Hz */
#define QUEUE           1024                            /* register writes */
#define SB_BASE         0x220
#define SB_IRQ          7
#define SB_DMA          1
#define SB_LEVEL        40                              /* a DSP step's size in the mix */
#define OPL_GAIN        4                               /* the AdLib's in the mix */

/* ---- The OPL2: the machine's side ---- */

static struct {
    uint8_t index;
    uint8_t status;                 /* IRQ, timer 1, timer 2 (bits 7-5) */
    uint8_t reg[256];               /* as written (a resync's copy) */
    bool t1_on, t2_on;
    uint64_t t1_start, t2_start;    /* CPU clocks */
} o;

/* The writes for the speaker's task: reg 0x100 resets the chip */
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
    return (uint64_t)n * pc.cfg.cpu_hz / 1000000;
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
    return (uint8_t)(o.status | 0x06);  /* (the YM3812's low bits: not an OPL3) */
}

static void opl_write(uint8_t v)
{
    uint8_t r = o.index;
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

/* ---- The OPL2: the speaker's task's side ---- */

static OPL *s_opl;
static int32_t s_opl_prev, s_opl_cur;
static uint32_t s_opl_frac;         /* 16.16: where between them */
static uint32_t s_quiet;            /* samples in a row with nothing: then it rests */
static bool s_opl_on;

void sound_mix(int16_t *dst, int n, uint32_t first)
{
    if (__atomic_load_n(&s_opl, __ATOMIC_ACQUIRE) == NULL) {
        return;
    }
    static const uint32_t step = (uint32_t)(((uint64_t)OPL_RATE << 16) / PC_AUDIO_HZ);
    for (int i = 0; i < n; i++) {
        uint32_t at = first + (uint32_t)i;
        uint32_t head = __atomic_load_n(&s_head, __ATOMIC_ACQUIRE);
        if (s_resync) {
            s_resync = false;
            s_tail = head;
            for (int r = 1; r < 0xF6; r++) {
                OPL_writeReg(s_opl, (uint32_t)r, o.reg[r]);
            }
            s_opl_on = true;
        }
        while (s_tail != head && (int32_t)(s_queue[s_tail % QUEUE].stamp - at) <= 0) {
            uint16_t reg = s_queue[s_tail % QUEUE].reg;
            if (reg == 0x100) {
                OPL_reset(s_opl);
            } else {
                OPL_writeReg(s_opl, reg, s_queue[s_tail % QUEUE].value);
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
            s_opl_prev = s_opl_cur;
            s_opl_cur = OPL_calc(s_opl);
        }
        int32_t v = s_opl_prev + (int32_t)(((int64_t)(s_opl_cur - s_opl_prev) * s_opl_frac) >> 16);
        if (v == 0 && s_opl_cur == 0) {
            if (++s_quiet > (uint32_t)PC_AUDIO_HZ) {
                s_opl_on = false;   /* a second of silence: it rests till the next write */
            }
            continue;
        }
        s_quiet = 0;
        v *= OPL_GAIN;
        for (int c = 0; c < 2; c++) {
            int32_t m = dst[2 * i + c] + v;
            dst[2 * i + c] = (int16_t)(m < -32768 ? -32768 : m > 32767 ? 32767 : m);
        }
    }
}

/* ---- The Sound Blaster's DSP ---- */

enum { DSP_IDLE, DSP_SINGLE, DSP_AUTO };
/* What a block's bytes are */
enum { K_PCM, K_ADPCM4, K_ADPCM3, K_ADPCM2, K_SILENCE, K_RECORD };

static struct {
    uint8_t cmd, need, got;         /* the command being taken, its parameter bytes */
    uint8_t param[3];
    uint8_t out[16];                /* its answers (22Ah) */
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
    uint32_t rate;                  /* sample periods a second */
    uint32_t phase;                 /* x PC_AUDIO_HZ: towards the next sample period */
    uint32_t block;                 /* the auto-init and high-speed length (48h), bytes */
    uint32_t left;                  /* this block's bytes still to come from DMA */
    uint8_t byte, byte_kind;        /* the byte being played */
    uint8_t codes;                  /* its samples still to come */
    bool ending;                    /* the last block's last sample played: back to the middle */
    uint8_t level;                  /* the DAC's */
    uint8_t step;                   /* ADPCM's (0-3; 0-4 for 2.6 bits, 0-5 for 2) */
    uint8_t test;
    bool irq;
    uint32_t midi_bytes;            /* MIDI bytes sent (the machine card) */
} d;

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
    d.irq = true;
    pic_irq(SB_IRQ, true);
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
    } else if (dma_transfer(SB_DMA, &b, 1, d.kind == K_RECORD, &tc) == 0) {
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

/* One sample period */
static void dsp_period(void)
{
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

int32_t sound_sample(void)
{
    if ((d.mode != DSP_IDLE || d.codes || d.ending) && !d.paused && !d.reset && d.rate) {
        d.phase += d.rate;
        while (d.phase >= PC_AUDIO_HZ) {
            d.phase -= PC_AUDIO_HZ;
            dsp_period();
        }
    }
    return d.speaker ? ((int32_t)d.level - 0x80) * SB_LEVEL : 0;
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
    case 0x48:                      /* the block length */
        d.block = length();
        break;
    case 0x80:                      /* silence, then the interrupt */
        dsp_start(DSP_SINGLE, K_SILENCE, length(), false, false);
        break;
    case 0xD0:                      /* pause */
        speaker_run();
        d.paused = true;
        break;
    case 0xD4:                      /* continue */
        speaker_run();
        d.paused = false;
        wake_for_block();
        break;
    case 0xD1:                      /* the speaker on, off */
    case 0xD3:
        speaker_run();
        d.speaker = d.cmd == 0xD1;
        break;
    case 0xD8:
        dsp_answer(d.speaker ? 0xFF : 0x00);
        break;
    case 0xDA:                      /* auto-init: this block is the last */
        d.exit_auto = true;
        break;
    case 0xE0:                      /* identification: the byte inverted */
        dsp_answer((uint8_t)~d.param[0]);
        break;
    case 0xE1:                      /* the version: 2.01 */
        dsp_answer(0x02);
        dsp_answer(0x01);
        break;
    case 0xE4:
        d.test = d.param[0];
        break;
    case 0xE8:
        dsp_answer(d.test);
        break;
    case 0xF2:                      /* the interrupt, now */
        dsp_irq();
        break;
    case 0xF8:
        dsp_answer(0x00);
        break;
    default:                        /* not 2.01's (41h, 42h, Bxh, Cxh are the SB16's): taken, nothing done */
        break;
    }
}

static uint8_t params(uint8_t cmd)
{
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
    memset(&d, 0, sizeof(d));
    d.rate = rate;
    d.block = keep ? block : 0x800;
    d.speaker = keep && speaker;
    d.midi_bytes = midi;
    d.level = 0x80;
    pic_irq(SB_IRQ, false);
}

uint64_t sound_next_event(void)
{
    if (d.mode == DSP_IDLE || d.paused || d.reset || d.rate == 0 || d.left == 0) {
        return NEVER;
    }
    if (d.kind != K_SILENCE && !dma_ready(SB_DMA)) {
        return NEVER;               /* waiting for the DMA (its writes wake this) */
    }
    /* the sample periods till the block's last byte: after the byte
     * playing, a byte's samples each (the reference byte comes with the
     * first one)
     */
    uint64_t per = samples_of(d.kind), periods;
    if (d.ref) {
        periods = d.codes + 1u + (d.left > 1 ? (uint64_t)(d.left - 2) * per : 0);
    } else {
        periods = d.codes + 1u + (uint64_t)(d.left - 1) * per;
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
    if (port < SB_BASE || port > SB_BASE + 0x0F) {
        return false;
    }
    switch (port - SB_BASE) {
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
    case 0x0E:                      /* read status (data there?), and the interrupt's acknowledge */
        *v = (uint8_t)(d.out_count ? 0xFF : 0x7F);
        if (d.irq) {
            d.irq = false;
            pic_irq(SB_IRQ, false);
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
    if (port < SB_BASE || port > SB_BASE + 0x0F) {
        return false;
    }
    switch (port - SB_BASE) {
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
    m->sb_record = d.kind == K_RECORD;
    m->sb_waiting = m->sb_playing && d.kind != K_SILENCE && !dma_ready(SB_DMA);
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
    memset(&o, 0, sizeof(o));
    queue(0x100, 0);                /* the chip's reset, in turn */
    d.rate = 0;
    d.uart = d.high = false;        /* (a power-on's reset: everything to its defaults) */
    d.midi_bytes = 0;
    dsp_reset();
}
