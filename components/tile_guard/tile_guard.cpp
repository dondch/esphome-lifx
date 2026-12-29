#include "tile_guard.h"
#include "esphome/core/application.h"
#include "esphome/core/log.h"
#include "esp_system.h"
#include <cstdio>
#ifdef USE_NETWORK
#include "esphome/components/network/util.h"
#endif

extern "C" {
const char *tile_guard_result_name(void);
int tile_guard_slot(void);
int tile_guard_next_slot(void);
int tile_guard_escaped(void);
int tile_guard_reset_reason(void);
unsigned tile_guard_nvs_base(void);
int tile_guard_keep(void);
int tile_guard_go_previous(void);
void tile_guard_survived(void);
int tile_guard_is_kept(void);
int tile_guard_is_trial(void);
int tile_guard_counter_ok(void);
int tile_guard_stuck(void);
int tile_guard_retry(void);
int tile_guard_lockmap(uint32_t *words, int n);
void tile_guard_erase_when_replaced(void);
}

namespace esphome {
namespace tile_guard {
static const char *const TAG = "tile_guard";

static const uint32_t STUCK_RETRY_MS = 5000;
static const uint32_t AUTO_KEEP_STEP_MS = 5000;
static const uint32_t STATUS_FIRST_MS = 3000;
static const uint32_t STATUS_EVERY_MS = 60000;

void TileGuard::setup() {
  if (this->erase_when_replaced_)
    tile_guard_erase_when_replaced();
  if (tile_guard_escaped()) {  // the other slot starts next
    ESP_LOGW(TAG, "the boot guard has let go of this image: restarting into the other slot");
    esp_restart();
  }
  // end the run of short boots
  this->set_timeout("survived", GRACE_MS, [this]() {
    tile_guard_survived();
    this->publish_status();
  });
  // stay up and retry
  if (tile_guard_stuck()) {
    this->set_interval("stuck", STUCK_RETRY_MS, [this]() {
      if (tile_guard_retry()) {
        ESP_LOGI(TAG, "no longer stuck, restarting");
        App.safe_reboot();
      }
    });
  }
#ifdef USE_NETWORK
  // keep a trial after unbroken network time
  if (this->auto_keep_ms_ > 0 && tile_guard_is_trial()) {
    ESP_LOGI(TAG, "trial image: it will be kept after %u s of network", (unsigned) (this->auto_keep_ms_ / 1000));
    this->set_interval("autokeep", AUTO_KEEP_STEP_MS, [this]() {
      if (!tile_guard_is_trial()) {  // kept by hand
        this->cancel_interval("autokeep");
        return;
      }
      this->healthy_ms_ = network::is_connected() ? this->healthy_ms_ + AUTO_KEEP_STEP_MS : 0;
      if (this->healthy_ms_ >= this->auto_keep_ms_) {
        ESP_LOGI(TAG, "network up for %u s: keeping this image", (unsigned) (this->healthy_ms_ / 1000));
        this->keep_("auto-keep");
        this->cancel_interval("autokeep");
      }
    });
  }
#endif
  this->set_interval("status", STATUS_EVERY_MS, [this]() { this->publish_status(); });
  this->set_timeout("status0", STATUS_FIRST_MS, [this]() { this->publish_status(); });
}

void TileGuard::publish_status() {
  if (this->status_ == nullptr)
    return;
  char buf[96];
  // cached: needs flash reads
  if (this->next_slot_ == NEXT_SLOT_UNKNOWN)
    this->next_slot_ = tile_guard_next_slot();
  snprintf(buf, sizeof(buf), "boot=%s kept=%d next=ota_%d counter=%s rst=%d last=%s/%d", tile_guard_result_name(),
           tile_guard_is_kept(), this->next_slot_, tile_guard_counter_ok() ? "ok" : "n/a", tile_guard_reset_reason(),
           this->last_action_, this->last_rc_);
  this->status_->publish_state(buf);
}

void TileGuard::log_action_() {
  if (this->last_rc_ == 0) {
    ESP_LOGI(TAG, "%s done, next boot ota_%d", this->last_action_, this->next_slot_);
  } else {
    ESP_LOGW(TAG, "%s failed (rc=%d), next boot ota_%d", this->last_action_, this->last_rc_, this->next_slot_);
  }
}

void TileGuard::keep_(const char *action) {
  this->last_rc_ = tile_guard_keep();
  this->last_action_ = action;
  this->next_slot_ = tile_guard_next_slot();
  this->log_action_();
  this->publish_status();
}

void TileGuard::keep() { this->keep_("keep"); }

void TileGuard::go_previous() {
  this->last_rc_ = tile_guard_go_previous();
  this->last_action_ = "go-previous";
  this->next_slot_ = tile_guard_next_slot();
  this->log_action_();
  this->publish_status();
  if (this->last_rc_ == 0)
    App.safe_reboot();
}

void TileGuard::dump_config() {
  ESP_LOGCONFIG(TAG, "Tile guard: slot ota_%d boot=%s kept=%d next=ota_%d rst=%d nvs@0x%x", tile_guard_slot(),
                tile_guard_result_name(), tile_guard_is_kept(), tile_guard_next_slot(), tile_guard_reset_reason(),
                tile_guard_nvs_base());
}

// Bit clear = locked.
std::string TileGuard::lock_text_() {
  uint32_t w[16];
  if (tile_guard_lockmap(w, 16) != 0)
    return "lock map could not be read";
  static const struct { const char *name; int first, last; } AREA[] = {
      {"bootloader", 1, 7}, {"table", 8, 8}, {"misc2", 9, 12}, {"otadata", 13, 14}, {"phy", 15, 15},
      {"ota_0", 16, 255}, {"ota_1", 256, 495}, {"nvs", 496, 503}, {"oem", 504, 504}, {"misc1", 505, 511}};
  std::string text = "locked sectors:";
  char one[40];
  for (const auto &a : AREA) {
    int locked = 0;
    for (int s = a.first; s <= a.last; s++)
      if (!((w[s >> 5] >> (s & 31)) & 1))
        locked++;
    snprintf(one, sizeof(one), " %s %d/%d", a.name, locked, a.last - a.first + 1);
    text += one;
  }
  snprintf(one, sizeof(one), "; first word %08x", (unsigned) w[0]);
  text += one;
  return text;
}

void TileGuard::lock_map() {
  std::string text = this->lock_text_();
  ESP_LOGI(TAG, "%s", text.c_str());
  if (this->locks_ != nullptr)
    this->locks_->publish_state(text);
}

}
}
