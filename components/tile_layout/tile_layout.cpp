#include "tile_layout.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "esphome/core/log.h"

namespace esphome {
namespace tile_layout {
static const char *const TAG = "tile_layout";
static const uint32_t PREF_KEY = 0x7107A7E2u;
static const uint32_t COLOURS_PREF_KEY = 0x7107A7E3u;
static const uint32_t SAVE_MS = 5000;  // after the last change
static const uint32_t NUMBERS_MS = 20000;
static const char PATH[] = "/tile/layout";
static const size_t PATH_LEN = sizeof(PATH) - 1;

bool parse_positions(const char *text, int tiles, Positions *out) {
  for (int i = 0; i < 2 * tiles; i++) {
    if (*text < '0' || *text > '9')
      return false;
    char *end;
    unsigned long v = strtoul(text, &end, 10);
    if (v > MAX_POSITION || *end != (i == 2 * tiles - 1 ? '\0' : ','))
      return false;
    out->xy[i / 2][i % 2] = (uint8_t) v;
    text = end + 1;
  }
  return true;
}

bool parse_colours(const char *text, int tiles, Colours *out) {
  for (int t = 0; t < tiles; t++) {
    for (int i = 0; i < 6; i++, text++) {
      uint8_t v = parse_hex_char(*text);
      if (v > 15)
        return false;
      uint8_t &c = out->rgb[t][i / 2];
      c = c << 4 | v;
    }
    if (*text++ != (t == tiles - 1 ? '\0' : ','))
      return false;
  }
  return true;
}

// What the light reports for tile colours: about the first tile's colour, at full level. One channel
// is 255, the others end in hex 3, so the colour is known again when a Home Assistant scene sends it.
static Color light_colour(Color c) {
  uint32_t peak = std::max({c.r, c.g, c.b});
  bool full = false;
  for (uint8_t *v : {&c.r, &c.g, &c.b}) {
    if (*v == peak && !full) {
      *v = 255;
      full = true;
    } else {
      uint32_t level = peak ? *v * 255 / peak : 255;
      *v = std::min<uint32_t>((level + 5) / 16, 15) * 16 + 3;
    }
  }
  return c;
}

static bool is_light_colour(const Color &c) {
  int full = 0;
  for (uint8_t v : {c.r, c.g, c.b}) {
    if (v == 255) {
      full++;
    } else if ((v & 15) != 3) {
      return false;
    }
  }
  return full == 1;
}

static light::LightCall &set_colour(light::LightCall &call, const Color &c) {
  return call.set_rgb(c.r / 255.0f, c.g / 255.0f, c.b / 255.0f).set_color_brightness(1.0f);
}

void TileColoursEffect::start() {
  this->restart();
  this->layout_->panel()->set_still(true);
}

void TileColoursEffect::stop() {
  this->layout_->panel()->set_still(false);
  light::AddressableLightEffect::stop();
}

void TileColoursEffect::end_(uint32_t fade_ms) {
  // "no effect" takes no length of its own
  uint32_t usual = this->state_->get_default_transition_length();
  this->state_->set_default_transition_length(fade_ms);
  this->state_->make_call().set_effect(uint32_t{0}).perform();
  this->state_->set_default_transition_length(usual);
}

void TileColoursEffect::apply(light::AddressableLight &it, const Color &current_color) {
  bool changed = !this->first_ && current_color != this->before_ && this->state_->remote_values.is_on();
  if (changed) {
    uint32_t fade_ms = this->state_->is_transitioning() ? this->layout_->panel()->fade_ms() : 0;
    if (this->state_->is_transitioning() && fade_ms <= this->state_->get_flash_transition_length())
      return;  // a flash; the old colour comes back after it
    if (!is_light_colour(current_color)) {
      this->end_(fade_ms);
      return;
    }
  }
  if (this->first_ || changed) {
    this->first_ = false;
    this->drawn_ = -1.0f;
    it.set_effect_active(true);
    auto call = this->state_->make_call();
    set_colour(call, light_colour(this->layout_->colour(0))).set_transition_length(0).perform();
    this->before_ = light::color_from_light_color_values(this->state_->remote_values);
  } else if (!it.is_effect_active()) {
    it.set_effect_active(true);
    it.update_state(this->state_);  // the fade left full brightness set
    this->drawn_ = -1.0f;
  }
  float level = this->state_->current_values.get_brightness() * this->state_->current_values.get_state();
  if (level == this->drawn_)
    return;
  this->drawn_ = level;
  int per_tile = it.size() / this->layout_->tiles();
  for (int t = 0; t < this->layout_->tiles(); t++)
    it.range(t * per_tile, (t + 1) * per_tile) = this->layout_->colour(t);
  it.schedule_show();
}

void TileLayout::setup() {
  this->pref_ = global_preferences->make_preference<Positions>(PREF_KEY);
  Positions saved;
  if (this->pref_.load(&saved)) {
    bool ok = true;
    for (auto &p : saved.xy)
      ok = ok && p[0] <= MAX_POSITION && p[1] <= MAX_POSITION;
    if (ok)
      this->pos_ = saved;
  }
  this->colours_pref_ = global_preferences->make_preference<Colours>(COLOURS_PREF_KEY);
  Colours colours;
  if (this->colours_pref_.load(&colours))
    this->colours_ = colours;
  this->base_->add_handler(this);
}

void TileLayout::dump_config() {
  ESP_LOGCONFIG(TAG, "Tile layout, page at /:");
  for (int t = 0; t < this->panel_->tiles(); t++)
    ESP_LOGCONFIG(TAG, "  tile %d at %d, %d", t, this->x(t), this->y(t));
}

void TileLayout::loop() {
  light::LightState *light = this->effect_->get_light_state();
  if (!light->remote_values.is_on())
    return;
  this->last_ = light->get_current_effect_index();
  if (this->last_ == 0 || this->last_ == this->effect_->get_index())
    this->own_ = this->last_ != 0;
}

void TileLayout::save_(const Positions &p) {
  this->pos_ = p;
  this->pref_.save(&this->pos_);
  if (this->resting_) {
    this->set_timeout("layout", SAVE_MS, [this]() { this->store_(); });
  } else {
    this->store_();
  }
}

// at once, then not again for a while: flash wears
void TileLayout::store_() {
  if (!this->pref_.sync())
    ESP_LOGE(TAG, "layout not stored");
  this->resting_ = true;
  this->set_timeout("layout", SAVE_MS, [this]() { this->resting_ = false; });
}

void TileLayout::show_solid_(const Colours &c, bool fast) {
  auto call = this->effect_->get_light_state()->turn_on();
  set_colour(call, Color(c.rgb[0][0], c.rgb[0][1], c.rgb[0][2])).set_effect(uint32_t{0});
  if (fast)
    call.set_transition_length(0);
  call.perform();
}

void TileLayout::show_colours_(const Colours &c) {
  this->colours_ = c;
  this->effect_->restart();
  light::LightState *light = this->effect_->get_light_state();
  const auto &v = light->remote_values;
  if (!this->effect_->is_active() || !v.is_on() || v.get_brightness() == 0.0f)
    light->turn_on().set_effect(this->effect_->get_index()).perform();
  this->set_timeout("colours", SAVE_MS, [this]() {
    this->colours_pref_.save(&this->colours_);
    this->colours_pref_.sync();
  });
}

// What the page draws: on, brightness, effect, number of the effect "Tile colours", 1 on a driven
// follower, last effect and 1 for a colour per tile (both also while off), a colour per tile, the
// stored tile colours and, under an effect, every pixel with one digit per channel.
std::string TileLayout::live_() const {
  const light::LightState *light = this->effect_->get_light_state();
  const auto &v = light->remote_values;
  uint32_t effect = light->get_current_effect_index(), steady = this->effect_->get_index();
  int tiles = this->panel_->tiles();
  char text[96];
  std::string out;
  bool on = v.is_on(), pixels = effect != 0 && on;
  bool own = effect == steady || (this->own_ && (effect != 0 || !on));
  out.reserve(sizeof(text) + tiles * 18 + (pixels ? this->panel_->size() * 3 : 0));
  snprintf(text, sizeof(text), "{\"on\":%d,\"b\":%d,\"e\":%d,\"s\":%d,\"driven\":%d,\"l\":%d,\"t\":%d,\"c\":[", on,
           (int) (v.get_brightness() * 255.0f + 0.5f), (int) effect, (int) steady, this->panel_->driven(),
           (int) (on ? effect : this->last_), own);
  out += text;
  Color solid = light::color_from_light_color_values(v);
  for (bool stored : {false, true}) {
    for (int t = 0; t < tiles; t++) {
      Color c = own || stored ? this->colour(t) : solid;
      snprintf(text, sizeof(text), "%s\"%02x%02x%02x\"", t ? "," : "", c.r, c.g, c.b);
      out += text;
    }
    out += stored ? "],\"p\":\"" : "],\"k\":[";
  }
  if (pixels) {
    // get() divides by a brightness that the main loop may set to 0 meanwhile
    const uint32_t level = light::to_uint8_scale(light->current_values.get_brightness());
    for (int i = 0; i < this->panel_->size(); i++) {
      Color c = (*this->panel_)[i].get_raw();
      for (uint32_t k : {c.r, c.g, c.b})
        out += format_hex_char(level ? std::min<uint32_t>(k * 255 / level, 255) >> 4 : 0);
    }
  }
  out += "\"}";
  return out;
}

bool TileLayout::canHandle(AsyncWebServerRequest *request) const {
  char url[AsyncWebServerRequest::URL_BUF_SIZE];
  StringRef u = request->url_to(url);
  if (request->method() == HTTP_GET && u == "/")
    return !request->hasArg("settings");  // ESPHome's own page
  return strncmp(u.c_str(), PATH, PATH_LEN) == 0 && (u.c_str()[PATH_LEN] == '\0' || u.c_str()[PATH_LEN] == '/');
}

// Runs in the web server's task: changes go through defer(), where a newer one replaces a waiting one.
void TileLayout::handleRequest(AsyncWebServerRequest *request) {
  char url[AsyncWebServerRequest::URL_BUF_SIZE];
  request->url_to(url);
  const char *what = url[1] == '\0' ? "" : url + PATH_LEN;
  bool post = request->method() == HTTP_POST;
  int tiles = this->panel_->tiles();
  if (!post && *what == '\0') {
    AsyncWebServerResponse *r = request->beginResponse(200, "text/html", this->page_, this->page_len_);
    r->addHeader("Content-Encoding", "gzip");
    r->addHeader("X-Frame-Options", "SAMEORIGIN");
    request->send(r);
  } else if (!post && strcmp(what, "/tiles") == 0) {
    char text[MAX_TILES * 10 + 3];
    size_t n = 0;
    for (int t = 0; t < tiles; t++)
      n += snprintf(text + n, sizeof(text) - n, "%c[%d,%d]", t ? ',' : '[', this->x(t), this->y(t));
    snprintf(text + n, sizeof(text) - n, "]");
    request->send(200, "application/json", text);
  } else if (!post && strcmp(what, "/live") == 0) {
    request->send(200, "application/json", this->live_().c_str());
  } else if (post && this->panel_->driven()) {
    request->send(409, "text/plain", "not the first tile");
  } else if (post && strcmp(what, "/numbers") == 0) {
    uint32_t ms = request->hasArg("off") ? 0 : NUMBERS_MS;
    this->defer("numbers", [this, ms]() { this->panel_->show_numbers(ms); });
    request->send(200);
  } else if (post && strcmp(what, "/colours") == 0) {
    Colours c = this->colours_;
    if (!parse_colours(request->arg("colours").c_str(), tiles, &c)) {
      request->send(400, "text/plain", "bad colours");
      return;
    }
    this->defer("show", [this, c]() { this->show_colours_(c); });
    request->send(200);
  } else if (post && strcmp(what, "/colour") == 0) {  // one for all tiles
    Colours c;
    if (!parse_colours(request->arg("colour").c_str(), 1, &c)) {
      request->send(400, "text/plain", "bad colour");
      return;
    }
    bool fast = request->hasArg("fast");
    this->defer("show", [this, c, fast]() { this->show_solid_(c, fast); });
    request->send(200);
  } else if (post && strcmp(what, "/save") == 0) {
    Positions p = this->pos_;
    if (!parse_positions(request->arg("tiles").c_str(), tiles, &p)) {
      request->send(400, "text/plain", "bad positions");
      return;
    }
    this->defer("save", [this, p]() { this->save_(p); });
    request->send(200);
  } else {
    request->send(404);
  }
}

}
}
