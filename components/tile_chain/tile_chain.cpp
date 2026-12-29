#include "tile_chain.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include "esphome/core/application.h"
#include "esphome/core/hal.h"
#include "esphome/core/log.h"
#include "driver/uart.h"
#include "esp_flash.h"
#include "esp_mac.h"
#include "esp_rom_crc.h"
#include "soc/efuse_reg.h"
#include "soc/gpio_reg.h"
#include "soc/soc.h"
#include "chain_update.h"
#ifdef USE_WIFI
#include "esphome/components/wifi/wifi_component.h"
#endif

extern "C" {
// tile_guard
unsigned long long tile_guard_id(void);
int tile_guard_slot(void);
unsigned tile_guard_slot_base(int slot);
unsigned tile_guard_image_len(int slot);
int tile_guard_is_kept(void);
int tile_guard_keep(void);
int tile_guard_go_previous(void);
int tile_guard_stuck(void);
int tile_guard_reset_reason(void);
const char *tile_guard_result_name(void);
}

namespace esphome {
namespace tile_chain {
static const char *const TAG = "tile_chain";
static const uart_port_t PORT = UART_NUM_1;
static const int BAUD_RATE = 4000000;
static const int UART_RX_BUFFER = 2048;

// Frame layout: devices/tile/README.md, "Bus".
enum : size_t { F_VERSION = 8, F_REPLY_WANTED = 9, F_SEQUENCE = 10, F_COMMAND = 12, F_MODE = 13, F_DEST = 14, F_SOURCE = 20 };
static const size_t HDR = TILE_CHAIN_HDR, TAIL = TILE_CHAIN_TAIL;
static const uint8_t FRAME_VERSION = 1;
enum : uint8_t { MODE_ALL = 1, MODE_POSITION = 2, MODE_MAC = 3 };
static const uint8_t TO_ALL[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};

// 0x44-0x4A: chain_update.h
enum : uint8_t {
  CMD_HELLO = 0x40,
  CMD_HELLO_REPLY = 0x41,
  CMD_PIXELS = 0x42,
  CMD_SYNC = 0x43,
  CMD_GO_PREVIOUS = 0x4B,
  CMD_GO_PREVIOUS_REPLY = 0x4C,
  CMD_TAPS = 0x4D,
  CMD_TAPS_REPLY = 0x4E,
  CMD_RESTART = 0x4F,
};
enum : size_t { HELLO_FLAGS = 0, HELLO_TAP_THRESHOLD = 1, HELLO_LEN = 2 };
static const uint8_t HELLO_FLAG_WIFI_OFF = 1;
enum : size_t {
  REPLY_PROTOCOL = 0,       // must equal PROTOCOL
  REPLY_MAC = 1,            // 6 bytes
  REPLY_BUILD = 7,          // 8 bytes
  REPLY_KEPT = 15,          // 1 = kept
  REPLY_UP = 16,            // see tile_up()
  REPLY_WIFI = 17,          // 1 = on
  REPLY_SLOT = 18,
  REPLY_RESET_REASON = 19,
  REPLY_GUARD = 20,         // first letter of the guard result
  REPLY_POSITION = 21,
  REPLY_LEN = 22,
};
static const uint8_t PROTOCOL = 1;

static const uint32_t REPLY_WAIT_MS = 30;
static const uint32_t TAP_REPLY_WAIT_MS = 15;
static const uint32_t SLOW_REPLY_WAIT_MS = 2000;    // flash access
static const uint32_t CHUNK_REPLY_WAIT_MS = 500;    // may include an erase
static const uint32_t END_REPLY_WAIT_MS = 6000;     // reads the whole image back
static const uint32_t DISCOVER_EMPTY_MS = 5000;     // while no tile is known
static const uint32_t DISCOVER_MS = 15000;
static const uint8_t MISSES_ALLOWED = 1;
static const uint32_t KEEPALIVE_MS = 1000;
static const uint32_t RELEASE_MS = 3000;            // no pictures: show own light
static const uint32_t TAP_POLL_MS = 100;            // one follower per poll
static const uint8_t TAPS_PER_POLL_MAX = 4;
static const uint32_t MASTER_LOST_MS = 60000;       // then Wi-Fi back on
static const uint32_t WIFI_WAIT_MS = 20000;         // wait for a master at start
static const uint32_t WIFI_CHECK_MS = 1000;
static const int UPDATE_RETRIES = 10;
static const uint32_t UPDATE_BURST_MS = 40;         // per loop pass
static const uint32_t UPDATE_RETURN_MS = 60000;
static const uint32_t UPDATE_POLL_MS = 1000;

static uint32_t crc32(const uint8_t *p, size_t n) { return esp_rom_crc32_le(0, p, n); }
static uint32_t get_le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t) p[3] << 24; }
static void put_le32(uint8_t *p, uint32_t v) {
  p[0] = v;
  p[1] = v >> 8;
  p[2] = v >> 16;
  p[3] = v >> 24;
}

