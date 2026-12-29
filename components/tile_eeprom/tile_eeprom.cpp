#include "tile_eeprom.h"

namespace esphome {
namespace tile_eeprom {
static const size_t READ_CHUNK = 32;

bool TileEeprom::read_block(uint32_t offset, uint8_t *buffer, size_t length) {
  for (size_t done = 0; done < length; done += READ_CHUNK) {
    uint32_t at = offset + done;
    uint8_t addr[2] = {(uint8_t) (at >> 8), (uint8_t) at};
    size_t part = length - done < READ_CHUNK ? length - done : READ_CHUNK;
    if (this->write_read(addr, 2, buffer + done, part) != i2c::ERROR_OK)
      return false;
  }
  return true;
}

}
}
