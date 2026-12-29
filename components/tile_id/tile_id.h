#pragma once
#include "esphome/components/text_sensor/text_sensor.h"
#include "esphome/core/component.h"

namespace esphome {
namespace tile_id {
enum Role { ROLE_NONE = 0, ROLE_MASTER = 1, ROLE_FOLLOWER = 2 };

// The role follows the signal on the ID lines.
class TileId : public Component {
 public:
  void setup() override;
  void loop() override;
  void dump_config() override;
  void on_shutdown() override { this->stop_(); }
  float get_setup_priority() const override { return setup_priority::HARDWARE; }

  void set_pins(int a, int b) {
    this->pin_[0] = a;
    this->pin_[1] = b;
  }
  void set_status_sensor(text_sensor::TextSensor *s) { this->status_ = s; }

  Role role() const { return this->role_; }
  // 0 = master
  int position() const { return this->position_; }

 protected:
  // False if the read-back fails.
  bool start_(int pin, int hz);
  void stop_();
  void publish_();

  int pin_[2]{26, 27};
  int hz_[2]{0, 0};
  int in_pin_{-1}, in_hz_{0};              // line that gives the role
  int out_pin_{-1}, out_hz_{0};
  Role role_{ROLE_NONE};
  int position_{0};
  int cand_{-1}, cand_line_{-1}, cand_n_{0};  // candidate role, windows seen
  int lost_{0};                            // windows without a signal
  uint32_t last_ms_{0};
  text_sensor::TextSensor *status_{nullptr};
};

}
}
