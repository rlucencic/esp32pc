/*
 * Yamaha YMF262 (OPL3) stereo FM synthesizer (portable C99, MIT)
 */
#ifndef ESP_PLATFORM

#include "opl3.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define OPL3_ENV_MAX    511         /* 9-bit attenuation (511 = silence) */
#define OPL3_PHASE_BITS 10          /* 1024-entry waveform table */
#define OPL3_PHASE_MASK ((1u << OPL3_PHASE_BITS) - 1u)

enum { EG_OFF, EG_ATTACK, EG_DECAY, EG_SUSTAIN, EG_RELEASE };

typedef struct {
    /* Register parameters */
    uint8_t am, vib, egt, ksr, mult;    /* 0x20 */
    uint8_t ksl, tl;                    /* 0x40 */
    uint8_t ar, dr;                     /* 0x60 */
    uint8_t sl, rr;                     /* 0x80 */
    uint8_t ws;                         /* 0xE0 */
    /* Runtime state */
    uint32_t phase;                     /* 10.10 fixed-point phase */
    uint32_t env;                       /* 9-bit attenuation (0=loudest, 511=off) */
    uint8_t eg_state;
    uint8_t key;                        /* bit 0: normal key-on, bit 1: rhythm key-on */
    int32_t out[2];                     /* last 2 outputs (for feedback) */
    uint32_t ksl_att;                   /* cached KSL attenuation */
    uint8_t ksr_val;                    /* cached key scale rate */
} opl3_op_t;

typedef struct {
    uint16_t fnum;                      /* 10-bit F-number */
    uint8_t block;                      /* 3-bit octave */
    uint8_t fb;                         /* 3-bit feedback (0-7) */
    uint8_t cnt;                        /* 1-bit connection (0=FM, 1=AM) */
    uint8_t ch_l, ch_r;                 /* stereo L/R enables (OPL3 0xC0 bits 4-5) */
    uint8_t keyon;
} opl3_ch_t;

struct opl3_s {
    opl3_op_t op[36];                   /* 18 channels * 2 operators */
    opl3_ch_t ch[18];                   /* 0-8 bank 0, 9-17 bank 1 */
    uint8_t new_mode;                   /* reg 0x105 bit 0 (OPL3 enable) */
    uint8_t conn4;                      /* reg 0x104 bits 0-5 (4-op pairs) */
    uint8_t nts;                        /* reg 0x08 bit 6 (note select) */
    uint8_t dam, dvb, rhy;              /* reg 0xBD bits 7, 6, 5 */
    uint8_t wsel_en;                    /* reg 0x01 bit 5 (OPL2 waveform select enable) */
    uint32_t eg_timer;                  /* global envelope counter */
    uint32_t lfo_am_cnt, lfo_pm_cnt;    /* AM & PM LFO counters */
    uint32_t noise;                     /* 23-bit LFSR for rhythm noise */
};

/* Tables initialized once:
 * s_wave[8][1024]: signed 12-bit waveform samples (-4095..+4095)
 * s_att[1024]: exponential attenuation gain (0..4096, 12-bit fixed-point)
 */
static int16_t s_wave[8][1024];
static uint16_t s_att[1024];
static bool s_tables_ready;

/* Slot offset (0..21) -> channel (0..8) and operator (0=mod, 1=car) */
static const int8_t s_slot_ch[32] = {
    0, 1, 2, 0, 1, 2, -1, -1,
    3, 4, 5, 3, 4, 5, -1, -1,
    6, 7, 8, 6, 7, 8, -1, -1,
   -1,-1,-1,-1,-1,-1, -1, -1
};
static const int8_t s_slot_op[32] = {
    0, 0, 0, 1, 1, 1, -1, -1,
    0, 0, 0, 1, 1, 1, -1, -1,
    0, 0, 0, 1, 1, 1, -1, -1,
   -1,-1,-1,-1,-1,-1, -1, -1
};

/* Multiplier table (x2 so 0.5 is 1) */
static const uint8_t s_mult2[16] = {
    1, 2, 4, 6, 8, 10, 12, 14, 16, 18, 20, 20, 24, 24, 30, 30
};

