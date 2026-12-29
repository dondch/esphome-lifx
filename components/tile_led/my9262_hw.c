#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "driver/spi_master.h"
#include "driver/ledc.h"
#include "driver/gpio.h"
#include "esp_flash.h"
#include "esp_random.h"
#include "tile_led.h"

#define PIN_MOSI 19
#define PIN_MISO 22
#define PIN_CLK  23
#define PIN_LAT  5
#define PIN_GCK  18
#define PIN_EN_REV1 21
#define PIN_EN_REV2 2
#define SPI_HZ   2000000
#define GCK_HZ   12000000
#define GCK_MODE    LEDC_HIGH_SPEED_MODE
#define GCK_TIMER   LEDC_TIMER_1
#define GCK_CHANNEL LEDC_CHANNEL_5

/* Factory data page, marked "WFIL". */
#define OEM_PAGE        0x1F8000
#define OEM_MARK_AT     0x14
#define OEM_VERSION_AT  0x41
#define OEM_VERSION_LEN 8

/* LAT clocks at the end of a transfer select the function. */
#define LATCH_DATA   0     /* LAT pulse after the transfer */
#define LATCH_GLOBAL 2
#define LATCH_CONFIG 10
#define LATCH_RESET  12    /* PWM counter */

static spi_device_handle_t s_dev;
static SemaphoreHandle_t s_mux;
static my9262_cfg_t s_cfg;
static tile_led_info_t s_info;
static int s_pin_en = -1, s_up, s_hw, s_bus;
static uint16_t s_fb[MY9262_CHANNELS];
static uint8_t s_out[MY9262_OUT_BYTES];

const tile_led_info_t *tile_led_info(void) { return &s_info; }

/* 0 = unknown */
static int read_rev(void)
{
    uint8_t b[OEM_VERSION_AT + OEM_VERSION_LEN];
    if (esp_flash_read(NULL, b, OEM_PAGE, sizeof b) != ESP_OK || memcmp(b + OEM_MARK_AT, "WFIL", 4)) return 0;
    int v = 0;
    for (size_t i = OEM_VERSION_AT; i < sizeof b && b[i] >= '0' && b[i] <= '9'; i++) v = v * 10 + (b[i] - '0');
    return v == 5 || v == 6 ? 1 : v >= 7 ? 2 : 0;
}

static esp_err_t xfer(const uint8_t *tx, uint8_t *rx, int bits)
{
    spi_transaction_t t = { .length = bits, .tx_buffer = tx, .rx_buffer = rx };
    return spi_device_polling_transmit(s_dev, &t);
}

static void lat(int v) { gpio_set_level(PIN_LAT, v); }

static esp_err_t send_latched(const uint8_t *buf, int nbits, int cmd)
{
    esp_err_t e;
    if (cmd == 0) {
        e = xfer(buf, NULL, nbits);
        if (e != ESP_OK) return e;
        lat(1);
        lat(0);
        return e;
    }
    uint8_t tail[4] = { 0 };
    int head = nbits - cmd;                      /* LAT low */
    for (int i = 0; i < cmd; i++) {
        int bit = head + i;
        if (buf[bit / 8] & (0x80 >> (bit % 8))) tail[i / 8] |= 0x80 >> (i % 8);
    }
    e = xfer(buf, NULL, head);
    if (e != ESP_OK) return e;                   /* no stray latch */
    lat(1);
    e = xfer(tail, NULL, cmd);
    lat(0);
    return e;
}

static esp_err_t send_frame(void)
{
    esp_err_t e = ESP_OK;
    for (int i = 0; i < MY9262_XFERS - 1 && e == ESP_OK; i++)
        e = send_latched(s_out + i * MY9262_XFER_BYTES, MY9262_XFER_BYTES * 8, LATCH_DATA);
    if (e == ESP_OK) {
        uint8_t last[MY9262_XFER_BYTES];
        memcpy(last, s_out + (MY9262_XFERS - 1) * MY9262_XFER_BYTES, sizeof last);
        last[sizeof last - 1] &= 0xFC;
        e = send_latched(last, sizeof last * 8, LATCH_GLOBAL);
    }
    return e;
}

/* Read-back test; nothing is latched. */
static esp_err_t selftest_locked(void)
{
    uint8_t sent[MY9262_XFER_BYTES], got[MY9262_XFER_BYTES] = { 0 }, zero[MY9262_XFER_BYTES] = { 0 };
    esp_fill_random(sent, sizeof sent);
    s_info.selftest_ok = 0;
    esp_err_t e = xfer(sent, NULL, sizeof sent * 8);
    if (e == ESP_OK) e = xfer(zero, got, sizeof zero * 8);
    if (e == ESP_OK) s_info.selftest_ok = !memcmp(sent, got, sizeof sent);
    return e;
}

