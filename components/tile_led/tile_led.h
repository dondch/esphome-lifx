/* LED panel driver. The limits of my9262_core.h always apply. */
#pragma once
#include <stdint.h>
#include "esp_err.h"
#include "my9262_core.h"

typedef struct {
    int rev;                     /* 0 = unknown */
    int selftest_ok;             /* 1 = passed */
} tile_led_info_t;

/* budget: power units, clamped to MY9262_TOTAL_MAX */
esp_err_t tile_led_init(float budget);
/* 64 pixels, row by row */
esp_err_t tile_led_show(const uint16_t rgb[MY9262_PIXELS][3]);
/* Panel off, for a restart. */
esp_err_t tile_led_shutdown(void);
const tile_led_info_t *tile_led_info(void);