// False: *offset bytes can be dropped.
static bool find_frame(const uint8_t *p, size_t n, size_t *offset, size_t *len) {
  size_t i = 0;
  for (; i + 4 <= n; i++) {
    const uint8_t *f = p + i;
    if (f[0] != 0xdd || f[1] != 0xcc || f[2] != 0xbb || f[3] != 0xaa)
      continue;
    if (i + 8 > n)
      break;
    uint16_t l = f[4] | f[5] << 8, not_l = f[6] | f[7] << 8;
    if ((uint16_t) ~l != not_l || l < HDR + TAIL || l > MAX_FRAME)
      continue;
    if (i + l > n)
      break;
    if (get_le32(f + l - TAIL) != crc32(f, l - TAIL))
      continue;
    *offset = i;
    *len = l;
    return true;
  }
  *offset = i;
  return false;
}

// GPIO8 is a flash pin on other ESP32 boards. Never drive a flash pin.
bool TileChain::tx_pin_is_safe_() {
  uint32_t r5 = REG_READ(EFUSE_BLK0_RDATA5_REG), r3 = REG_READ(EFUSE_BLK0_RDATA3_REG);
  int clk = r5 & 0x1f, q = (r5 >> 5) & 0x1f, d = (r5 >> 10) & 0x1f, cs = (r5 >> 15) & 0x1f, hd = (r3 >> 4) & 0x1f;
  if ((r5 & 0xfffff) == 0) {  // empty eFuse: default flash pins
    if (this->tx_ >= 6 && this->tx_ <= 11) {
      ESP_LOGE(TAG, "GPIO%d is a default flash pin and the eFuses name no others: refused", this->tx_);
      return false;
    }
    return true;
  }
  if (this->tx_ == clk || this->tx_ == q || this->tx_ == d || this->tx_ == cs || this->tx_ == hd) {
    ESP_LOGE(TAG, "GPIO%d is a flash pin by eFuse: refused", this->tx_);
    return false;
  }
  // 0-5 are the flash signals
  uint32_t signal = REG_READ(GPIO_FUNC0_OUT_SEL_CFG_REG + 4 * this->tx_) & 0x1ff;
  if (signal <= 5) {
    ESP_LOGE(TAG, "GPIO%d carries flash signal %u: refused", this->tx_, (unsigned) signal);
    return false;
  }
  return true;
}

void TileChain::setup() {
  if (this->wifi_switch_ != nullptr) {
    auto restored = this->wifi_switch_->get_initial_state_with_restore_mode();
    this->followers_wifi_ = !restored.has_value() || *restored;
    this->wifi_switch_->publish_state(this->followers_wifi_);
  }
  esp_read_mac(this->mac_, ESP_MAC_WIFI_STA);
  if (!this->tx_pin_is_safe_())
    return;
  uart_config_t cfg = {};
  cfg.baud_rate = BAUD_RATE;
  cfg.data_bits = UART_DATA_8_BITS;
  cfg.parity = UART_PARITY_DISABLE;
  cfg.stop_bits = UART_STOP_BITS_1;
  cfg.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
  esp_err_t err = uart_driver_install(PORT, UART_RX_BUFFER, 0, 0, nullptr, 0);
  if (err == ESP_OK)
    err = uart_param_config(PORT, &cfg);
  if (err == ESP_OK)
    err = uart_set_pin(PORT, this->tx_, this->rx_, this->dir_, UART_PIN_NO_CHANGE);
  if (err == ESP_OK)
    err = uart_set_mode(PORT, UART_MODE_RS485_HALF_DUPLEX);
  // At 4 Mbaud the 128-byte FIFO fills in 0.3 ms: empty it early.
  if (err == ESP_OK)
    err = uart_set_rx_full_threshold(PORT, 16);
  if (err == ESP_OK)
    err = uart_set_rx_timeout(PORT, 2);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "UART set-up failed: %d", err);
    return;
  }
  this->bus_ok_ = true;
  // followers must answer within milliseconds
  this->fast_loop_.start();
}

void TileChain::dump_config() {
  ESP_LOGCONFIG(TAG, "Tile chain bus: tx %d rx %d dir %d, %s, %s, %d tile(s) behind this one", this->tx_, this->rx_,
                this->dir_, this->bus_ok_ ? "up" : "NOT up", this->master_ ? "master" : "not master", this->count_);
}

void TileChain::loop() {
  this->wifi_policy_();  // must run even without the bus
  if (!this->bus_ok_)
    return;
  bool master = this->id_->role() == tile_id::ROLE_MASTER;
  if (master != this->master_)
    this->set_role_(master);
  if (!this->master_) {
    this->follower_loop_();
    return;
  }
  if (this->update_state_ != UPD_IDLE) {
    this->update_step_();
    return;
  }
  if (millis() - this->last_discover_ms_ > (this->count_ == 0 ? DISCOVER_EMPTY_MS : DISCOVER_MS))
    this->discover_(false);
  this->poll_taps_();
  this->keep_alive_();
  // half duplex: skip the echo
  size_t pending = 0;
  uart_get_buffered_data_len(PORT, &pending);
  if (pending != 0)
    uart_flush_input(PORT);
}

void TileChain::set_role_(bool master) {
  this->master_ = master;
  this->count_ = 0;
  for (auto &f : this->followers_)
    f.present = false;
  this->update_state_ = UPD_IDLE;
  this->rx_len_ = 0;
  uart_flush_input(PORT);
  ESP_LOGI(TAG, "%s", master ? "this tile is the chain master" : "this tile is not the chain master: listening");
  if (master) {
    this->fast_loop_.stop();
    if (this->driven_) {
      this->driven_ = false;
      if (this->sink_release_)
        this->sink_release_();
    }
  } else {
    this->fast_loop_.start();
  }
  this->publish_tiles_();
  this->publish_guard_();
  this->last_discover_ms_ = millis();
}

