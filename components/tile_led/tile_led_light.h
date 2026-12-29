#pragma once
#include "esphome/components/light/addressable_light.h"
#include "esphome/components/light/channel_colors.h"
#include "esphome/components/select/select.h"
#include "esphome/components/sensor/sensor.h"
#include "esphome/components/text_sensor/text_sensor.h"
#include "esphome/components/tile_chain/tile_chain.h"
#include "esphome/core/component.h"
#include "esphome/core/helpers.h"
#include "esphome/core/preferences.h"

namespace esphome {
namespace tile_led {
// 64 pixels per tile, row by row, in chain order. A master sends the followers their part;
// a driven follower shows the master's picture.
class TileLedLight final : public light::AddressableLight {
 public:
  void setup() override;
  void loop() override;
  void dump_config() override;
  void on_shutdown() override;
  float get_setup_priority() const override { return setup_priority::HARDWARE; }

  void write_state(light::LightState *state) override;
  int32_t size() const override { return TILE_PIXELS * this->tiles_; }
  light::LightTraits get_traits() override { return this->internal_accessor_.channel_colors.traits(); }
  void clear_effect_data() override { this->internal_accessor_.clear_effect_data(TILE_PIXELS * this->tiles_); }

  void set_power_budget(float budget) { this->budget_ = budget; }
  void set_white_temperature(int kelvin) { this->kelvin_ = kelvin; }
  void set_tiles(int n) { this->tiles_ = n; }
  int tiles() const { return this->tiles_; }
  bool driven() const { return this->driven_; }
  void set_chain(tile_chain::TileChain *c) { this->chain_ = c; }
  void set_accel(sensor::Sensor *x, sensor::Sensor *y, int up_axis, int cw_axis) {
    this->ax_ = x;
    this->ay_ = y;
    this->up_axis_ = up_axis;
    this->cw_axis_ = cw_axis;
  }
  void set_rotation_select(int t, select::Select *s) { this->rot_sel_[t] = s; }
  void set_rotation_status(text_sensor::TextSensor *s) { this->rot_status_ = s; }
  // 0 = Auto, 1..4 = 0 / 90 / 180 / 270 clockwise
  void set_rotation(int t, uint8_t setting);
  // A still effect: a flash or fade may take over the pixels, and the effect takes them back.
  void set_still(bool still) { this->still_ = still; }
  std::unique_ptr<light::LightTransformer> create_default_transition() override;
  // Length of the newest fade; the two halves of a flash have the flash transition length.
  uint32_t fade_ms() const { return this->fade_ms_; }
  // Dots in chain order, one on the master, in place of the picture.
  void show_numbers(uint32_t ms);

 protected:
  class Fade final : public light::AddressableLightTransformer {
   public:
    using AddressableLightTransformer::AddressableLightTransformer;
    void start() override;
  };

  static constexpr int SIDE = 8;
  static constexpr int TILE_PIXELS = SIDE * SIDE;
  static constexpr int MAX_TILES = 5;
  static constexpr float MAX_BUDGET = 1150.0f;      // MY9262_TOTAL_MAX
  static constexpr uint8_t MAX_SETTING = 4;
  static constexpr uint8_t NO_READING = 0xFF;

  // Skipped during a pulse.
  void show_rgb_(const uint8_t *rgb);
  void show_raw_(const uint8_t *rgb);
  // Tap answer.
  void pulse_(uint8_t r, uint8_t g, uint8_t b, uint32_t ms);
  static void draw_number_(int t, uint8_t *out);
  // up: quarter turns clockwise, 0-3
  static void turn_tile_(const uint8_t *src, uint8_t *out, uint8_t up);
  uint8_t turn_(int t) const { return this->rot_set_[t] ? this->rot_set_[t] - 1 : this->auto_up_[t]; }
  void publish_rotation_();

  float budget_{MAX_BUDGET};
  int kelvin_{6500};
  bool ready_{false};
  uint32_t pulse_until_{0};                         // 0 = no pulse
  bool still_{false};
  uint32_t fade_ms_{0};
  bool numbers_{false};
  uint32_t numbers_until_{0};

  int tiles_{1};
  tile_chain::TileChain *chain_{nullptr};
  bool was_master_{false};
  bool driven_{false};                              // the master sends pictures
  uint8_t held_[TILE_PIXELS * 3]{};                 // waiting for sync

  sensor::Sensor *ax_{nullptr}, *ay_{nullptr};
  int up_axis_{2}, cw_axis_{1};
  select::Select *rot_sel_[MAX_TILES]{};
  text_sensor::TextSensor *rot_status_{nullptr};
  uint8_t rot_set_[MAX_TILES]{};
  uint8_t auto_up_[MAX_TILES]{};                    // 0-3
  bool auto_known_[MAX_TILES]{};
  uint8_t cand_{NO_READING}, cand_n_{0};
  uint32_t last_poll_{0};
  ESPPreferenceObject pref_;

  // RGB, then one effect byte per pixel
  uint8_t buf_[MAX_TILES * TILE_PIXELS * 4]{};
  light::CorrectedBufferColorAccessor internal_accessor_{nullptr, nullptr, {0, 1, 2}, &this->correction_};
};

class TileRotationSelect final : public select::Select, public Parented<TileLedLight> {
 public:
  void set_tile(int t) { this->tile_ = t; }

 protected:
  void control(size_t index) override {
    this->parent_->set_rotation(this->tile_, (uint8_t) index);
    this->publish_state(index);
  }
  int tile_{0};
};

}
}
