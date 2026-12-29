#pragma once
#include "esphome/components/web_server_base/web_server_base.h"
#include "esphome/core/component.h"
#include "esphome/core/defines.h"
#include "esphome/core/helpers.h"
#ifdef USE_TILE_EEPROM
#include "esphome/components/tile_eeprom/tile_eeprom.h"
#endif

namespace esphome {
namespace tile_backup {
class TileBackup : public Component, public AsyncWebHandler {
 public:
  void setup() override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::WIFI - 1.0f; }
  void set_base(web_server_base::WebServerBase *b) { this->base_ = b; }
#ifdef USE_TILE_EEPROM
  void set_eeprom(tile_eeprom::TileEeprom *e) { this->eeprom_ = e; }
#endif
  // Opens the ten-minute window.
  void allow();
  bool canHandle(AsyncWebServerRequest *request) const override;
  void handleRequest(AsyncWebServerRequest *request) override;

 protected:
  bool allowed_() const;
  web_server_base::WebServerBase *base_{nullptr};
#ifdef USE_TILE_EEPROM
  tile_eeprom::TileEeprom *eeprom_{nullptr};
#endif
  uint32_t allowed_at_{0};
  bool allowed_once_{false};
};

}
}
