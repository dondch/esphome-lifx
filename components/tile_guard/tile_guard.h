#pragma once
#include <string>
#include "esphome/core/component.h"
#include "esphome/core/helpers.h"
#include "esphome/components/button/button.h"
#include "esphome/components/text_sensor/text_sensor.h"

namespace esphome {
namespace tile_guard {
// Five boots in a row shorter than this start the other slot.
inline constexpr uint32_t GRACE_MS = 20000;

class TileGuard : public Component {
 public:
  void setup() override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::BUS; }
  void set_status_sensor(text_sensor::TextSensor *s) { this->status_ = s; }
  void keep();
  // 0 = never
  void set_auto_keep(uint32_t ms) { this->auto_keep_ms_ = ms; }
  void set_erase_when_replaced(bool on) { this->erase_when_replaced_ = on; }
  // Un-keep and start the other slot.
  void go_previous();
  void publish_status();
  void set_locks_sensor(text_sensor::TextSensor *s) { this->locks_ = s; }
  void lock_map();

 protected:
  text_sensor::TextSensor *status_{nullptr};
  text_sensor::TextSensor *locks_{nullptr};
  static constexpr int NEXT_SLOT_UNKNOWN = -2;  // -1 = read error

  std::string lock_text_();
  void keep_(const char *action);
  void log_action_();
  int last_rc_{0};
  uint32_t auto_keep_ms_{0}, healthy_ms_{0};
  bool erase_when_replaced_{false};
  int next_slot_{NEXT_SLOT_UNKNOWN};
  const char *last_action_{"none"};
};

class KeepButton : public button::Button, public Parented<TileGuard> {
 protected:
  void press_action() override { this->parent_->keep(); }
};

class LockMapButton : public button::Button, public Parented<TileGuard> {
 protected:
  void press_action() override { this->parent_->lock_map(); }
};

class GoPreviousButton : public button::Button, public Parented<TileGuard> {
 protected:
  void press_action() override { this->parent_->go_previous(); }
};

}
}
