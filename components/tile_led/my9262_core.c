#include "my9262_core.h"
#include <string.h>

/* Channels per transfer for the three chips of a quarter. */
#define QUARTER_CHANNELS (MY9262_CHANNELS / 4)
static const uint8_t TA[MY9262_XFERS] = { 43,42,44,47,45,46,22,21,23,19,18,20,16,15,39,40 };
static const uint8_t TB[MY9262_XFERS] = { 41,37,36,38,34,33,35,31,32,30,28,27,29,25,24,26 };
static const uint8_t TC[MY9262_XFERS] = { 17,13,12,14,10, 9,11, 7, 8, 6, 4, 3, 5, 1, 0, 2 };

/* Revision 2: twelve swapped pixels. */
#define SWAP_PAIRS 12
static const uint8_t SWAP[2 * SWAP_PAIRS] = {
    21,22, 22,23, 23,31, 28,21, 31,39, 35,28, 36,35, 37,36, 39,47, 45,37, 46,45, 47,46
};

static uint16_t scale(uint16_t v, float f)
{
    float r = (float)v * f;
    return r <= 0 ? 0 : r >= 65535.0f ? 65535 : (uint16_t)r;
}

static float units(uint16_t v) { return (float)v / 65535.0f * MY9262_UNITS_PER_CH; }

float my9262_prepare(const my9262_cfg_t *cfg, const uint16_t rgb[MY9262_PIXELS][3], uint16_t fb[MY9262_CHANNELS])
{
    static const uint16_t cap[3] = { MY9262_CAP_R, MY9262_CAP_GB, MY9262_CAP_GB };
    float budget = cfg->total_max;
    if (!(budget >= 0)) budget = 0;                           /* also NaN */
    if (budget > MY9262_TOTAL_MAX) budget = MY9262_TOTAL_MAX;
    float total = 0;
    for (int p = 0; p < MY9262_PIXELS; p++) {
        uint16_t *q = fb + 3 * p;
        float sum = 0;
        for (int c = 0; c < 3; c++) {
            q[c] = (uint16_t)((uint32_t)rgb[p][c] * cap[c] / 65535u);
            sum += units(q[c]);
        }
        if (sum > MY9262_PIXEL_MAX) {
            float f = MY9262_PIXEL_MAX / sum;
            sum = 0;
            for (int c = 0; c < 3; c++) {
                q[c] = scale(q[c], f);
                sum += units(q[c]);
            }
        }
        total += sum;
    }
    if (total > budget) {
        float f = budget / total;
        total = 0;
        for (int i = 0; i < MY9262_CHANNELS; i++) {
            fb[i] = scale(fb[i], f);
            total += units(fb[i]);
        }
    }
    return total;
}

static uint8_t *put(uint8_t *o, uint16_t v)
{
    *o++ = (uint8_t)(v >> 8);
    *o++ = (uint8_t)v;
    return o;
}

void my9262_pack(const my9262_cfg_t *cfg, const uint16_t fb[MY9262_CHANNELS], uint8_t out[MY9262_OUT_BYTES])
{
    uint16_t f[MY9262_CHANNELS];
    memcpy(f, fb, sizeof f);
    if (cfg->rev == 2)
        for (int i = 0; i < SWAP_PAIRS; i++)
            memcpy(f + 3 * SWAP[2 * i + 1], fb + 3 * SWAP[2 * i], 3 * sizeof f[0]);
    uint8_t *o = out;
    for (int i = 0; i < MY9262_XFERS; i++) {
        for (int b = 0; b < 4; b++)
            o = put(o, f[TA[i] + QUARTER_CHANNELS * b]);
        for (int b = 3; b >= 0; b--) {
            o = put(o, f[TB[i] + QUARTER_CHANNELS * b]);
            o = put(o, f[TC[i] + QUARTER_CHANNELS * b]);
        }
    }
}
