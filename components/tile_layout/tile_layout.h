#pragma once
#include "esphome/components/light/addressable_light_effect.h"
#include "esphome/components/tile_led/tile_led_light.h"
#include "esphome/components/web_server_base/web_server_base.h"
#include "esphome/core/component.h"
#include "esphome/core/preferences.h"

namespace esphome {
namespace tile_layout {
static constexpr int MAX_TILES = 5;
static constexpr int MAX_POSITION = 120;

// Top left corner of each upright tile, in LED pixels.
struct Positions {
  uint8_t xy[MAX_TILES][2];
};

struct Colours {
  uint8_t rgb[MAX_TILES][3];
};

// "x,y,x,y,..." for exactly this many tiles
bool parse_positions(const char *text, int tiles, Positions *out);
// "rrggbb,rrggbb,..." for exactly this many tiles
bool parse_colours(const char *text, int tiles, Colours *out);

class TileLayout;

// One steady colour per tile, until the light gets another colour.
class TileColoursEffect final : public light::AddressableLightEffect {
 public:
  explicit TileColoursEffect(const char *name) : AddressableLightEffect(name) {}
  void set_layout(TileLayout *l) { this->layout_ = l; }
  void start() override;
  void stop() override;
  void apply(light::AddressableLight &it, const Color &current_color) override;
  // the colours have changed
  void restart() { this->first_ = true; }

 protected:
  void end_(uint32_t fade_ms);

  TileLayout *layout_{nullptr};
  Color before_;                                    // the light's own colour
  float drawn_{-1.0f};                              // brightness of the picture sent
  bool first_{true};
};

class TileLayout final : public Component, public AsyncWebHandler {
 public:
  void setup() override;
  void loop() override;
  void dump_config() override;
  // before web_server: the first handler gets "/"
  float get_setup_priority() const override { return setup_priority::WIFI - 0.5f; }
  void set_panel(tile_led::TileLedLight *p) { this->panel_ = p; }
  tile_led::TileLedLight *panel() const { return this->panel_; }
  void set_base(web_server_base::WebServerBase *b) { this->base_ = b; }
  void set_page(const uint8_t *data, size_t len) {
    this->page_ = data;
    this->page_len_ = len;
  }
  void set_effect(TileColoursEffect *e) { this->effect_ = e; }
  int tiles() const { return this->panel_->tiles(); }
  // for effects; tile 0 is the master
  int x(int tile) const { return this->pos_.xy[tile][0]; }
  int y(int tile) const { return this->pos_.xy[tile][1]; }
  Color colour(int tile) const {
    const uint8_t *c = this->colours_.rgb[tile];
    return Color(c[0], c[1], c[2]);
  }

  bool canHandle(AsyncWebServerRequest *request) const override;
  void handleRequest(AsyncWebServerRequest *request) override;

 protected:
  void save_(const Positions &p);
  void store_();
  void show_colours_(const Colours &c);
  void show_solid_(const Colours &c, bool fast);
  std::string live_() const;

  tile_led::TileLedLight *panel_{nullptr};
  web_server_base::WebServerBase *base_{nullptr};
  TileColoursEffect *effect_{nullptr};
  const uint8_t *page_{nullptr};
  size_t page_len_{0};
  Positions pos_{{{0, 0}, {8, 0}, {16, 0}, {24, 0}, {32, 0}}};  // a row
  Colours colours_{{{255, 173, 35}, {255, 173, 35}, {255, 173, 35}, {255, 173, 35}, {255, 173, 35}}};  // 3000 K
  ESPPreferenceObject pref_, colours_pref_;
  bool resting_{false};                             // the layout was stored just now
  // while the light was last on
  bool own_{false};                                 // a colour per tile, not one for all
  uint32_t last_{0};                                // effect
};

}
}
