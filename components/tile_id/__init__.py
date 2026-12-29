"""Place in the chain from the ID lines. Uses LEDC low-speed channel 7, timer 3.
See devices/tile/README.md, "Tile order"."""
import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import text_sensor
from esphome.components.esp32 import include_builtin_idf_component
from esphome.const import CONF_ID

AUTO_LOAD = ["text_sensor"]
CONF_PINS = "pins"
CONF_STATUS = "status"
ns = cg.esphome_ns.namespace("tile_id")
TileId = ns.class_("TileId", cg.Component)

# Flash pins of this board. Driving one can brick the tile.
FLASH_PINS = (6, 9, 10, 11, 16, 17)


def not_a_flash_pin(value):
    if value in FLASH_PINS:
        raise cv.Invalid(f"GPIO{value} carries the flash chip on this board and must not be driven")
    return value


CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(): cv.declare_id(TileId),
        cv.Optional(CONF_PINS, default=[26, 27]): cv.All(
            [cv.All(cv.int_range(min=0, max=33), not_a_flash_pin)], cv.Length(min=2, max=2)
        ),
        cv.Optional(CONF_STATUS): text_sensor.text_sensor_schema(),
    }
).extend(cv.COMPONENT_SCHEMA)


async def to_code(config):
    include_builtin_idf_component("esp_driver_ledc")
    include_builtin_idf_component("esp_driver_gpio")
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    cg.add(var.set_pins(config[CONF_PINS][0], config[CONF_PINS][1]))
    if CONF_STATUS in config:
        cg.add(var.set_status_sensor(await text_sensor.new_text_sensor(config[CONF_STATUS])))
