"""Chain bus of the LIFX Tile: master and follower. See devices/tile/README.md, "Chain"."""
import esphome.codegen as cg
import esphome.config_validation as cv
from esphome import automation
from esphome.components import button, switch, text_sensor
from esphome.components import tile_id as tile_id_component
from esphome.components.esp32 import add_idf_sdkconfig_option, include_builtin_idf_component
from esphome.const import (
    CONF_ID,
    CONF_TRIGGER_ID,
    ENTITY_CATEGORY_CONFIG,
    ENTITY_CATEGORY_DIAGNOSTIC,
)

AUTO_LOAD = ["button", "switch", "text_sensor"]
DEPENDENCIES = ["tile_id", "tile_guard"]

CONF_ID_LINES = "id_lines"
CONF_TX_PIN = "tx_pin"
CONF_RX_PIN = "rx_pin"
CONF_DIR_PIN = "dir_pin"
CONF_FOLLOWERS = "followers"
CONF_DISCOVER = "discover"
CONF_RESTART_FOLLOWERS = "restart_followers"
CONF_UPDATE_FOLLOWERS = "update_followers"
CONF_FOLLOWERS_WIFI = "followers_wifi"
CONF_FOLLOWERS_GUARD = "followers_guard"
CONF_FOLLOWERS_GO_PREVIOUS = "followers_go_previous"
CONF_LAST_TAP = "last_tap"
CONF_ON_TAP = "on_tap"

ns = cg.esphome_ns.namespace("tile_chain")
TileChain = ns.class_("TileChain", cg.Component)
ChainButton = ns.class_("ChainButton", button.Button)
ChainButtonAction = ChainButton.enum("Action")
ChainWifiSwitch = ns.class_("ChainWifiSwitch", switch.Switch)
TapTrigger = ns.class_("TapTrigger", automation.Trigger.template(cg.int_, cg.bool_))

BUTTONS = {
    CONF_DISCOVER: "DISCOVER",
    CONF_RESTART_FOLLOWERS: "RESTART_FOLLOWERS",
    CONF_UPDATE_FOLLOWERS: "UPDATE_FOLLOWERS",
    CONF_FOLLOWERS_GO_PREVIOUS: "FOLLOWERS_GO_PREVIOUS",
}

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(): cv.declare_id(TileChain),
        cv.Required(CONF_ID_LINES): cv.use_id(tile_id_component.TileId),
        # never a flash pin
        cv.Required(CONF_TX_PIN): cv.All(cv.int_range(min=0, max=33), tile_id_component.not_a_flash_pin),
        cv.Required(CONF_RX_PIN): cv.All(cv.int_range(min=0, max=39), tile_id_component.not_a_flash_pin),
        cv.Required(CONF_DIR_PIN): cv.All(cv.int_range(min=0, max=33), tile_id_component.not_a_flash_pin),
        # used on a master
        cv.Optional(CONF_FOLLOWERS): text_sensor.text_sensor_schema(),
        cv.Optional(CONF_DISCOVER): button.button_schema(ChainButton, entity_category=ENTITY_CATEGORY_DIAGNOSTIC),
        cv.Optional(CONF_RESTART_FOLLOWERS): button.button_schema(ChainButton, entity_category=ENTITY_CATEGORY_CONFIG),
        cv.Optional(CONF_UPDATE_FOLLOWERS): button.button_schema(ChainButton, entity_category=ENTITY_CATEGORY_CONFIG),
        cv.Optional(CONF_FOLLOWERS_WIFI): switch.switch_schema(
            ChainWifiSwitch, default_restore_mode="RESTORE_DEFAULT_ON", entity_category=ENTITY_CATEGORY_CONFIG
        ),
        cv.Optional(CONF_FOLLOWERS_GUARD): text_sensor.text_sensor_schema(entity_category=ENTITY_CATEGORY_DIAGNOSTIC),
        cv.Optional(CONF_FOLLOWERS_GO_PREVIOUS): button.button_schema(
            ChainButton, entity_category=ENTITY_CATEGORY_CONFIG
        ),
        cv.Optional(CONF_LAST_TAP): text_sensor.text_sensor_schema(),
        cv.Optional(CONF_ON_TAP): automation.validate_automation(
            {cv.GenerateID(CONF_TRIGGER_ID): cv.declare_id(TapTrigger)}
        ),
    }
).extend(cv.COMPONENT_SCHEMA)


async def to_code(config):
    for component in ("esp_driver_uart", "esp_driver_gpio", "spi_flash", "esp_rom"):
        include_builtin_idf_component(component)
    # receive interrupt must run during flash operations
    add_idf_sdkconfig_option("CONFIG_UART_ISR_IN_IRAM", True)
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    cg.add(var.set_pins(config[CONF_TX_PIN], config[CONF_RX_PIN], config[CONF_DIR_PIN]))
    cg.add(var.set_id_lines(await cg.get_variable(config[CONF_ID_LINES])))
    for key, action in BUTTONS.items():
        if key in config:
            btn = await button.new_button(config[key])
            cg.add(btn.set_parent(var))
            cg.add(btn.set_action(getattr(ChainButtonAction, action)))
    if CONF_FOLLOWERS in config:
        cg.add(var.set_tiles_sensor(await text_sensor.new_text_sensor(config[CONF_FOLLOWERS])))
    if CONF_FOLLOWERS_GUARD in config:
        cg.add(var.set_guard_sensor(await text_sensor.new_text_sensor(config[CONF_FOLLOWERS_GUARD])))
    if CONF_LAST_TAP in config:
        cg.add(var.set_tap_sensor(await text_sensor.new_text_sensor(config[CONF_LAST_TAP])))
    if CONF_FOLLOWERS_WIFI in config:
        sw = await switch.new_switch(config[CONF_FOLLOWERS_WIFI])
        cg.add(sw.set_parent(var))
        cg.add(var.set_wifi_switch(sw))
    for conf in config.get(CONF_ON_TAP, []):
        trigger = cg.new_Pvariable(conf[CONF_TRIGGER_ID], var)
        await automation.build_automation(trigger, [(cg.int_, "tile"), (cg.bool_, "double_tap")], conf)
