/* Brightness curve and white mix. */
#pragma once
#include <stdint.h>

#define TILE_GAMMA      2.5f
#define TILE_CURVE_BASE 0.15f

typedef struct {
    float white[3];      /* largest = 1 */
} tile_colour_cfg_t;

void tile_white_for_kelvin(int kelvin, float white[3]);

/* Linear 0..1 to 0..65535. min(r,g,b) uses the white mix, the rest stays pure. */
void tile_colour_pixel(const tile_colour_cfg_t *cfg, float r, float g, float b, uint16_t out[3]);