size_t TileChain::build_(uint8_t cmd, uint8_t mode, const uint8_t *dest, bool reply_wanted, const uint8_t *payload,
                         size_t n) {
  size_t len = HDR + n + TAIL;
  if (len > MAX_FRAME)
    return 0;
  uint8_t *b = this->tx_buf_;
  memset(b, 0, HDR);
  b[0] = 0xdd;
  b[1] = 0xcc;
  b[2] = 0xbb;
  b[3] = 0xaa;
  b[4] = len;
  b[5] = len >> 8;
  b[6] = ~len;
  b[7] = (~len) >> 8;
  b[F_VERSION] = FRAME_VERSION;
  b[F_REPLY_WANTED] = reply_wanted;
  b[F_SEQUENCE] = this->sequence_;
  b[F_SEQUENCE + 1] = this->sequence_ >> 8;
  this->sequence_++;
  b[F_COMMAND] = cmd;
  b[F_MODE] = mode;
  memcpy(b + F_DEST, dest, 6);
  memcpy(b + F_SOURCE, this->mac_, 6);
  if (n != 0)
    memcpy(b + HDR, payload, n);
  uint8_t *tail = b + len - TAIL;
  put_le32(tail, crc32(b, len - TAIL));
  tail[4] = 0xef;
  tail[5] = 0xbe;
  tail[6] = 0xad;
  tail[7] = 0xde;
  return len;
}

size_t TileChain::build_for_(int pos, uint8_t cmd, bool reply_wanted, const uint8_t *payload, size_t n) {
  const uint8_t dest[6] = {0, 0, 0, 0, 0, (uint8_t) pos};
  return this->build_(cmd, MODE_POSITION, dest, reply_wanted, payload, n);
}

void TileChain::send_(size_t len) {
  if (!this->bus_ok_ || len == 0)
    return;
  uart_write_bytes(PORT, (const char *) this->tx_buf_, len);
  uart_wait_tx_done(PORT, pdMS_TO_TICKS(20));
}

size_t TileChain::exchange_(size_t len, uint32_t wait_ms) {
  if (!this->is_master() || len == 0)
    return 0;
  uart_flush_input(PORT);
  this->send_(len);
  uint32_t start = millis();
  size_t got = 0;
  while (millis() - start < wait_ms) {
    App.feed_wdt();
    int n = uart_read_bytes(PORT, this->rx_buf_ + got, sizeof(this->rx_buf_) - got, pdMS_TO_TICKS(2));
    if (n > 0)
      got += n;
    size_t at = 0;
    while (at < got) {
      size_t offset = 0, frame_len = 0;
      if (!find_frame(this->rx_buf_ + at, got - at, &offset, &frame_len))
        break;
      const uint8_t *f = this->rx_buf_ + at + offset;
      if (memcmp(f + F_SOURCE, this->mac_, 6) != 0) {  // echo
        memmove(this->rx_buf_, f, frame_len);
        return frame_len;
      }
      at += offset + frame_len;
    }
    if (got == sizeof(this->rx_buf_))
      break;
  }
  return 0;
}

// Reads flash, so a yes is cached.
bool TileChain::kept_and_sound_() {
  if (!this->kept_seen_)
    this->kept_seen_ = tile_guard_is_kept() && !tile_guard_stuck();
  return this->kept_seen_;
}

// Wi-Fi goes off only for a kept follower whose master asks for it and is still there.
void TileChain::wifi_policy_() {
#ifdef USE_WIFI
  uint32_t now = millis();
  if (now - this->wifi_check_ms_ < WIFI_CHECK_MS)
    return;
  this->wifi_check_ms_ = now;
  auto *wifi = wifi::global_wifi_component;
  if (wifi == nullptr)
    return;
  tile_id::Role role = this->id_->role();
  bool master_there = this->heard_hello_ && now - this->master_heard_ms_ < MASTER_LOST_MS;
  bool want_off = role == tile_id::ROLE_FOLLOWER && master_there && this->wifi_off_told_ && this->kept_and_sound_();
  if (want_off) {
    if (!wifi->is_disabled()) {
      ESP_LOGI(TAG, "the master says Wi-Fi off: radio off until it says otherwise or goes quiet");
      wifi->disable();
    }
    this->wifi_held_off_ = true;
    return;
  }
  if (!wifi->is_disabled())
    return;
  // give a master time to speak
  bool waiting = !this->wifi_held_off_ && !this->heard_hello_ && now < WIFI_WAIT_MS && role != tile_id::ROLE_MASTER &&
                 this->kept_and_sound_();
  if (waiting)
    return;
  ESP_LOGI(TAG, "Wi-Fi on (%s)",
           role != tile_id::ROLE_FOLLOWER ? "not a follower"
           : !master_there                ? "no master heard"
           : !this->wifi_off_told_        ? "the master allows it"
                                          : "image not kept");
  this->wifi_held_off_ = false;
  wifi->enable();
#endif
}

