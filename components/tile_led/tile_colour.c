#include "tile_colour.h"
#include <math.h>

/* R:G:B per colour temperature */
static const struct { int k; float w[3]; } WHITE[] = {
    { 2500, { 1.0f,    0.5650f, 0.0265f } },
    { 3000, { 1.0f,    0.7271f, 0.0645f } },
    { 3500, { 1.0f,    0.9990f, 0.1497f } },
    { 4500, { 0.7102f, 1.0f,    0.2810f } },
    { 6500, { 0.5122f, 1.0f,    0.4357f } },
    { 9000, { 0.4262f, 1.0f,    0.5455f } },
};
#define NW ((int)(sizeof WHITE / sizeof WHITE[0]))

static void copy_white(const float from[3], float white[3])
{
    for (int c = 0; c < 3; c++) white[c] = from[c];
}

void tile_white_for_kelvin(int kelvin, float white[3])
{
    if (kelvin <= WHITE[0].k) {
        copy_white(WHITE[0].w, white);
        return;
    }
    if (kelvin >= WHITE[NW - 1].k) {
        copy_white(WHITE[NW - 1].w, white);
        return;
    }
    int i = 0;
    while (kelvin > WHITE[i + 1].k) i++;
    float t = (float)(kelvin - WHITE[i].k) / (float)(WHITE[i + 1].k - WHITE[i].k);
    for (int c = 0; c < 3; c++) white[c] = WHITE[i].w[c] + t * (WHITE[i + 1].w[c] - WHITE[i].w[c]);
}

/* scaled to 0..1 */
static float curve(float v)
{
    float f = powf(TILE_CURVE_BASE + (1.0f - TILE_CURVE_BASE) * v, TILE_GAMMA);
    float f0 = powf(TILE_CURVE_BASE, TILE_GAMMA);
    return (f - f0) / (1.0f - f0);
}

void tile_colour_pixel(const tile_colour_cfg_t *cfg, float r, float g, float b, uint16_t out[3])
{
    float in[3] = { r, g, b }, o[3], v = 0, w = 1, m = 0;
    for (int c = 0; c < 3; c++) {
        if (!(in[c] > 0)) in[c] = 0;                      /* also NaN */
        if (in[c] > 1) in[c] = 1;
        if (in[c] > v) v = in[c];
        if (in[c] < w) w = in[c];
    }
    out[0] = out[1] = out[2] = 0;
    if (v <= 0) return;
    for (int c = 0; c < 3; c++) {
        o[c] = (in[c] - w) + w * cfg->white[c];
        if (o[c] > m) m = o[c];
    }
    if (m <= 0) return;
    float s = curve(v) / m;
    for (int c = 0; c < 3; c++) {
        float x = o[c] * s * 65535.0f;
        out[c] = x <= 0 ? 0 : x >= 65535.0f ? 65535 : (uint16_t)(x + 0.5f);
    }
}