/* KSL table (in 0.375 dB units = 2x attenuation steps) */
static const uint8_t s_ksl_base[16] = {
    0, 32, 40, 45, 48, 51, 53, 55, 56, 58, 59, 60, 61, 62, 63, 64
};
static const uint8_t s_ksl_shift[4] = { 8, 1, 2, 0 }; /* 0, 3, 1.5, 6 dB/oct */

/* Envelope increment table (8-step pattern for rate&3 = 0..3) */
static const uint8_t s_eg_inc[4][8] = {
    { 0, 1, 0, 1, 0, 1, 0, 1 },
    { 0, 1, 0, 1, 1, 1, 0, 1 },
    { 0, 1, 1, 1, 0, 1, 1, 1 },
    { 0, 1, 1, 1, 1, 1, 1, 1 },
};

/* 4-op channel pair table: 6 pairs (bit 0..5 of reg 0x104) */
static const uint8_t s_4op_a[6] = { 0, 1, 2,  9, 10, 11 };
static const uint8_t s_4op_b[6] = { 3, 4, 5, 12, 13, 14 };

static void init_tables(void)
{
    if (s_tables_ready) {
        return;
    }
    const double pi = 3.14159265358979323846;
    for (int i = 0; i < 1024; i++) {
        double a = (double)i * 2.0 * pi / 1024.0;
        double s = sin(a);
        /* 0: Sine */
        s_wave[0][i] = (int16_t)(s * 4095.0);
        /* 1: Half-sine */
        s_wave[1][i] = (i < 512) ? s_wave[0][i] : 0;
        /* 2: Abs-sine */
        s_wave[2][i] = (int16_t)(fabs(s) * 4095.0);
        /* 3: Pulse-sine (first quarter of each half) */
        s_wave[3][i] = ((i & 256) == 0) ? (int16_t)(fabs(s) * 4095.0) : 0;
        /* 4: Double-freq sine (first half only) */
        s_wave[4][i] = (i < 512) ? (int16_t)(sin(2.0 * a) * 4095.0) : 0;
        /* 5: Double-freq abs-sine (first half only) */
        s_wave[5][i] = (i < 512) ? (int16_t)(fabs(sin(2.0 * a)) * 4095.0) : 0;
        /* 6: Square */
        s_wave[6][i] = (i < 512) ? 4095 : -4095;
        /* 7: Derived exponential sawtooth */
        if (i < 512) {
            double x = (double)i / 512.0;
            s_wave[7][i] = (int16_t)(pow(2.0, -x * 6.0) * 4095.0);
        } else {
            double x = (double)(1023 - i) / 512.0;
            s_wave[7][i] = (int16_t)(-pow(2.0, -x * 6.0) * 4095.0);
        }
    }
    /* 1 step = 0.1875 dB (512 steps = 96 dB) -> 2^(-i / 32) */
    for (int i = 0; i < 1024; i++) {
        double g = pow(2.0, -(double)i / 32.0);
        int v = (int)(g * 4096.0 + 0.5);
        s_att[i] = (uint16_t)(v > 4096 ? 4096 : v);
    }
    s_tables_ready = true;
}

static void update_ch_ops(opl3_t *chip, int ch_idx)
{
    const opl3_ch_t *ch = &chip->ch[ch_idx];
    uint8_t fhi = (uint8_t)((ch->fnum >> 6) & 15);
    int ksl_raw = (int)s_ksl_base[fhi] - (7 - (int)ch->block) * 8;
    if (ksl_raw < 0) {
        ksl_raw = 0;
    }
    uint8_t kcode = (uint8_t)((ch->block << 1) | ((ch->fnum >> (chip->nts ? 8 : 9)) & 1));
    for (int o = 0; o < 2; o++) {
        opl3_op_t *op = &chip->op[ch_idx * 2 + o];
        op->ksl_att = op->ksl ? ((uint32_t)ksl_raw << 1) >> s_ksl_shift[op->ksl] : 0;
        op->ksr_val = op->ksr ? kcode : (kcode >> 2);
    }
}

