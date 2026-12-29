#include "tile_backup.h"
#include "esphome/core/hal.h"
#include "esphome/core/log.h"
#include <cstdlib>
#include <cstring>
#include <memory>
#include "esp_flash.h"

namespace esphome {
namespace tile_backup {
static const char *const TAG = "tile_backup";
static const char PREFIX[] = "/tile/backup/";
static const uint32_t WINDOW_MS = 600000;                      // ten minutes
static const size_t FLASH_CHUNK = 16384, EEPROM_CHUNK = 1024;

void TileBackup::setup() { this->base_->add_handler(this); }

void TileBackup::dump_config() {
  ESP_LOGCONFIG(TAG, "Flash backup over the web port: only after it has been allowed");
}

void TileBackup::allow() {
  this->allowed_at_ = millis();
  this->allowed_once_ = true;
  // or the window would reopen when millis() wraps
  this->set_timeout("close", WINDOW_MS, [this]() { this->allowed_once_ = false; });
  ESP_LOGW(TAG, "flash and EEPROM may be read over the web port for the next 10 minutes");
}

bool TileBackup::allowed_() const { return this->allowed_once_ && millis() - this->allowed_at_ < WINDOW_MS; }

bool TileBackup::canHandle(AsyncWebServerRequest *request) const {
  char url[AsyncWebServerRequest::URL_BUF_SIZE];
  StringRef u = request->url_to(url);
  return u.size() > sizeof(PREFIX) - 1 && strncmp(u.c_str(), PREFIX, sizeof(PREFIX) - 1) == 0;
}

void TileBackup::handleRequest(AsyncWebServerRequest *request) {
  char url[AsyncWebServerRequest::URL_BUF_SIZE];
  StringRef u = request->url_to(url);
  const char *what = u.c_str() + sizeof(PREFIX) - 1;
  uint32_t flash_size = 0;
  esp_flash_get_size(nullptr, &flash_size);
#ifdef USE_TILE_EEPROM
  uint32_t eeprom_size = this->eeprom_ != nullptr ? this->eeprom_->get_size() : 0;
#else
  uint32_t eeprom_size = 0;
#endif
  if (strcmp(what, "info") == 0) {
    char text[128];
    uint8_t mac[6];
    get_mac_address_raw(mac);
    snprintf(text, sizeof(text), "mac=%02x%02x%02x%02x%02x%02x flash_size=%u eeprom_size=%u allowed=%d\n", mac[0],
             mac[1], mac[2], mac[3], mac[4], mac[5], (unsigned) flash_size, (unsigned) eeprom_size,
             this->allowed_() ? 1 : 0);
    request->send(200, "text/plain", text);
    return;
  }
  bool flash = strcmp(what, "flash") == 0, eeprom = strcmp(what, "eeprom") == 0;
  if (!flash && !eeprom) {
    request->send(404, "text/plain", "unknown\n");
    return;
  }
  if (!this->allowed_()) {
    request->send(403, "text/plain", "reading has not been allowed (see the tile_backup component)\n");
    return;
  }
  uint32_t off = strtoul(request->arg("off").c_str(), nullptr, 0);
  uint32_t len = strtoul(request->arg("len").c_str(), nullptr, 0);
  uint32_t total = flash ? flash_size : eeprom_size, most = flash ? FLASH_CHUNK : EEPROM_CHUNK;
  if (len == 0 || len > most || off >= total || len > total - off) {
    request->send(400, "text/plain", "bad range\n");
    return;
  }
  std::unique_ptr<uint8_t[]> buf(new (std::nothrow) uint8_t[len]);
  if (!buf) {
    request->send(500, "text/plain", "no memory\n");
    return;
  }
  bool ok = false;
  if (flash)
    ok = esp_flash_read(nullptr, buf.get(), off, len) == ESP_OK;
#ifdef USE_TILE_EEPROM
  else
    ok = this->eeprom_->read_block(off, buf.get(), len);
#endif
  if (!ok) {
    request->send(500, "text/plain", "read error\n");
    return;
  }
  request->send(request->beginResponse(200, "application/octet-stream", buf.get(), len));
}

}
}
