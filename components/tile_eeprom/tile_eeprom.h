#pragma once
#include "esphome/components/i2c/i2c.h"
#include "esphome/core/component.h"

namespace esphome {
namespace tile_eeprom {
class TileEeprom : public Component, public i2c::I2CDevice {
 public:
  void set_size(uint32_t size) { this->size_ = size; }
  uint32_t get_size() const { return this->size_; }
  // False on a bus error.
  bool read_block(uint32_t offset, uint8_t *buffer, size_t length);

 protected:
  uint32_t size_{16384};
};

}
}
