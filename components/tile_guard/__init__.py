"""Boot guard, full resets and private NVS for the LIFX Tile. See devices/tile/README.md, "Boot guard"."""
import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import button, text_sensor
from esphome.const import CONF_ID, ENTITY_CATEGORY_CONFIG, ENTITY_CATEGORY_DIAGNOSTIC
from esphome.components.esp32 import add_idf_sdkconfig_option

AUTO_LOAD = ["button", "text_sensor"]
CONF_KEEP = "keep"
CONF_GO_PREVIOUS = "go_previous"
CONF_STATUS = "status"
CONF_AUTO_KEEP = "auto_keep"
CONF_ERASE_WHEN_REPLACED = "erase_data_when_replaced"
CONF_LOCK_MAP, CONF_LOCKS = "lock_map", "locks"

tile_guard_ns = cg.esphome_ns.namespace("tile_guard")
TileGuard = tile_guard_ns.class_("TileGuard", cg.Component)
KeepButton = tile_guard_ns.class_("KeepButton", button.Button)
GoPreviousButton = tile_guard_ns.class_("GoPreviousButton", button.Button)
LockMapButton = tile_guard_ns.class_("LockMapButton", button.Button)

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(): cv.declare_id(TileGuard),
        cv.Optional(CONF_KEEP): button.button_schema(KeepButton, entity_category=ENTITY_CATEGORY_CONFIG),
        cv.Optional(CONF_GO_PREVIOUS): button.button_schema(
            GoPreviousButton, entity_category=ENTITY_CATEGORY_CONFIG
        ),
        cv.Optional(CONF_STATUS): text_sensor.text_sensor_schema(entity_category=ENTITY_CATEGORY_DIAGNOSTIC),
        # after this long with network
        cv.Optional(CONF_AUTO_KEEP): cv.positive_time_period_milliseconds,
        # on handing over to another firmware
        cv.Optional(CONF_ERASE_WHEN_REPLACED, default=False): cv.boolean,
        # read only
        cv.Optional(CONF_LOCK_MAP): button.button_schema(LockMapButton, entity_category=ENTITY_CATEGORY_DIAGNOSTIC),
        cv.Optional(CONF_LOCKS): text_sensor.text_sensor_schema(entity_category=ENTITY_CATEGORY_DIAGNOSTIC),
    }
).extend(cv.COMPONENT_SCHEMA)

WRAPS = ["esp_restart_noos", "esp_restart_noos_dig",
         "nvs_flash_init", "nvs_flash_deinit", "nvs_flash_erase", "nvs_open"]


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    for key in (CONF_KEEP, CONF_GO_PREVIOUS):
        if key in config:
            b = await button.new_button(config[key])
            cg.add(b.set_parent(var))
    if CONF_STATUS in config:
        t = await text_sensor.new_text_sensor(config[CONF_STATUS])
        cg.add(var.set_status_sensor(t))
    if CONF_LOCK_MAP in config:
        b = await button.new_button(config[CONF_LOCK_MAP])
        cg.add(b.set_parent(var))
    if CONF_LOCKS in config:
        cg.add(var.set_locks_sensor(await text_sensor.new_text_sensor(config[CONF_LOCKS])))
    cg.add(var.set_erase_when_replaced(config[CONF_ERASE_WHEN_REPLACED]))
    if CONF_AUTO_KEEP in config:
        cg.add(var.set_auto_keep(config[CONF_AUTO_KEEP]))
    for w in WRAPS:
        cg.add_build_flag(f"-Wl,--wrap={w}")
    add_idf_sdkconfig_option("CONFIG_APP_COMPATIBLE_PRE_V3_1_BOOTLOADERS", True)
    add_idf_sdkconfig_option("CONFIG_APP_COMPATIBLE_PRE_V2_1_BOOTLOADERS", True)
    add_idf_sdkconfig_option("CONFIG_ESP32_REV_MIN_0", True)
    add_idf_sdkconfig_option("CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE", False)
    add_idf_sdkconfig_option("CONFIG_ESP_SYSTEM_ESP32_SRAM1_REGION_AS_IRAM", False)
    add_idf_sdkconfig_option("CONFIG_SPI_FLASH_DANGEROUS_WRITE_ALLOWED", True)
    add_idf_sdkconfig_option("CONFIG_ESP_PHY_INIT_DATA_IN_PARTITION", False)
