/* MY9262 limits and bit layout. */
#pragma once
#include <stdint.h>

#define MY9262_PIXELS      64
#define MY9262_CHANNELS    192           /* pixel * 3 + colour */
#define MY9262_CHIPS       12
#define MY9262_XFERS       16
#define MY9262_XFER_BYTES  (MY9262_CHIPS * 2)
#define MY9262_OUT_BYTES   (MY9262_XFERS * MY9262_XFER_BYTES)
#define MY9262_CONFIG_WORD 0x0AB0

/* Panel limits, enforced on every frame. */
#define MY9262_CAP_R        43253
#define MY9262_CAP_GB       28546
#define MY9262_UNITS_PER_CH 30.0f        /* one channel at 65535 */
#define MY9262_PIXEL_MAX    30.0f        /* per pixel */
#define MY9262_TOTAL_MAX    1150.0f      /* per panel */

typedef struct {
    int   rev;            /* 1 or 2 */
    float total_max;
} my9262_cfg_t;

/* rgb: 64 pixels, row by row. Applies all limits; returns the power units used. */
float my9262_prepare(const my9262_cfg_t *cfg, const uint16_t rgb[MY9262_PIXELS][3], uint16_t fb[MY9262_CHANNELS]);

/* One frame: 16 transfers of 24 bytes. */
void my9262_pack(const my9262_cfg_t *cfg, const uint16_t fb[MY9262_CHANNELS], uint8_t out[MY9262_OUT_BYTES]);