void TileChain::set_followers_wifi(bool on) {
  this->followers_wifi_ = on;
  this->last_discover_ms_ = millis() - DISCOVER_MS;  // tell the followers now
}

void TileChain::set_tap_threshold(uint8_t v) {
  if (v == this->tap_threshold_)
    return;
  this->tap_threshold_ = v;
  if (this->is_master())
    this->last_discover_ms_ = millis() - DISCOVER_MS;
}

void TileChain::fire_tap_(int tile, bool double_tap) {
  this->tap_count_++;
  ESP_LOGD(TAG, "%s tap on tile %d", double_tap ? "double" : "single", tile);
  if (this->tap_sensor_ != nullptr) {
    // number makes repeated taps differ
    char text[40];
    snprintf(text, sizeof(text), "tile %d %s #%u", tile, double_tap ? "double" : "single", (unsigned) this->tap_count_);
    this->tap_sensor_->publish_state(text);
  }
  this->tap_callbacks_.call(tile, double_tap);
}

void TileChain::tap(bool double_tap) {
  if (this->tap_pulse_)
    this->tap_pulse_();
  if (this->id_->role() == tile_id::ROLE_FOLLOWER)
    this->my_taps_[double_tap ? 1 : 0]++;
  else
    this->fire_tap_(0, double_tap);
}

void TileChain::poll_taps_() {
  if (this->count_ == 0 || millis() - this->last_tap_poll_ms_ < TAP_POLL_MS)
    return;
  this->last_tap_poll_ms_ = millis();
  for (int i = 0; i < MAX_FOLLOWERS; i++) {
    this->tap_poll_pos_ = this->tap_poll_pos_ % MAX_FOLLOWERS + 1;
    if (this->followers_[this->tap_poll_pos_].present)
      break;
  }
  int pos = this->tap_poll_pos_;
  Follower &f = this->followers_[pos];
  if (!f.present)
    return;
  size_t len = this->exchange_(this->build_for_(pos, CMD_TAPS, true, nullptr, 0), TAP_REPLY_WAIT_MS);
  // busy or late answer
  if (len != HDR + 2 + TAIL || this->rx_buf_[F_COMMAND] != CMD_TAPS_REPLY ||
      memcmp(this->rx_buf_ + F_SOURCE, f.mac, 6) != 0)
    return;
  for (int kind = 0; kind < 2; kind++) {
    uint8_t count = this->rx_buf_[HDR + kind];
    uint8_t fresh = (uint8_t) (count - f.taps[kind]);
    f.taps[kind] = count;
    // a big jump means the tile restarted
    if (!f.taps_known || fresh == 0 || fresh > 2 * TAPS_PER_POLL_MAX)
      continue;
    for (uint8_t i = 0; i < fresh && i < TAPS_PER_POLL_MAX; i++)
      this->fire_tap_(pos, kind == 1);
  }
  f.taps_known = true;
}

bool TileChain::hello_(int pos) {
  uint8_t hello[HELLO_LEN];
  hello[HELLO_FLAGS] = this->followers_wifi_ ? 0 : HELLO_FLAG_WIFI_OFF;
  hello[HELLO_TAP_THRESHOLD] = this->tap_threshold_;
  size_t len = this->exchange_(this->build_for_(pos, CMD_HELLO, true, hello, sizeof(hello)), REPLY_WAIT_MS);
  const uint8_t *r = this->rx_buf_ + HDR;
  // late answer of another tile
  if (len != HDR + REPLY_LEN + TAIL || this->rx_buf_[F_COMMAND] != CMD_HELLO_REPLY || r[REPLY_PROTOCOL] != PROTOCOL ||
      r[REPLY_POSITION] != pos)
    return false;
  Follower &f = this->followers_[pos];
  memcpy(f.mac, r + REPLY_MAC, sizeof(f.mac));
  memcpy(f.build, r + REPLY_BUILD, sizeof(f.build));
  f.kept = r[REPLY_KEPT] == 1;
  f.up = r[REPLY_UP];
  f.wifi_on = r[REPLY_WIFI] != 0;
  f.slot = r[REPLY_SLOT];
  f.reset_reason = r[REPLY_RESET_REASON];
  f.guard_state = r[REPLY_GUARD];
  return true;
}

void TileChain::discover_(bool publish) {
  if (!this->is_master())
    return;
  this->last_discover_ms_ = millis();
  int count = 0;
  bool gap = false;
  for (int pos = 1; pos <= MAX_FOLLOWERS; pos++) {
    Follower &f = this->followers_[pos];
    Follower before = f;
    if (gap) {  // no tile can sit behind a gap
      f.present = false;
    } else if (this->hello_(pos)) {
      if (!f.present)
        f.taps_known = false;
      f.present = true;
      f.misses = 0;
    } else if (f.present && f.misses < MISSES_ALLOWED) {
      f.misses++;  // may just be busy
    } else {
      f.present = false;
      f.misses = 0;
      f.taps_known = false;
      gap = true;
    }
    if (f.present)
      count++;
    if (!same_listing_(before, f))
      publish = true;
  }
  this->count_ = count;
  if (publish) {
    this->publish_tiles_();
    this->publish_guard_();
  }
}

