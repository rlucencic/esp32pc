#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "pc.h"
#include "sdkconfig.h"

/* The machine, kept in NVS (namespace "pc") */
typedef struct {
    uint8_t machine;        /* MACHINE_XT, MACHINE_AT */
    uint8_t cpu;            /* x86_model_t */
    uint16_t khz;           /* its clock: 4772, 6000, 8000, 12000 */
    uint8_t fpu;            /* 1: the coprocessor beside it (the 8087, the 287) */
    uint8_t video;          /* pc_video_t: CGA, Hercules, EGA, VGA; VIDEO_V7 the Tab5's AT's */
    uint16_t ram_kb;        /* conventional: 256, 512, 640 */
    uint16_t ext_kb;        /* extended (the 286): 0, 1024, ... */
} settings_t;

enum { MACHINE_XT, MACHINE_AT };

/* The Video Seven VGA (pc_config_t.svga, a VGA beside it): the Tab5's AT only
 * (its 1 MB and three picture copies: 4 MB of PSRAM; 800 x 600 x 16 for
 * Windows 3.1's SUPERVGA.DRV), as the ibmpc component compiles it (video.h)
 */
#define VIDEO_V7        4
#if CONFIG_IDF_TARGET_ESP32P4
#define HAS_V7          1
#else
#define HAS_V7          0
#endif

extern settings_t settings;

/* The processors each machine offers, and the memory each processor */
typedef struct {
    uint8_t cpu;
    uint16_t khz;
    const char *name;       /* the setup screen's button */
} processor_t;

typedef struct {
    uint16_t ram_kb, ext_kb;
    const char *name;
} memory_t;

const processor_t *settings_processors(int machine, int *count);
const memory_t *settings_memories(int cpu, int *count);

/* The machine's defaults (choosing a machine on the setup screen) */
void settings_defaults(int machine);

void settings_load(void);
void settings_save(void);
