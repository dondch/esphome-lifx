"""Read-only access to the settings EEPROM, for tile_backup."""
import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import i2c
from esphome.const import CONF_ID, CONF_SIZE

DEPENDENCIES = ["i2c"]
ns = cg.esphome_ns.namespace("tile_eeprom")
TileEeprom = ns.class_("TileEeprom", cg.Component, i2c.I2CDevice)

CONFIG_SCHEMA = (
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(TileEeprom),
            cv.Optional(CONF_SIZE, default=16384): cv.int_range(min=32, max=65536),
        }
    )
    .extend(cv.COMPONENT_SCHEMA)
    .extend(i2c.i2c_device_schema(0x50))
)


async def to_code(config):
    cg.add_define("USE_TILE_EEPROM")
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    await i2c.register_i2c_device(var, config)
    cg.add(var.set_size(config[CONF_SIZE]))
