import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import light, select, sensor, text_sensor, tile_chain
from esphome.components.esp32 import include_builtin_idf_component
from esphome.const import CONF_OUTPUT_ID

DEPENDENCIES = ["esp32", "tile_chain"]
AUTO_LOAD = ["select", "sensor", "text_sensor"]

# power units
CONF_POWER_BUDGET = "power_budget"
MAX_POWER_BUDGET = 1150
# white mix for R = G = B
CONF_WHITE_TEMPERATURE = "white_temperature"
# 64 pixels each, in chain order
CONF_TILES = "tiles"
MAX_TILES = 5
CONF_CHAIN_ID = "chain_id"
# Positive: up_axis with the sockets down, cw_axis after a quarter turn clockwise.
CONF_ACCEL_X = "accel_x"
CONF_ACCEL_Y = "accel_y"
CONF_UP_AXIS = "up_axis"
CONF_CW_AXIS = "cw_axis"
CONF_ROTATION = "rotation"  # one select per tile
CONF_ROTATION_STATUS = "rotation_status"
AXES = {"+x": 0, "-x": 1, "+y": 2, "-y": 3}
ROTATION_OPTIONS = ["Auto", "0", "90", "180", "270"]

tile_led_ns = cg.esphome_ns.namespace("tile_led")
TileLedLight = tile_led_ns.class_("TileLedLight", light.AddressableLight)
TileRotationSelect = tile_led_ns.class_("TileRotationSelect", select.Select)

CONFIG_SCHEMA = light.ADDRESSABLE_LIGHT_SCHEMA.extend(
    {
        cv.GenerateID(CONF_OUTPUT_ID): cv.declare_id(TileLedLight),
        cv.Optional(CONF_POWER_BUDGET, default=MAX_POWER_BUDGET): cv.float_range(min=0, max=MAX_POWER_BUDGET),
        cv.Optional(CONF_WHITE_TEMPERATURE, default=6500): cv.int_range(min=1500, max=9000),
        cv.Optional(CONF_TILES, default=1): cv.int_range(min=1, max=MAX_TILES),
        cv.Optional(CONF_CHAIN_ID): cv.use_id(tile_chain.TileChain),
        cv.Optional(CONF_ACCEL_X): cv.use_id(sensor.Sensor),
        cv.Optional(CONF_ACCEL_Y): cv.use_id(sensor.Sensor),
        cv.Optional(CONF_UP_AXIS, default="-x"): cv.one_of(*AXES, lower=True),
        cv.Optional(CONF_CW_AXIS, default="+y"): cv.one_of(*AXES, lower=True),
        cv.Optional(CONF_ROTATION): cv.All(
            cv.ensure_list(select.select_schema(TileRotationSelect)), cv.Length(max=MAX_TILES)
        ),
        cv.Optional(CONF_ROTATION_STATUS): text_sensor.text_sensor_schema(),
    }
).extend(cv.COMPONENT_SCHEMA)


async def to_code(config):
    include_builtin_idf_component("esp_driver_ledc")
    include_builtin_idf_component("esp_driver_spi")
    include_builtin_idf_component("esp_driver_gpio")
    var = cg.new_Pvariable(config[CONF_OUTPUT_ID])
    await light.register_light(var, config)
    await cg.register_component(var, config)
    cg.add(var.set_power_budget(config[CONF_POWER_BUDGET]))
    cg.add(var.set_white_temperature(config[CONF_WHITE_TEMPERATURE]))
    cg.add(var.set_tiles(config[CONF_TILES]))
    if CONF_CHAIN_ID in config:
        cg.add(var.set_chain(await cg.get_variable(config[CONF_CHAIN_ID])))
    if CONF_ACCEL_X in config and CONF_ACCEL_Y in config:
        cg.add(
            var.set_accel(
                await cg.get_variable(config[CONF_ACCEL_X]),
                await cg.get_variable(config[CONF_ACCEL_Y]),
                AXES[config[CONF_UP_AXIS]],
                AXES[config[CONF_CW_AXIS]],
            )
        )
    for t, conf in enumerate(config.get(CONF_ROTATION, [])):
        sel = await select.new_select(conf, options=ROTATION_OPTIONS)
        cg.add(sel.set_parent(var))
        cg.add(sel.set_tile(t))
        cg.add(var.set_rotation_select(t, sel))
    if CONF_ROTATION_STATUS in config:
        cg.add(var.set_rotation_status(await text_sensor.new_text_sensor(config[CONF_ROTATION_STATUS])))