bool TileChain::send_pixels(int pos, const uint8_t *rgb) {
  if (pos < 1 || pos > MAX_FOLLOWERS || !this->is_master())
    return false;
  Follower &f = this->followers_[pos];
  memcpy(f.picture, rgb, sizeof(f.picture));
  f.has_picture = true;
  // sent later by keep_alive_()
  if (this->update_state_ != UPD_IDLE)
    return false;
  this->last_picture_ms_ = millis();
  if (!f.present)
    return false;
  this->send_(this->build_for_(pos, CMD_PIXELS, false, f.picture, sizeof(f.picture)));
  return true;
}

void TileChain::sync() {
  if (!this->is_master() || this->count_ == 0 || this->update_state_ != UPD_IDLE)
    return;
  this->send_(this->build_(CMD_SYNC, MODE_ALL, TO_ALL, false, nullptr, 0));
}

void TileChain::keep_alive_() {
  if (this->count_ == 0 || millis() - this->last_picture_ms_ < KEEPALIVE_MS)
    return;
  bool any = false;
  for (int pos = 1; pos <= MAX_FOLLOWERS; pos++) {
    Follower &f = this->followers_[pos];
    if (!f.present || !f.has_picture)
      continue;
    this->send_(this->build_for_(pos, CMD_PIXELS, false, f.picture, sizeof(f.picture)));
    any = true;
  }
  if (any)
    this->sync();
  this->last_picture_ms_ = millis();
}

uint8_t TileChain::tile_up(int pos) const {
  if (pos < 1 || pos > MAX_FOLLOWERS || !this->followers_[pos].present)
    return UP_UNKNOWN;
  return this->followers_[pos].up;
}

void TileChain::restart_followers() {
  if (!this->is_master() || this->update_state_ != UPD_IDLE)
    return;
  this->send_(this->build_(CMD_RESTART, MODE_ALL, TO_ALL, false, nullptr, 0));
  this->last_discover_ms_ = millis();
}

void TileChain::followers_go_previous() {
  if (!this->is_master() || this->update_state_ != UPD_IDLE)
    return;
  std::string text = "back to previous:";
  char one[32];
  for (int pos = 1; pos <= MAX_FOLLOWERS; pos++) {
    if (!this->followers_[pos].present)
      continue;
    size_t len = this->exchange_(this->build_for_(pos, CMD_GO_PREVIOUS, true, nullptr, 0), SLOW_REPLY_WAIT_MS);
    if (len == HDR + 1 + TAIL && this->rx_buf_[F_COMMAND] == CMD_GO_PREVIOUS_REPLY) {
      int8_t result = (int8_t) this->rx_buf_[HDR];
      snprintf(one, sizeof(one), " %d=%s(%d)", pos, result == 0 ? "going" : "refused", result);
    } else {
      snprintf(one, sizeof(one), " %d=no answer", pos);
    }
    text += one;
  }
  ESP_LOGI(TAG, "%s", text.c_str());
  if (this->tiles_sensor_ != nullptr)
    this->tiles_sensor_->publish_state(text);
  this->last_discover_ms_ = millis();
}

bool TileChain::same_listing_(const Follower &a, const Follower &b) {
  return a.present == b.present && memcmp(a.mac, b.mac, sizeof(a.mac)) == 0 &&
         memcmp(a.build, b.build, sizeof(a.build)) == 0 && a.kept == b.kept && a.wifi_on == b.wifi_on &&
         a.slot == b.slot && a.reset_reason == b.reset_reason && a.guard_state == b.guard_state;
}

void TileChain::publish_tiles_() {
  std::string text;
  if (!this->master_) {
    text = "not master";
  } else {
    unsigned long long mine = tile_guard_id();
    char one[80];
    for (int pos = 1; pos <= MAX_FOLLOWERS; pos++) {
      const Follower &f = this->followers_[pos];
      if (!f.present)
        continue;
      const char *build = memcmp(f.build, &mine, sizeof(f.build)) != 0 ? "other build" : f.kept ? "same build" : "trial";
      snprintf(one, sizeof(one), "%s%d=%02x%02x%02x%02x%02x%02x(%s%s)", text.empty() ? "" : " ", pos, f.mac[0], f.mac[1],
               f.mac[2], f.mac[3], f.mac[4], f.mac[5], build, f.wifi_on ? "" : ", Wi-Fi off");
      text += one;
    }
    if (text.empty())
      text = "none";
  }
  ESP_LOGI(TAG, "tiles behind this one: %s", text.c_str());
  if (this->tiles_sensor_ != nullptr)
    this->tiles_sensor_->publish_state(text);
}

void TileChain::publish_guard_() {
  if (this->guard_sensor_ == nullptr)
    return;
  std::string text;
  char one[48];
  for (int pos = 1; pos <= MAX_FOLLOWERS && this->master_; pos++) {
    const Follower &f = this->followers_[pos];
    if (!f.present)
      continue;
    const char *state = f.guard_state == 'K'   ? "kept"
                        : f.guard_state == 'T' ? "TRIAL"
                        : f.guard_state == 'S' ? "STUCK"
                        : f.guard_state == 'N' ? "NO FALLBACK"
                                               : "?";
    snprintf(one, sizeof(one), "%s%d: %s, ota_%d, rst %d", text.empty() ? "" : " | ", pos, state, f.slot,
             f.reset_reason);
    text += one;
  }
  if (text.empty())
    text = this->master_ ? "none" : "not master";
  if (this->guard_sensor_->state != text)
    this->guard_sensor_->publish_state(text);
}

