"""Read-only copy of flash and EEPROM over the web port, for ten minutes after allow().
The data holds secrets: call allow() only from an encrypted API action."""
import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import tile_eeprom, web_server_base
from esphome.components.web_server_base import CONF_WEB_SERVER_BASE_ID
from esphome.const import CONF_ID

AUTO_LOAD = ["web_server_base"]
CONF_EEPROM_ID = "eeprom_id"

ns = cg.esphome_ns.namespace("tile_backup")
TileBackup = ns.class_("TileBackup", cg.Component)

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(): cv.declare_id(TileBackup),
        cv.GenerateID(CONF_WEB_SERVER_BASE_ID): cv.use_id(web_server_base.WebServerBase),
        cv.Optional(CONF_EEPROM_ID): cv.use_id(tile_eeprom.TileEeprom),
    }
).extend(cv.COMPONENT_SCHEMA)


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    cg.add(var.set_base(await cg.get_variable(config[CONF_WEB_SERVER_BASE_ID])))
    if CONF_EEPROM_ID in config:
        cg.add(var.set_eeprom(await cg.get_variable(config[CONF_EEPROM_ID])))
