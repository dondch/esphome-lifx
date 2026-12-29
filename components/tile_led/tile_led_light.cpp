#include "tile_led_light.h"
#include "esphome/core/hal.h"
#include "esphome/core/log.h"
#include <algorithm>
#include <cmath>
#include <cstring>

extern "C" {
#include "tile_led.h"
#include "tile_colour.h"
}

namespace esphome {
namespace tile_led {
static const char *const TAG = "tile_led";

static const uint32_t ROTATION_PREF_KEY = 0x7107A7E1u;
static const int TESTED_REVISION = 2;
static const uint32_t TAP_PULSE_MS = 250;
static const uint32_t POLL_MS = 500;
static const uint8_t STABLE_POLLS = 2;                  // polls before a new reading counts
// m/s2; about 20 degrees off flat
static const float MIN_PULL = 3.5f;
static const float AXIS_LEAD = 1.6f;

void TileLedLight::setup() {
  this->internal_accessor_.set_buffer(this->buf_, TILE_PIXELS * this->tiles_);
  if (this->chain_ != nullptr) {
    this->chain_->set_sink(
        [this](const uint8_t *rgb) {
          memcpy(this->held_, rgb, sizeof(this->held_));
          this->driven_ = true;
        },
        [this]() { this->show_rgb_(this->held_); },
        [this]() {
          this->driven_ = false;
          this->schedule_show();
        });
    this->chain_->set_tap_pulse([this]() { this->pulse_(255, 0, 0, TAP_PULSE_MS); });
  }
  this->accessor_ = &this->internal_accessor_;
  this->pref_ = global_preferences->make_preference<uint8_t[MAX_TILES]>(ROTATION_PREF_KEY);
  uint8_t saved[MAX_TILES];
  if (this->pref_.load(&saved)) {
    for (int t = 0; t < MAX_TILES; t++)
      this->rot_set_[t] = saved[t] <= MAX_SETTING ? saved[t] : 0;
  }
  for (int t = 0; t < MAX_TILES; t++) {
    if (this->rot_sel_[t] != nullptr)
      this->rot_sel_[t]->publish_state((size_t) this->rot_set_[t]);
  }
  esp_err_t e = tile_led_init(this->budget_);
  this->ready_ = e == ESP_OK;
  if (!this->ready_) {
    ESP_LOGE(TAG, "LED chain init failed: 0x%x", (unsigned) e);
    this->mark_failed();
  }
}

void TileLedLight::dump_config() {
  static_assert(MAX_BUDGET == MY9262_TOTAL_MAX, "the panel limit differs from the driver's");
  const tile_led_info_t *i = tile_led_info();
  ESP_LOGCONFIG(TAG,
                "Tile LED panel: %d pixels, hardware revision %d, chain read-back %s, power budget %.0f of %.0f, "
                "white %d K",
                TILE_PIXELS, i->rev, i->selftest_ok ? "ok" : "FAILED", this->budget_, MAX_BUDGET, this->kelvin_);
  if (i->rev != TESTED_REVISION)
    ESP_LOGW(TAG, "hardware revision %d has not been tested with this firmware", i->rev);
}

void TileLedLight::on_shutdown() {
  if (this->ready_)
    tile_led_shutdown();
}

void TileLedLight::show_rgb_(const uint8_t *rgb) {
  if (this->pulse_until_ != 0)
    return;  // loop() restores the picture
  this->show_raw_(rgb);
}

void TileLedLight::pulse_(uint8_t r, uint8_t g, uint8_t b, uint32_t ms) {
  if (!this->ready_)
    return;
  uint8_t px[TILE_PIXELS * 3];
  for (int i = 0; i < TILE_PIXELS; i++) {
    px[3 * i] = r;
    px[3 * i + 1] = g;
    px[3 * i + 2] = b;
  }
  this->show_raw_(px);
  this->pulse_until_ = millis() + ms;
  if (this->pulse_until_ == 0)
    this->pulse_until_ = 1;  // 0 = no pulse
}

// needs gamma_correct: 1
void TileLedLight::show_raw_(const uint8_t *rgb) {
  static_assert(TILE_PIXELS == MY9262_PIXELS, "the light and the driver disagree about the panel");
  static uint16_t wide[MY9262_PIXELS][3];
  tile_colour_cfg_t cc;
  tile_white_for_kelvin(this->kelvin_, cc.white);
  for (int i = 0; i < TILE_PIXELS; i++)
    tile_colour_pixel(&cc, rgb[3 * i] / 255.0f, rgb[3 * i + 1] / 255.0f, rgb[3 * i + 2] / 255.0f, wide[i]);
  if (tile_led_show(wide) != ESP_OK)
    this->status_set_warning();
}

void TileLedLight::turn_tile_(const uint8_t *src, uint8_t *out, uint8_t up) {
  if ((up & 3) == 0) {
    memcpy(out, src, TILE_PIXELS * 3);
    return;
  }
  const int last = SIDE - 1;
  for (int r = 0; r < SIDE; r++) {
    for (int c = 0; c < SIDE; c++) {
      int sr = up == 1 ? c : up == 2 ? last - r : last - c;
      int sc = up == 1 ? last - r : up == 2 ? last - c : r;
      memcpy(out + 3 * (SIDE * r + c), src + 3 * (SIDE * sr + sc), 3);
    }
  }
}

std::unique_ptr<light::LightTransformer> TileLedLight::create_default_transition() {
  if (this->still_)
    this->set_effect_active(false);
  return make_unique<Fade>(*this);
}

void TileLedLight::Fade::start() {
  static_cast<TileLedLight &>(this->light_).fade_ms_ = this->length_;
  light::AddressableLightTransformer::start();
}

void TileLedLight::show_numbers(uint32_t ms) {
  this->numbers_ = true;
  this->numbers_until_ = millis() + ms;
  this->schedule_show();
}

// The same pictures are in tile_layout/page.html.
void TileLedLight::draw_number_(int t, uint8_t *out) {
  // one byte per row; shapes close together blur
  static const uint8_t ROWS[MAX_TILES][SIDE] = {{0x00, 0x00, 0x00, 0x18, 0x18, 0x00, 0x00, 0x00},
                                                {0x00, 0x00, 0x00, 0xC3, 0xC3, 0x00, 0x00, 0x00},
                                                {0x18, 0x18, 0x00, 0x00, 0x00, 0x00, 0xC3, 0xC3},
                                                {0xC3, 0xC3, 0x00, 0x00, 0x00, 0x00, 0xC3, 0xC3},
                                                {0xC3, 0xC3, 0x00, 0x18, 0x18, 0x00, 0xC3, 0xC3}};
  static const uint8_t COLOUR[MAX_TILES][3] = {{150, 150, 150}, {0, 170, 0}, {170, 0, 150}, {170, 125, 0}, {0, 125, 190}};
  for (int i = 0; i < TILE_PIXELS; i++) {
    bool on = ROWS[t][i / SIDE] & (0x80 >> (i % SIDE));
    for (int k = 0; k < 3; k++)
      out[3 * i + k] = on ? COLOUR[t][k] : 0;
  }
}

void TileLedLight::set_rotation(int t, uint8_t setting) {
  if (t < 0 || t >= MAX_TILES || setting > MAX_SETTING)
    return;
  this->rot_set_[t] = setting;
  this->pref_.save(&this->rot_set_);
  this->publish_rotation_();
  this->schedule_show();
}

void TileLedLight::publish_rotation_() {
  std::string text;
  char one[40];
  for (int t = 0; t < this->tiles_; t++) {
    const char *how = this->rot_set_[t] ? "fixed" : this->auto_known_[t] ? "auto" : "auto, no reading";
    snprintf(one, sizeof(one), "%s%d: %d (%s)", t ? ", " : "", t, 90 * this->turn_(t), how);
    text += one;
  }
  ESP_LOGI(TAG, "tile rotation: %s", text.c_str());
  if (this->rot_status_ != nullptr)
    this->rot_status_->publish_state(text);
}

void TileLedLight::loop() {
  uint32_t now = millis();
  if (this->pulse_until_ != 0 && (int32_t) (now - this->pulse_until_) >= 0) {
    this->pulse_until_ = 0;
    if (this->driven_) {
      this->show_raw_(this->held_);
    } else {
      this->schedule_show();
    }
  }
  if (this->numbers_ && (int32_t) (now - this->numbers_until_) >= 0) {
    this->numbers_ = false;
    this->schedule_show();
  }
  // earlier pictures did not reach the followers
  bool master = this->chain_ != nullptr && this->chain_->is_master();
  if (master != this->was_master_) {
    this->was_master_ = master;
    if (master)
      this->schedule_show();
  }
  if (now - this->last_poll_ < POLL_MS)
    return;
  bool first = this->last_poll_ == 0;
  this->last_poll_ = now ? now : 1;
  bool changed = first;
  if (this->ax_ != nullptr && this->ay_ != nullptr) {
    float x = this->ax_->get_raw_state(), y = this->ay_->get_raw_state();
    uint8_t up = NO_READING;
    if (!std::isnan(x) && !std::isnan(y)) {
      float a[4] = {x, -x, y, -y};  // +x, -x, +y, -y
      float u = a[this->up_axis_], w = a[this->cw_axis_];
      float big = std::max(std::fabs(u), std::fabs(w)), small = std::min(std::fabs(u), std::fabs(w));
      if (big > MIN_PULL && big > AXIS_LEAD * small)
        up = std::fabs(u) >= std::fabs(w) ? (u > 0 ? 0 : 2) : (w > 0 ? 1 : 3);
    }
    if (up != this->cand_) {
      this->cand_ = up;
      this->cand_n_ = 0;
    } else if (this->cand_n_ < 255) {
      this->cand_n_++;
    }
    if (up != NO_READING && this->cand_n_ == STABLE_POLLS && (!this->auto_known_[0] || this->auto_up_[0] != up)) {
      this->auto_up_[0] = up;
      this->auto_known_[0] = true;
      changed = true;
    }
    if (this->chain_ != nullptr) {
      uint8_t last_known = this->auto_known_[0] ? this->auto_up_[0] : NO_READING;
      this->chain_->set_my_up(this->cand_n_ >= STABLE_POLLS ? up : last_known);
    }
  }
  if (this->chain_ != nullptr && this->chain_->is_master()) {
    for (int t = 1; t < this->tiles_; t++) {
      uint8_t up = this->chain_->tile_up(t);
      if (up <= 3 && (!this->auto_known_[t] || this->auto_up_[t] != up)) {
        this->auto_up_[t] = up;
        this->auto_known_[t] = true;
        changed = true;
      }
    }
  }
  if (changed) {
    this->publish_rotation_();
    this->schedule_show();
  }
}

void TileLedLight::write_state(light::LightState *state) {
  if (!this->ready_)
    return;
  this->mark_shown_();
  if (this->driven_)
    return;  // the master drives this panel
  uint8_t number[TILE_PIXELS * 3], turned[TILE_PIXELS * 3];
  auto picture = [&](int t) -> const uint8_t * {
    if (!this->numbers_)
      return this->internal_accessor_.color_data + 3 * TILE_PIXELS * t;
    draw_number_(t, number);
    return number;
  };
  if (this->chain_ != nullptr && this->chain_->is_master()) {
    // followers first, then sync
    for (int t = 1; t < this->tiles_; t++) {
      turn_tile_(picture(t), turned, this->turn_(t));
      this->chain_->send_pixels(t, turned);
    }
    this->chain_->sync();
  }
  turn_tile_(picture(0), turned, this->turn_(0));
  this->show_rgb_(turned);
}

}
}