static void op_keyon(opl3_op_t *op, uint8_t mask)
{
    if (!op->key) {
        op->phase = 0;
        op->eg_state = (op->ar >= 15) ? EG_DECAY : EG_ATTACK;
        if (op->ar >= 15) {
            op->env = 0;
        }
    }
    op->key |= mask;
}

static void op_keyoff(opl3_op_t *op, uint8_t mask)
{
    if (op->key) {
        op->key &= (uint8_t)~mask;
        if (!op->key && op->eg_state != EG_OFF) {
            op->eg_state = EG_RELEASE;
        }
    }
}

/* Advance one operator's envelope generator */
static void op_eg_step(opl3_t *chip, opl3_op_t *op)
{
    if (op->eg_state == EG_OFF) {
        op->env = OPL3_ENV_MAX;
        return;
    }
    uint8_t rate_base = 0;
    switch (op->eg_state) {
    case EG_ATTACK:  rate_base = op->ar; break;
    case EG_DECAY:   rate_base = op->dr; break;
    case EG_SUSTAIN: rate_base = op->egt ? 0 : op->rr; break;
    case EG_RELEASE: rate_base = op->rr; break;
    default: break;
    }
    if (rate_base == 0) {
        return;
    }
    int rate = (int)rate_base * 4 + (int)op->ksr_val;
    if (rate > 63) {
        rate = 63;
    }
    int rhi = rate >> 2;
    int rlo = rate & 3;
    int shift = (rhi < 12) ? (13 - rhi) : 1;
    if (shift > 0 && (chip->eg_timer & ((1u << shift) - 1u)) != 0) {
        return;
    }
    uint32_t step = s_eg_inc[rlo][(chip->eg_timer >> shift) & 7u];
    if (rhi >= 13) {
        step <<= (rhi - 12);
    }
    if (step == 0) {
        return;
    }
    if (op->eg_state == EG_ATTACK) {
        if (rhi >= 15) {
            op->env = 0;
        } else {
            uint32_t dec = ((op->env * step) >> 3) + 1u;
            op->env = (dec >= op->env) ? 0 : (op->env - dec);
        }
        if (op->env == 0) {
            op->eg_state = EG_DECAY;
        }
    } else {
        op->env += step;
        if (op->eg_state == EG_DECAY) {
            uint32_t sl_lvl = (op->sl == 15) ? OPL3_ENV_MAX : ((uint32_t)op->sl << 4);
            if (op->env >= sl_lvl) {
                op->env = sl_lvl;
                op->eg_state = EG_SUSTAIN;
            }
        }
        if (op->env >= OPL3_ENV_MAX) {
            op->env = OPL3_ENV_MAX;
            op->eg_state = EG_OFF;
        }
    }
}

/* Compute one operator output given phase modulation input */
static int32_t op_calc(const opl3_t *chip, opl3_op_t *op, const opl3_ch_t *ch, int32_t mod, int32_t pm_delta, uint32_t am_att)
{
    uint32_t fnum = ch->fnum;
    if (op->vib) {
        int32_t d = (int32_t)((fnum >> 7) * (uint32_t)(pm_delta >= 0 ? pm_delta : -pm_delta)) >> 3;
        fnum = (uint32_t)((int32_t)fnum + (pm_delta >= 0 ? d : -d));
    }
    uint32_t inc = ((fnum << ch->block) * s_mult2[op->mult]) >> 2;
    op->phase = (op->phase + inc) & 0xFFFFFu;

    uint32_t att = op->env + ((uint32_t)op->tl << 2) + op->ksl_att + (op->am ? am_att : 0);
    int32_t val = 0;
    if (att < 512) {
        uint8_t ws = chip->new_mode ? (op->ws & 7) : (chip->wsel_en ? (op->ws & 3) : 0);
        uint32_t ph = ((op->phase >> 10) + (uint32_t)(mod >> 1)) & OPL3_PHASE_MASK;
        val = ((int32_t)s_wave[ws][ph] * (int32_t)s_att[att]) >> 12;
    }
    op->out[1] = op->out[0];
    op->out[0] = val;
    return val;
}

static inline int32_t op_fb(const opl3_op_t *op, uint8_t fb)
{
    return fb ? ((op->out[0] + op->out[1]) >> (9 - fb)) : 0;
}