void TileChain::start_update() {
  if (!this->is_master() || this->update_state_ != UPD_IDLE) {
    ESP_LOGW(TAG, "update not started: %s", this->master_ ? "busy" : "this tile is not the chain master");
    return;
  }
  // Never hand on a trial build: followers keep it at once.
  if (!tile_guard_is_kept()) {
    ESP_LOGW(TAG, "update not started: this tile's own firmware is not kept yet");
    if (this->tiles_sensor_ != nullptr)
      this->tiles_sensor_->publish_state("update refused: keep this tile's firmware first");
    return;
  }
  int slot = tile_guard_slot();
  this->update_len_ = slot < 0 ? 0 : tile_guard_image_len(slot);
  if (this->update_len_ == 0) {
    ESP_LOGE(TAG, "update not started: cannot read this tile's own image");
    return;
  }
  this->update_base_ = tile_guard_slot_base(slot);
  uint8_t block[TILE_UPD_CHUNK];
  uint32_t crc = 0;
  for (uint32_t offset = 0; offset < this->update_len_; offset += sizeof(block)) {
    uint32_t n = std::min<uint32_t>(this->update_len_ - offset, sizeof(block));
    if (esp_flash_read(nullptr, block, this->update_base_ + offset, n) != ESP_OK) {
      ESP_LOGE(TAG, "update not started: read error in this tile's own image");
      return;
    }
    crc = esp_rom_crc32_le(crc, block, n);
    if ((offset & 0xFFFF) == 0)
      App.feed_wdt();
  }
  this->update_crc_ = crc;
  this->update_pos_ = 0;
  this->update_state_ = UPD_NEXT;
  ESP_LOGI(TAG, "update: this tile's image is %u bytes, crc %08x", (unsigned) this->update_len_, (unsigned) crc);
}

void TileChain::update_note_(const char *what) {
  char text[120];
  snprintf(text, sizeof(text), "update tile %d: %s", this->update_pos_, what);
  ESP_LOGI(TAG, "%s", text);
  if (this->tiles_sensor_ != nullptr)
    this->tiles_sensor_->publish_state(text);
}

void TileChain::update_step_() {
  unsigned long long mine = tile_guard_id();
  char note[96];
  switch (this->update_state_) {
    case UPD_NEXT: {
      for (this->update_pos_++; this->update_pos_ <= MAX_FOLLOWERS; this->update_pos_++) {
        const Follower &f = this->followers_[this->update_pos_];
        if (f.present && memcmp(f.build, &mine, sizeof(f.build)) != 0)
          break;
      }
      if (this->update_pos_ > MAX_FOLLOWERS) {
        this->update_state_ = UPD_IDLE;
        this->discover_(true);
        return;
      }
      uint8_t begin[8];
      put_le32(begin, this->update_len_);
      put_le32(begin + 4, this->update_crc_);
      // The answer may be missed: send the first chunk anyway.
      size_t len = this->exchange_(this->build_for_(this->update_pos_, TILE_UPD_CMD_BEGIN, true, begin, sizeof(begin)),
                                   SLOW_REPLY_WAIT_MS);
      bool answered = len == HDR + 1 + TAIL && this->rx_buf_[F_COMMAND] == TILE_UPD_CMD_BEGIN_REPLY;
      if (answered && this->rx_buf_[HDR] != TILE_UPD_READY) {
        snprintf(note, sizeof(note), "refused (reason %d), tile unchanged", this->rx_buf_[HDR]);
        this->update_note_(note);
        return;
      }
      this->update_note_(answered ? "started" : "no answer to the start message; trying the first chunk anyway");
      this->update_offset_ = 0;
      this->update_retries_ = 0;
      this->update_started_ms_ = millis();
      this->update_state_ = UPD_CHUNKS;
      delay(100);  // time to enter the flasher
      return;
    }
    case UPD_CHUNKS: {
      uint32_t burst_start = millis();
      uint8_t chunk[4 + TILE_UPD_CHUNK];
      while (this->update_offset_ < this->update_len_ && millis() - burst_start < UPDATE_BURST_MS) {
        uint32_t n = std::min<uint32_t>(this->update_len_ - this->update_offset_, TILE_UPD_CHUNK);
        put_le32(chunk, this->update_offset_);
        if (esp_flash_read(nullptr, chunk + 4, this->update_base_ + this->update_offset_, n) != ESP_OK) {
          this->update_note_("read error in this tile's own image; given up");
          this->update_state_ = UPD_NEXT;
          return;
        }
        size_t len = this->exchange_(this->build_for_(this->update_pos_, TILE_UPD_CMD_CHUNK, true, chunk, 4 + n),
                                     CHUNK_REPLY_WAIT_MS);
        bool acked = len == HDR + 5 + TAIL && this->rx_buf_[F_COMMAND] == TILE_UPD_CMD_ACK;
        uint32_t wanted = acked ? get_le32(this->rx_buf_ + HDR) : 0;
        if (acked && wanted == this->update_offset_ + n) {
          if (this->update_offset_ * 10 / this->update_len_ != wanted * 10 / this->update_len_) {
            snprintf(note, sizeof(note), "%u %%", (unsigned) (wanted * 10 / this->update_len_ * 10));
            this->update_note_(note);
          }
          this->update_offset_ = wanted;
          this->update_retries_ = 0;
        } else if (++this->update_retries_ > UPDATE_RETRIES) {
          if (acked)
            snprintf(note, sizeof(note), "gave up at %u (status %d)", (unsigned) this->update_offset_,
                     this->rx_buf_[HDR + 4]);
          else
            snprintf(note, sizeof(note), "gave up at %u (no answer)", (unsigned) this->update_offset_);
          this->update_note_(note);
          this->update_state_ = UPD_NEXT;
          return;
        } else if (acked && wanted <= this->update_len_ && wanted % TILE_UPD_CHUNK == 0) {
          this->update_offset_ = wanted;
        }
      }
      if (this->update_offset_ >= this->update_len_)
        this->update_state_ = UPD_END;
      return;
    }
    case UPD_END: {
      size_t len = this->exchange_(this->build_for_(this->update_pos_, TILE_UPD_CMD_END, true, nullptr, 0),
                                   END_REPLY_WAIT_MS);
      bool ok = len == HDR + 5 + TAIL && this->rx_buf_[F_COMMAND] == TILE_UPD_CMD_ACK &&
                this->rx_buf_[HDR + 4] == TILE_UPD_ACK_OK;
      snprintf(note, sizeof(note), "%s after %u ms; waiting for the tile to come back",
               ok ? "image complete and checked" : "end NOT confirmed", (unsigned) (millis() - this->update_started_ms_));
      this->update_note_(note);
      this->update_started_ms_ = millis();
      this->update_poll_ms_ = 0;
      this->update_state_ = UPD_WAIT;
      return;
    }
    case UPD_WAIT: {
      if (millis() - this->update_poll_ms_ < UPDATE_POLL_MS)
        return;
      this->update_poll_ms_ = millis();
      if (!this->hello_(this->update_pos_)) {
        if (millis() - this->update_started_ms_ > UPDATE_RETURN_MS) {
          this->update_note_("did not come back within a minute");
          this->update_state_ = UPD_NEXT;
        }
        return;
      }
      const Follower &f = this->followers_[this->update_pos_];
      if (memcmp(f.build, &mine, sizeof(f.build)) != 0) {
        this->update_note_("is back, but NOT with this tile's build");
      } else if (f.kept) {
        this->update_note_("runs this tile's build, kept");
      } else {
        size_t len = this->exchange_(this->build_for_(this->update_pos_, TILE_UPD_CMD_KEEP, true, nullptr, 0),
                                     SLOW_REPLY_WAIT_MS);
        bool kept = len == HDR + 1 + TAIL && this->rx_buf_[F_COMMAND] == TILE_UPD_CMD_KEEP_REPLY &&
                    this->rx_buf_[HDR] == 0;
        this->update_note_(kept ? "runs this tile's build, now kept" : "runs this tile's build on trial; keep NOT confirmed");
      }
      this->update_state_ = UPD_NEXT;
      return;
    }
    default:
      this->update_state_ = UPD_IDLE;
  }
}

