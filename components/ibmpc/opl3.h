/*
 * Yamaha YMF262 (OPL3) stereo FM synthesizer (portable C99, MIT)
 *
 * Supports both OPL2 compatibility mode (NEW=0) and full OPL3 mode (NEW=1):
 *   - 18 channels (36 operators) across bank 0 (0x000-0x0FF) and bank 1 (0x100-0x1FF)
 *   - 6 configurable 4-operator channel pairs (reg 0x104 bits 0-5, 4 algorithms)
 *   - All 8 OPL3 waveforms (0-7; masked to 0-3 in OPL2 mode)
 *   - Stereo L/R output routing per channel (reg 0xC0 bits 4-5)
 *   - Rhythm/percussion mode (reg 0xBD bit 5: BD, SD, TOM, CYM, HH)
 *   - Hardware-rate synthesis at 49,716 Hz (14,318,180 / 288)
 */
#ifndef PC_OPL3_H
#define PC_OPL3_H

#include <stdint.h>
#include <stdbool.h>

typedef struct opl3_s opl3_t;

opl3_t *opl3_new(void);
void opl3_delete(opl3_t *chip);
void opl3_reset(opl3_t *chip);
void opl3_write(opl3_t *chip, uint16_t reg, uint8_t val);
/* Generate one stereo sample pair at native 49,716 Hz */
void opl3_calc(opl3_t *chip, int32_t *out_l, int32_t *out_r);

#endif
