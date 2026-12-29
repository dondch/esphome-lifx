#pragma once
#include <functional>
#include <string>
#include "esphome/core/automation.h"
#include "esphome/core/component.h"
#include "esphome/core/helpers.h"
#include "esphome/components/button/button.h"
#include "esphome/components/switch/switch.h"
#include "esphome/components/text_sensor/text_sensor.h"
#include "esphome/components/tile_id/tile_id.h"

namespace esphome {
namespace tile_chain {
static const int MAX_FOLLOWERS = 4;
static const size_t MAX_FRAME = 0x400;
static const int PIXELS = 64;
static const uint8_t UP_UNKNOWN = 0xFF;

// Chain bus, both ends. tile_id decides the role.
class TileChain : public Component {
 public:
  void setup() override;
  void loop() override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::LATE; }
  void set_pins(int tx, int rx, int dir) {
    this->tx_ = tx;
    this->rx_ = rx;
    this->dir_ = dir;
  }
  void set_id_lines(tile_id::TileId *id) { this->id_ = id; }
  void set_tiles_sensor(text_sensor::TextSensor *s) { this->tiles_sensor_ = s; }
  void set_guard_sensor(text_sensor::TextSensor *s) { this->guard_sensor_ = s; }
  void set_tap_sensor(text_sensor::TextSensor *s) { this->tap_sensor_ = s; }
  void set_wifi_switch(switch_::Switch *s) { this->wifi_switch_ = s; }

  // master
  bool is_master() const { return this->bus_ok_ && this->master_; }
  void discover() { this->discover_(true); }
  // Linear RGB, held by the follower until sync().
  bool send_pixels(int pos, const uint8_t *rgb);
  void sync();
  // Edge that is up: 0 = sockets down, 1-3 = quarter turns clockwise, or UP_UNKNOWN.
  uint8_t tile_up(int pos) const;
  // Followers with another build get this one.
  void start_update();
  void restart_followers();
  // Followers un-keep their build and start the other slot.
  void followers_go_previous();
  void set_followers_wifi(bool on);
  // Register value, 0 = not set yet.
  void set_tap_threshold(uint8_t v);
  uint8_t tap_threshold() const { return this->tap_threshold_; }

  // A tap on this tile.
  void tap(bool double_tap);
  // (tile, double tap), 0 = this tile
  void add_on_tap_callback(std::function<void(int, bool)> &&cb) { this->tap_callbacks_.add(std::move(cb)); }
  void set_tap_pulse(std::function<void()> f) { this->tap_pulse_ = std::move(f); }

  // follower
  void set_my_up(uint8_t up) { this->my_up_ = up; }
  // hold: store a picture; show: display it; release: back to own light
  void set_sink(std::function<void(const uint8_t *)> hold, std::function<void()> show, std::function<void()> release) {
    this->sink_hold_ = std::move(hold);
    this->sink_show_ = std::move(show);
    this->sink_release_ = std::move(release);
  }

 protected:
  struct Follower {
    bool present{false};
    uint8_t misses{0};
    uint8_t mac[6]{};
    uint8_t build[8]{};
    bool kept{false};
    uint8_t up{UP_UNKNOWN};
    bool wifi_on{true};
    uint8_t slot{0}, reset_reason{0}, guard_state{0};
    uint8_t taps[2]{};
    bool taps_known{false};
    bool has_picture{false};
    uint8_t picture[PIXELS * 3]{};
  };
  enum UpdateState { UPD_IDLE, UPD_NEXT, UPD_CHUNKS, UPD_END, UPD_WAIT };

  bool tx_pin_is_safe_();
  void set_role_(bool master);
  size_t build_(uint8_t cmd, uint8_t mode, const uint8_t *dest, bool reply_wanted, const uint8_t *payload, size_t n);
  size_t build_for_(int pos, uint8_t cmd, bool reply_wanted, const uint8_t *payload, size_t n);
  void send_(size_t len);
  size_t exchange_(size_t len, uint32_t wait_ms);
  bool hello_(int pos);
  void discover_(bool publish);
  void keep_alive_();
  void poll_taps_();
  void fire_tap_(int tile, bool double_tap);
  void publish_tiles_();
  void publish_guard_();
  void update_step_();
  void update_note_(const char *what);
  void follower_loop_();
  void follower_frame_(const uint8_t *frame, size_t len);
  void follower_begin_update_(const uint8_t *payload, size_t n, const uint8_t *master);
  void wifi_policy_();
  bool kept_and_sound_();
  static bool same_listing_(const Follower &a, const Follower &b);

  int tx_{-1}, rx_{-1}, dir_{-1};
  tile_id::TileId *id_{nullptr};
  text_sensor::TextSensor *tiles_sensor_{nullptr}, *guard_sensor_{nullptr}, *tap_sensor_{nullptr};
  switch_::Switch *wifi_switch_{nullptr};
  bool bus_ok_{false};
  bool master_{false};
  uint16_t sequence_{0};
  uint8_t mac_[6]{};
  uint8_t tx_buf_[MAX_FRAME];
  uint8_t rx_buf_[MAX_FRAME];
  size_t rx_len_{0};

  Follower followers_[MAX_FOLLOWERS + 1];  // [0] unused
  int count_{0};
  uint32_t last_discover_ms_{0}, last_picture_ms_{0}, last_tap_poll_ms_{0};
  int tap_poll_pos_{0};
  bool followers_wifi_{true};
  uint8_t tap_threshold_{0};
  UpdateState update_state_{UPD_IDLE};
  int update_pos_{0}, update_retries_{0};
  uint32_t update_base_{0}, update_len_{0}, update_crc_{0}, update_offset_{0}, update_started_ms_{0},
      update_poll_ms_{0};

  bool driven_{false};  // showing the master's pictures
  uint32_t last_picture_rx_ms_{0};
  uint8_t my_up_{UP_UNKNOWN};
  uint8_t my_taps_[2]{};  // single, double
  bool heard_hello_{false}, wifi_off_told_{false}, wifi_held_off_{false}, kept_seen_{false};
  uint32_t master_heard_ms_{0}, wifi_check_ms_{0};

  uint32_t tap_count_{0};
  HighFrequencyLoopRequester fast_loop_;
  std::function<void(const uint8_t *)> sink_hold_;
  std::function<void()> sink_show_, sink_release_, tap_pulse_;
  CallbackManager<void(int, bool)> tap_callbacks_;
};

class ChainButton : public button::Button, public Parented<TileChain> {
 public:
  enum Action { DISCOVER, RESTART_FOLLOWERS, UPDATE_FOLLOWERS, FOLLOWERS_GO_PREVIOUS };
  void set_action(Action a) { this->action_ = a; }

 protected:
  void press_action() override {
    switch (this->action_) {
      case DISCOVER:
        this->parent_->discover();
        break;
      case RESTART_FOLLOWERS:
        this->parent_->restart_followers();
        break;
      case UPDATE_FOLLOWERS:
        this->parent_->start_update();
        break;
      case FOLLOWERS_GO_PREVIOUS:
        this->parent_->followers_go_previous();
        break;
    }
  }
  Action action_{DISCOVER};
};

class ChainWifiSwitch : public switch_::Switch, public Parented<TileChain> {
 protected:
  void write_state(bool state) override {
    this->parent_->set_followers_wifi(state);
    this->publish_state(state);
  }
};

class TapTrigger : public Trigger<int, bool> {
 public:
  explicit TapTrigger(TileChain *parent) {
    parent->add_on_tap_callback([this](int tile, bool double_tap) { this->trigger(tile, double_tap); });
  }
};

}
}