void TileChain::follower_loop_() {
  int n = uart_read_bytes(PORT, this->rx_buf_ + this->rx_len_, sizeof(this->rx_buf_) - this->rx_len_, 0);
  if (n > 0)
    this->rx_len_ += n;
  while (this->rx_len_ > 0) {
    size_t offset = 0, len = 0;
    bool found = find_frame(this->rx_buf_, this->rx_len_, &offset, &len);
    size_t used = offset;
    if (found) {
      this->follower_frame_(this->rx_buf_ + offset, len);
      used += len;
    } else if (offset == 0 && this->rx_len_ == sizeof(this->rx_buf_)) {
      used = this->rx_len_;  // junk
    }
    if (used == 0)
      break;
    memmove(this->rx_buf_, this->rx_buf_ + used, this->rx_len_ - used);
    this->rx_len_ -= used;
    if (!found)
      break;
  }
  if (this->driven_ && millis() - this->last_picture_rx_ms_ > RELEASE_MS) {
    this->driven_ = false;
    ESP_LOGI(TAG, "no pictures from the master for %u ms: own light again", (unsigned) RELEASE_MS);
    if (this->sink_release_)
      this->sink_release_();
  }
}

void TileChain::follower_frame_(const uint8_t *frame, size_t len) {
  if (frame[F_VERSION] != FRAME_VERSION || this->id_->role() != tile_id::ROLE_FOLLOWER)
    return;
  const uint8_t my_position[6] = {0, 0, 0, 0, 0, (uint8_t) this->id_->position()};
  const uint8_t *dest = frame + F_DEST;
  uint8_t mode = frame[F_MODE], cmd = frame[F_COMMAND];
  bool to_all = mode == MODE_ALL && memcmp(dest, TO_ALL, 6) == 0;
  bool to_me = (mode == MODE_POSITION && memcmp(dest, my_position, 6) == 0) ||
               (mode == MODE_MAC && memcmp(dest, this->mac_, 6) == 0);
  if (!to_all && !to_me)
    return;
  const uint8_t *master = frame + F_SOURCE;
  const uint8_t *payload = frame + HDR;
  size_t n = len - HDR - TAIL;
  int8_t result;
  switch (cmd) {
    case CMD_HELLO: {
      if (!to_me || n != HELLO_LEN)
        break;
      this->master_heard_ms_ = millis();
      this->heard_hello_ = true;
      this->wifi_off_told_ = payload[HELLO_FLAGS] & HELLO_FLAG_WIFI_OFF;
      if (payload[HELLO_TAP_THRESHOLD] != 0)
        this->tap_threshold_ = payload[HELLO_TAP_THRESHOLD];
      uint8_t reply[REPLY_LEN] = {};
      unsigned long long build = tile_guard_id();
      reply[REPLY_PROTOCOL] = PROTOCOL;
      memcpy(reply + REPLY_MAC, this->mac_, 6);
      memcpy(reply + REPLY_BUILD, &build, 8);
      reply[REPLY_KEPT] = this->kept_and_sound_() ? 1 : 0;
      reply[REPLY_UP] = this->my_up_;
      reply[REPLY_WIFI] = 1;
#ifdef USE_WIFI
      if (wifi::global_wifi_component != nullptr && wifi::global_wifi_component->is_disabled())
        reply[REPLY_WIFI] = 0;
#endif
      reply[REPLY_SLOT] = (uint8_t) tile_guard_slot();
      reply[REPLY_RESET_REASON] = (uint8_t) tile_guard_reset_reason();
      reply[REPLY_GUARD] = (uint8_t) tile_guard_result_name()[0];
      reply[REPLY_POSITION] = my_position[5];
      this->send_(this->build_(CMD_HELLO_REPLY, MODE_MAC, master, false, reply, sizeof(reply)));
      break;
    }
    case CMD_PIXELS:
      if (!to_me || n != PIXELS * 3)
        break;
      this->master_heard_ms_ = millis();
      this->last_picture_rx_ms_ = millis();
      if (!this->driven_) {
        this->driven_ = true;
        ESP_LOGI(TAG, "pictures arriving from the master: showing those");
      }
      if (this->sink_hold_)
        this->sink_hold_(payload);
      break;
    case CMD_SYNC:
      if (!this->driven_)
        break;
      this->last_picture_rx_ms_ = millis();
      if (this->sink_show_)
        this->sink_show_();
      break;
    case CMD_TAPS:
      if (!to_me)
        break;
      this->master_heard_ms_ = millis();
      this->send_(this->build_(CMD_TAPS_REPLY, MODE_MAC, master, false, this->my_taps_, sizeof(this->my_taps_)));
      break;
    case TILE_UPD_CMD_BEGIN:
      if (to_me)
        this->follower_begin_update_(payload, n, master);
      break;
    case TILE_UPD_CMD_KEEP:
      if (!to_me)
        break;
      result = (int8_t) tile_guard_keep();
      ESP_LOGI(TAG, "the master says keep this firmware: %d", result);
      this->send_(this->build_(TILE_UPD_CMD_KEEP_REPLY, MODE_MAC, master, false, (const uint8_t *) &result, 1));
      break;
    case CMD_GO_PREVIOUS:
      if (!to_me)
        break;
      result = (int8_t) tile_guard_go_previous();
      ESP_LOGI(TAG, "the master says back to the previous firmware: %d", result);
      this->send_(this->build_(CMD_GO_PREVIOUS_REPLY, MODE_MAC, master, false, (const uint8_t *) &result, 1));
      if (result == 0) {
        delay(30);  // let the answer out
        App.safe_reboot();
      }
      break;
    case CMD_RESTART:
      ESP_LOGI(TAG, "the master says restart");
      delay(20);
      App.safe_reboot();
      break;
    default:
      break;
  }
}

