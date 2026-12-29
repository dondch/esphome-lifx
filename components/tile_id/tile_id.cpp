#include "tile_id.h"
#include "esphome/components/esp32/gpio.h"
#include "esphome/core/hal.h"
#include "esphome/core/log.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include <cstdio>

namespace esphome {
namespace tile_id {
static const char *const TAG = "tile_id";

// Hz. Position k receives LADDER[k-1] and sends LADDER[k].
static const int LADDER[] = {150, 190, 230, 280, 340, 410, 490, 580, 710, 840, 910};
static const int LADDER_N = sizeof(LADDER) / sizeof(LADDER[0]);
static const int LADDER_TOLERANCE_HZ = 8;
static const int FIRST_HZ_MIN = 45, FIRST_HZ_MAX = 65;

// windows that must agree to take, change or lose a role
static const uint32_t WINDOW_MS = 500;
static const int WINDOWS_TO_TAKE = 2;
static const int WINDOWS_TO_CHANGE = 4;
static const int WINDOWS_TO_LOSE = 4;

static const ledc_timer_t OUT_TIMER = LEDC_TIMER_3;
static const ledc_channel_t OUT_CHANNEL = LEDC_CHANNEL_7;
static const ledc_timer_bit_t OUT_DUTY_BITS = LEDC_TIMER_10_BIT;
static const uint32_t OUT_DUTY_HALF = 512;
// periods for the read-back check
static const uint32_t CHECK_PERIODS = 5;
static const uint32_t CHECK_STEP_US = 100;

// Rising edges; closer than 0.5 ms = noise.
static const int NPER = 9;
static const int64_t MIN_PERIOD_US = 500;
static const int64_t MAX_PERIOD_US = 1000000;
static const int64_t SIGNAL_GONE_US = 200000;
static volatile uint32_t s_per[2][NPER];
static volatile uint32_t s_n[2];
static volatile int64_t s_last[2];

static int s_line[2] = {0, 1};  // interrupt argument

static void IRAM_ATTR edge_isr(int *line) {
  int i = *line;
  int64_t now = esp_timer_get_time();
  int64_t d = now - s_last[i];
  if (d < MIN_PERIOD_US)
    return;
  s_last[i] = now;
  s_per[i][s_n[i] % NPER] = d > MAX_PERIOD_US ? (uint32_t) MAX_PERIOD_US : (uint32_t) d;
  s_n[i] = s_n[i] + 1;
}

// 0 = no steady signal
static int line_hz(int i) {
  if (s_n[i] < (uint32_t) NPER || esp_timer_get_time() - s_last[i] > SIGNAL_GONE_US)
    return 0;
  uint32_t v[NPER];
  for (int k = 0; k < NPER; k++)
    v[k] = s_per[i][k];
  for (int a = 1; a < NPER; a++) {
    for (int b = a; b > 0 && v[b] < v[b - 1]; b--) {
      uint32_t t = v[b];
      v[b] = v[b - 1];
      v[b - 1] = t;
    }
  }
  // Noise only shortens periods: take the third longest of nine.
  uint32_t period = v[NPER - 3];
  return period ? (int) ((1000000u + period / 2) / period) : 0;
}

// -1 unknown, 0 power supply, k = position
static int classify(int hz) {
  if (hz >= FIRST_HZ_MIN && hz <= FIRST_HZ_MAX)
    return 0;
  for (int k = 0; k < LADDER_N; k++) {
    if (hz >= LADDER[k] - LADDER_TOLERANCE_HZ && hz <= LADDER[k] + LADDER_TOLERANCE_HZ)
      return k + 1;
  }
  return -1;
}

void TileId::setup() {
  // ESPHome's pin class: the interrupt service can be installed only once.
  for (int i = 0; i < 2; i++) {
    esp32::ESP32InternalGPIOPin pin;
    pin.set_pin((gpio_num_t) this->pin_[i]);
    pin.set_flags(gpio::FLAG_INPUT | gpio::FLAG_PULLUP);
    pin.setup();
    pin.attach_interrupt(edge_isr, &s_line[i], gpio::INTERRUPT_RISING_EDGE);
  }
  this->last_ms_ = millis();
}

void TileId::dump_config() {
  ESP_LOGCONFIG(TAG, "Tile ID lines: GPIO%d and GPIO%d", this->pin_[0], this->pin_[1]);
}

bool TileId::start_(int pin, int hz) {
  this->stop_();
  ledc_timer_config_t tm = {};
  tm.speed_mode = LEDC_LOW_SPEED_MODE;
  tm.duty_resolution = OUT_DUTY_BITS;
  tm.timer_num = OUT_TIMER;
  tm.freq_hz = (uint32_t) hz;
  tm.clk_cfg = LEDC_AUTO_CLK;
  ledc_channel_config_t ch = {};
  ch.gpio_num = pin;
  ch.speed_mode = LEDC_LOW_SPEED_MODE;
  ch.channel = OUT_CHANNEL;
  ch.timer_sel = OUT_TIMER;
  ch.duty = OUT_DUTY_HALF;
  ch.hpoint = 0;
  this->out_pin_ = pin;
  if (ledc_timer_config(&tm) != ESP_OK || ledc_channel_config(&ch) != ESP_OK) {
    ESP_LOGE(TAG, "could not start the ID signal");
    this->stop_();
    return false;
  }
  // not gpio_set_direction(): it would drop the LEDC signal
  gpio_input_enable((gpio_num_t) pin);
  // the line must go both high and low
  int highs = 0, lows = 0;
  const uint32_t check_us = CHECK_PERIODS * 1000000u / (uint32_t) hz;
  const uint32_t t0 = micros();
  while (micros() - t0 < check_us) {
    if (gpio_get_level((gpio_num_t) pin)) {
      highs++;
    } else {
      lows++;
    }
    delayMicroseconds(CHECK_STEP_US);
  }
  if (highs == 0 || lows == 0) {
    this->stop_();
    ESP_LOGE(TAG, "ID signal not toggling on GPIO%d (high %d, low %d): switched off again", pin, highs, lows);
    return false;
  }
  this->out_hz_ = hz;
  ESP_LOGD(TAG, "sending %d Hz on GPIO%d", hz, pin);
  return true;
}

// Back to input with pull-up.
void TileId::stop_() {
  if (this->out_pin_ < 0)
    return;
  ledc_stop(LEDC_LOW_SPEED_MODE, OUT_CHANNEL, 1);
  gpio_set_direction((gpio_num_t) this->out_pin_, GPIO_MODE_INPUT);
  gpio_set_pull_mode((gpio_num_t) this->out_pin_, GPIO_PULLUP_ONLY);
  this->out_pin_ = -1;
  this->out_hz_ = 0;
}

void TileId::publish_() {
  char t[96];
  if (this->role_ == ROLE_MASTER) {
    snprintf(t, sizeof(t), "master: %d Hz in on GPIO%d, %d Hz out on GPIO%d", this->in_hz_, this->in_pin_,
             this->out_hz_, this->out_pin_);
  } else if (this->role_ == ROLE_FOLLOWER) {
    snprintf(t, sizeof(t), "follower %d: %d Hz in on GPIO%d, %d Hz out on GPIO%d", this->position_, this->in_hz_,
             this->in_pin_, this->out_hz_, this->out_pin_);
  } else {
    snprintf(t, sizeof(t), "no role: GPIO%d %d Hz, GPIO%d %d Hz", this->pin_[0], this->hz_[0], this->pin_[1],
             this->hz_[1]);
  }
  ESP_LOGI(TAG, "%s", t);
  if (this->status_ != nullptr)
    this->status_->publish_state(t);
}

void TileId::loop() {
  uint32_t now = millis();
  if (now - this->last_ms_ < WINDOW_MS)
    return;
  this->last_ms_ = now;
  for (int i = 0; i < 2; i++) {
    this->hz_[i] = line_hz(i);
    if (this->hz_[i] == 0)
      s_n[i] = 0;
  }
  // ignore the own output
  int line = -1, cls = -1;
  for (int i = 0; i < 2; i++) {
    if (this->pin_[i] == this->out_pin_)
      continue;
    int c = classify(this->hz_[i]);
    if (c >= 0) {
      line = i;
      cls = c;
      break;
    }
  }
  bool same = this->role_ != ROLE_NONE && line >= 0 && this->pin_[line] == this->in_pin_ &&
              cls == (this->role_ == ROLE_MASTER ? 0 : this->position_);
  if (same) {
    this->lost_ = 0;
    this->cand_n_ = 0;
    return;
  }
  if (line < 0) {
    // Keep the role while any signal is left.
    this->cand_n_ = 0;
    bool silent = true;
    for (int i = 0; i < 2; i++) {
      if (this->pin_[i] == this->in_pin_ && this->hz_[i] != 0)
        silent = false;
    }
    if (!silent) {
      this->lost_ = 0;
      return;
    }
    if (this->role_ != ROLE_NONE && ++this->lost_ >= WINDOWS_TO_LOSE) {
      this->stop_();
      this->role_ = ROLE_NONE;
      this->in_pin_ = -1;
      this->position_ = 0;
      this->publish_();
    }
    return;
  }
  if (cls == this->cand_ && line == this->cand_line_) {
    this->cand_n_++;
  } else {
    this->cand_ = cls;
    this->cand_line_ = line;
    this->cand_n_ = 1;
  }
  if (this->cand_n_ < (this->role_ == ROLE_NONE ? WINDOWS_TO_TAKE : WINDOWS_TO_CHANGE))
    return;
  this->cand_n_ = 0;
  this->lost_ = 0;
  this->in_pin_ = this->pin_[line];
  this->in_hz_ = this->hz_[line];
  int out = this->pin_[line ^ 1];
  bool sending = true;
  if (cls == 0) {
    this->role_ = ROLE_MASTER;
    this->position_ = 0;
    sending = this->start_(out, LADDER[0]);
  } else {
    this->role_ = ROLE_FOLLOWER;
    this->position_ = cls;
    if (cls < LADDER_N) {
      sending = this->start_(out, LADDER[cls]);
    } else {
      this->stop_();  // end of the ladder
    }
  }
  if (!sending)
    ESP_LOGE(TAG, "no ID signal for the next tile on GPIO%d: the tiles behind this one will not find their place", out);
  this->publish_();
}

}
}