/* sends nothing */
static esp_err_t hw_setup(void)
{
    if (s_hw) return ESP_OK;
    s_cfg.rev = s_info.rev = read_rev();
    if (s_cfg.rev == 1) s_pin_en = PIN_EN_REV1;
    else if (s_cfg.rev == 2) s_pin_en = PIN_EN_REV2;
    else return ESP_ERR_NOT_SUPPORTED;
    if (!s_mux) s_mux = xSemaphoreCreateMutex();
    if (!s_mux) return ESP_ERR_NO_MEM;

    spi_bus_config_t bus = {
        .mosi_io_num = PIN_MOSI, .miso_io_num = PIN_MISO, .sclk_io_num = PIN_CLK,
        .quadwp_io_num = -1, .quadhd_io_num = -1,
    };
    spi_device_interface_config_t dev = {
        .mode = 0, .clock_speed_hz = SPI_HZ, .spics_io_num = -1, .queue_size = 1,
    };
    esp_err_t e = ESP_OK;
    if (!s_bus) {
        e = spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_DISABLED);
        s_bus = e == ESP_OK;
    }
    if (e == ESP_OK && !s_dev) e = spi_bus_add_device(SPI2_HOST, &dev, &s_dev);
    if (e != ESP_OK) return e;

    ledc_timer_config_t tm = {
        .speed_mode = GCK_MODE, .duty_resolution = LEDC_TIMER_1_BIT, .timer_num = GCK_TIMER,
        .freq_hz = GCK_HZ, .clk_cfg = LEDC_USE_APB_CLK,
    };
    ledc_channel_config_t ch = {
        .gpio_num = PIN_GCK, .speed_mode = GCK_MODE, .channel = GCK_CHANNEL, .timer_sel = GCK_TIMER,
        .duty = 0, .hpoint = 0,
    };
    e = ledc_timer_config(&tm);
    if (e == ESP_OK) e = ledc_channel_config(&ch);
    if (e != ESP_OK) return e;

    gpio_config_t io = { .pin_bit_mask = 1ULL << PIN_LAT, .mode = GPIO_MODE_OUTPUT };
    gpio_set_level(PIN_LAT, 0);
    gpio_config(&io);
    gpio_set_level(PIN_LAT, 0);
    s_hw = 1;
    return ESP_OK;
}

esp_err_t tile_led_init(float budget)
{
    if (s_up) return ESP_ERR_INVALID_STATE;
    s_cfg.total_max = budget;
    esp_err_t e = hw_setup();
    if (e != ESP_OK) return e;
    gpio_config_t io = { .pin_bit_mask = 1ULL << s_pin_en, .mode = GPIO_MODE_OUTPUT };
    gpio_set_level(s_pin_en, 0);
    gpio_config(&io);
    gpio_set_level(s_pin_en, 0);
    vTaskDelay(pdMS_TO_TICKS(10));

    xSemaphoreTake(s_mux, portMAX_DELAY);
    uint8_t cfgw[MY9262_XFER_BYTES];
    for (int i = 0; i < MY9262_CHIPS; i++) {
        cfgw[2 * i] = MY9262_CONFIG_WORD >> 8;
        cfgw[2 * i + 1] = MY9262_CONFIG_WORD & 0xff;
    }
    e = send_latched(cfgw, sizeof cfgw * 8, LATCH_CONFIG);
    if (e == ESP_OK) e = selftest_locked();
    uint8_t z[4] = { 0 };
    if (e == ESP_OK) e = send_latched(z, 16, LATCH_RESET);
    memset(s_fb, 0, sizeof s_fb);
    my9262_pack(&s_cfg, s_fb, s_out);
    if (e == ESP_OK) e = send_frame();
    xSemaphoreGive(s_mux);
    if (e != ESP_OK) return e;
    e = ledc_set_duty(GCK_MODE, GCK_CHANNEL, 1);
    if (e == ESP_OK) e = ledc_update_duty(GCK_MODE, GCK_CHANNEL);
    s_up = e == ESP_OK;
    return e;
}

esp_err_t tile_led_show(const uint16_t rgb[MY9262_PIXELS][3])
{
    if (!s_up) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(s_mux, portMAX_DELAY);
    esp_err_t e = ESP_ERR_INVALID_STATE;
    if (s_up) {                                   /* shutdown may have run */
        my9262_prepare(&s_cfg, rgb, s_fb);
        my9262_pack(&s_cfg, s_fb, s_out);
        e = send_frame();
    }
    xSemaphoreGive(s_mux);
    return e;
}

esp_err_t tile_led_shutdown(void)
{
    if (!s_up) return ESP_ERR_INVALID_STATE;
    static const uint16_t black[MY9262_PIXELS][3];
    xSemaphoreTake(s_mux, portMAX_DELAY);
    my9262_prepare(&s_cfg, black, s_fb);
    my9262_pack(&s_cfg, s_fb, s_out);
    esp_err_t e = send_frame();
    gpio_set_level(s_pin_en, 1);
    ledc_set_duty(GCK_MODE, GCK_CHANNEL, 0);
    ledc_update_duty(GCK_MODE, GCK_CHANNEL);
    s_up = 0;
    xSemaphoreGive(s_mux);
    return e;
}