void TileChain::follower_begin_update_(const uint8_t *payload, size_t n, const uint8_t *master) {
  if (n != 8)
    return;
  tile_upd_t update = {};
  int slot = tile_guard_slot();
  update.len = get_le32(payload);
  update.crc = get_le32(payload + 4);
  update.pos = this->id_->position();
  memcpy(update.mac, this->mac_, 6);
  memcpy(update.master, master, 6);
  // needs a whole image in the other slot and a kept build
  uint8_t answer = TILE_UPD_READY;
  if (slot < 0)
    answer = TILE_UPD_REFUSED_NO_SLOT;
  else if (tile_guard_image_len(slot ^ 1) == 0)
    answer = TILE_UPD_REFUSED_NO_FALLBACK;
  else if (update.len == 0 || update.len > TILE_UPD_MAX_IMAGE)
    answer = TILE_UPD_REFUSED_LENGTH;
  else if (!tile_guard_is_kept())
    answer = TILE_UPD_REFUSED_NOT_KEPT;
  this->send_(this->build_(TILE_UPD_CMD_BEGIN_REPLY, MODE_MAC, master, false, &answer, 1));
  ESP_LOGI(TAG, "firmware update offered by the master, %u bytes: %s", (unsigned) update.len,
           answer == TILE_UPD_READY ? "starting" : "refused");
  if (answer != TILE_UPD_READY)
    return;
  update.base = tile_guard_slot_base(slot);
  delay(30);  // let the answer out
  int rc = tile_chain_update_run(&update);  // returns only if nothing was erased
  ESP_LOGE(TAG, "firmware update ended without changing anything: %d", rc);
  App.safe_reboot();  // interrupts and watchdogs were off
}

}
}