opl3_t *opl3_new(void)
{
    init_tables();
    opl3_t *chip = calloc(1, sizeof(opl3_t));
    if (chip) {
        opl3_reset(chip);
    }
    return chip;
}

void opl3_delete(opl3_t *chip)
{
    free(chip);
}

void opl3_reset(opl3_t *chip)
{
    memset(chip, 0, sizeof(*chip));
    chip->noise = 1;
    for (int i = 0; i < 36; i++) {
        chip->op[i].env = OPL3_ENV_MAX;
        chip->op[i].eg_state = EG_OFF;
    }
    for (int i = 0; i < 18; i++) {
        chip->ch[i].ch_l = 1;
        chip->ch[i].ch_r = 1;
    }
}

void opl3_write(opl3_t *chip, uint16_t reg, uint8_t val)
{
    int bank = (reg >> 8) & 1;
    uint8_t r = (uint8_t)(reg & 0xFF);

    if (bank == 1 && r == 0x05) {
        chip->new_mode = val & 1;
        return;
    }
    if (bank == 1 && r == 0x04) {
        chip->conn4 = val & 0x3F;
        return;
    }
    if (bank == 0 && r == 0x01) {
        chip->wsel_en = (val >> 5) & 1;
        return;
    }
    if (bank == 0 && r == 0x08) {
        chip->nts = (val >> 6) & 1;
        for (int c = 0; c < 18; c++) {
            update_ch_ops(chip, c);
        }
        return;
    }
    if (bank == 0 && r == 0xBD) {
        chip->dam = (val >> 7) & 1;
        chip->dvb = (val >> 6) & 1;
        chip->rhy = (val >> 5) & 1;
        if (chip->rhy) {
            /* BD: ch 6 op 0+1, HH: ch 7 op 0, SD: ch 7 op 1, TOM: ch 8 op 0, CYM: ch 8 op 1 */
            if (val & 0x10) { op_keyon(&chip->op[12], 2); op_keyon(&chip->op[13], 2); }
            else            { op_keyoff(&chip->op[12], 2); op_keyoff(&chip->op[13], 2); }
            if (val & 0x08) op_keyon(&chip->op[15], 2); else op_keyoff(&chip->op[15], 2);
            if (val & 0x04) op_keyon(&chip->op[16], 2); else op_keyoff(&chip->op[16], 2);
            if (val & 0x02) op_keyon(&chip->op[17], 2); else op_keyoff(&chip->op[17], 2);
            if (val & 0x01) op_keyon(&chip->op[14], 2); else op_keyoff(&chip->op[14], 2);
        } else {
            for (int i = 12; i < 18; i++) {
                op_keyoff(&chip->op[i], 2);
            }
        }
        return;
    }

    /* Operator registers: 0x20-0x35, 0x40-0x55, 0x60-0x75, 0x80-0x95, 0xE0-0xF5 */
    if ((r >= 0x20 && r <= 0x95) || (r >= 0xE0 && r <= 0xF5)) {
        int slot = r & 0x1F;
        if (slot >= 32 || s_slot_ch[slot] < 0) {
            return;
        }
        int ch_idx = bank * 9 + s_slot_ch[slot];
        opl3_op_t *op = &chip->op[ch_idx * 2 + s_slot_op[slot]];
        switch (r & 0xE0) {
        case 0x20:
            op->am   = (val >> 7) & 1;
            op->vib  = (val >> 6) & 1;
            op->egt  = (val >> 5) & 1;
            op->ksr  = (val >> 4) & 1;
            op->mult = val & 0x0F;
            update_ch_ops(chip, ch_idx);
            break;
        case 0x40:
            op->ksl = (val >> 6) & 3;
            op->tl  = val & 0x3F;
            update_ch_ops(chip, ch_idx);
            break;
        case 0x60:
            op->ar = (val >> 4) & 0x0F;
            op->dr = val & 0x0F;
            break;
        case 0x80:
            op->sl = (val >> 4) & 0x0F;
            op->rr = val & 0x0F;
            break;
        case 0xE0:
            op->ws = val & 7;
            break;
        }
        return;
    }

    /* Channel registers: 0xA0-0xA8, 0xB0-0xB8, 0xC0-0xC8 */
    if ((r & 0x0F) > 8) {
        return;
    }
    int ch_idx = bank * 9 + (r & 0x0F);
    opl3_ch_t *ch = &chip->ch[ch_idx];
    switch (r & 0xF0) {
    case 0xA0:
        ch->fnum = (uint16_t)((ch->fnum & 0x300) | val);
        update_ch_ops(chip, ch_idx);
        break;
    case 0xB0: {
        ch->fnum = (uint16_t)((ch->fnum & 0x0FF) | ((val & 3) << 8));
        ch->block = (val >> 2) & 7;
        uint8_t kon = (val >> 5) & 1;
        update_ch_ops(chip, ch_idx);
        if (kon != ch->keyon) {
            ch->keyon = kon;
            /* Check if this channel is the master of an active 4-op pair */
            int pair_b = -1;
            if (chip->new_mode) {
                for (int p = 0; p < 6; p++) {
                    if ((chip->conn4 & (1u << p)) && s_4op_a[p] == ch_idx) {
                        pair_b = s_4op_b[p];
                        break;
                    }
                }
            }
            if (kon) {
                op_keyon(&chip->op[ch_idx * 2], 1);
                op_keyon(&chip->op[ch_idx * 2 + 1], 1);
                if (pair_b >= 0) {
                    op_keyon(&chip->op[pair_b * 2], 1);
                    op_keyon(&chip->op[pair_b * 2 + 1], 1);
                }
            } else {
                op_keyoff(&chip->op[ch_idx * 2], 1);
                op_keyoff(&chip->op[ch_idx * 2 + 1], 1);
                if (pair_b >= 0) {
                    op_keyoff(&chip->op[pair_b * 2], 1);
                    op_keyoff(&chip->op[pair_b * 2 + 1], 1);
                }
            }
        }
        break;
    }
    case 0xC0:
        ch->cnt  = val & 1;
        ch->fb   = (val >> 1) & 7;
        ch->ch_l = (val >> 4) & 1;
        ch->ch_r = (val >> 5) & 1;
        break;
    }
}

void opl3_calc(opl3_t *chip, int32_t *out_l, int32_t *out_r)
{
    chip->eg_timer++;
    /* AM LFO (~3.7 Hz triangle wave, 0..26 in 0.1875 dB units when dam=1, 0..6 when dam=0) */
    chip->lfo_am_cnt = (chip->lfo_am_cnt + 1) & 0x3FFF;
    uint32_t am_tri = (chip->lfo_am_cnt >> 8);
    if (am_tri >= 32) {
        am_tri = 63 - am_tri;
    }
    uint32_t am_att = chip->dam ? (am_tri * 26u / 31u) : (am_tri * 6u / 31u);

    /* PM LFO (~6.1 Hz, -8..+8 when dvb=1, -4..+4 when dvb=0) */
    chip->lfo_pm_cnt = (chip->lfo_pm_cnt + 1) & 0x1FFF;
    static const int8_t pm_tbl[8] = { 0, 4, 8, 4, 0, -4, -8, -4 };
    int32_t pm_delta = pm_tbl[(chip->lfo_pm_cnt >> 10) & 7];
    if (!chip->dvb) {
        pm_delta >>= 1;
    }

    /* 23-bit LFSR noise */
    uint32_t nbit = ((chip->noise >> 0) ^ (chip->noise >> 14) ^ (chip->noise >> 15) ^ (chip->noise >> 22)) & 1;
    chip->noise = (chip->noise >> 1) | (nbit << 22);

    /* Step envelopes */
    int num_ch = chip->new_mode ? 18 : 9;
    for (int i = 0; i < num_ch * 2; i++) {
        op_eg_step(chip, &chip->op[i]);
    }

    /* Mark channels claimed as second half of an active 4-op pair */
    uint8_t handled[18];
    memset(handled, 0, sizeof(handled));

    int32_t sum_l = 0, sum_r = 0;

    if (chip->new_mode && chip->conn4) {
        for (int p = 0; p < 6; p++) {
            if (!(chip->conn4 & (1u << p))) {
                continue;
            }
            int ca = s_4op_a[p], cb = s_4op_b[p];
            handled[ca] = handled[cb] = 1;
            const opl3_ch_t *cha = &chip->ch[ca];
            const opl3_ch_t *chb = &chip->ch[cb];
            opl3_op_t *o0 = &chip->op[ca * 2];
            opl3_op_t *o1 = &chip->op[ca * 2 + 1];
            opl3_op_t *o2 = &chip->op[cb * 2];
            opl3_op_t *o3 = &chip->op[cb * 2 + 1];

            int32_t v0 = op_calc(chip, o0, cha, op_fb(o0, cha->fb), pm_delta, am_att);
            int32_t v1, v2, v3, out = 0;
            int alg = (cha->cnt << 1) | chb->cnt;
            switch (alg) {
            case 0: /* FM-FM: 0 -> 1 -> 2 -> 3 */
                v1 = op_calc(chip, o1, cha, v0, pm_delta, am_att);
                v2 = op_calc(chip, o2, cha, v1, pm_delta, am_att);
                v3 = op_calc(chip, o3, cha, v2, pm_delta, am_att);
                out = v3;
                break;
            case 1: /* AM-FM: 0 + (1 -> 2 -> 3) */
                v1 = op_calc(chip, o1, cha, 0, pm_delta, am_att);
                v2 = op_calc(chip, o2, cha, v1, pm_delta, am_att);
                v3 = op_calc(chip, o3, cha, v2, pm_delta, am_att);
                out = v0 + v3;
                break;
            case 2: /* FM-AM: (0 -> 1) + (2 -> 3) */
                v1 = op_calc(chip, o1, cha, v0, pm_delta, am_att);
                v2 = op_calc(chip, o2, cha, 0, pm_delta, am_att);
                v3 = op_calc(chip, o3, cha, v2, pm_delta, am_att);
                out = v1 + v3;
                break;
            default: /* AM-AM: 0 + (1 -> 2) + 3 */
                v1 = op_calc(chip, o1, cha, 0, pm_delta, am_att);
                v2 = op_calc(chip, o2, cha, v1, pm_delta, am_att);
                v3 = op_calc(chip, o3, cha, 0, pm_delta, am_att);
                out = v0 + v2 + v3;
                break;
            }
            if (cha->ch_l) sum_l += out;
            if (cha->ch_r) sum_r += out;
        }
    }

    for (int c = 0; c < num_ch; c++) {
        if (handled[c]) {
            continue;
        }
        const opl3_ch_t *ch = &chip->ch[c];
        opl3_op_t *m = &chip->op[c * 2];
        opl3_op_t *car = &chip->op[c * 2 + 1];
        int32_t out;
        if (chip->rhy && c >= 6 && c <= 8) {
            if (c == 6) {
                /* Bass Drum */
                int32_t vm = op_calc(chip, m, ch, op_fb(m, ch->fb), pm_delta, am_att);
                out = op_calc(chip, car, ch, ch->cnt ? 0 : vm, pm_delta, am_att) * 2;
            } else {
                /* HH/SD (ch 7) and TOM/CYM (ch 8): noise-modulated percussion */
                int32_t nmod = (int32_t)((chip->noise & 1) ? 512 : -512);
                int32_t v0 = op_calc(chip, m, ch, (c == 7) ? nmod : 0, pm_delta, am_att);
                int32_t v1 = op_calc(chip, car, ch, nmod, pm_delta, am_att);
                out = (v0 + v1) * 2;
            }
        } else {
            int32_t vm = op_calc(chip, m, ch, op_fb(m, ch->fb), pm_delta, am_att);
            if (ch->cnt) {
                out = vm + op_calc(chip, car, ch, 0, pm_delta, am_att);
            } else {
                out = op_calc(chip, car, ch, vm, pm_delta, am_att);
            }
        }
        if (!chip->new_mode || ch->ch_l) sum_l += out;
        if (!chip->new_mode || ch->ch_r) sum_r += out;
    }

    *out_l = sum_l;
    *out_r = sum_r;
}

#endif /* !ESP_PLATFORM */
