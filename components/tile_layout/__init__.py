"""The main page at /, where the tiles hang, and one steady colour per tile."""
import gzip
from pathlib import Path

import esphome.codegen as cg
import esphome.config_validation as cv
import esphome.final_validate as fv
from esphome.components import web_server_base
from esphome.components.light.effects import register_addressable_effect
from esphome.components.light.types import AddressableLightEffect
from esphome.components.tile_led.light import TileLedLight
from esphome.components.web_server_base import CONF_WEB_SERVER_BASE_ID
from esphome.const import CONF_EFFECTS, CONF_ID, CONF_NAME, CONF_RAW_DATA_ID
from esphome.core import HexInt

DEPENDENCIES = ["light", "web_server"]
AUTO_LOAD = ["web_server_base"]
CONF_PANEL_ID = "panel_id"
CONF_LAYOUT_ID = "layout_id"
EFFECT = "tile_colours"

ns = cg.esphome_ns.namespace("tile_layout")
TileLayout = ns.class_("TileLayout", cg.Component)
TileColoursEffect = ns.class_("TileColoursEffect", AddressableLightEffect)

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(): cv.declare_id(TileLayout),
        cv.GenerateID(CONF_PANEL_ID): cv.use_id(TileLedLight),
        cv.GenerateID(CONF_WEB_SERVER_BASE_ID): cv.use_id(web_server_base.WebServerBase),
        cv.GenerateID(CONF_RAW_DATA_ID): cv.declare_id(cg.uint8),
    }
).extend(cv.COMPONENT_SCHEMA)


def _needs_effect(config):
    lights = fv.full_config.get().get("light", [])
    if not any(EFFECT in effect for light in lights for effect in light.get(CONF_EFFECTS, [])):
        raise cv.Invalid(f"The light needs the effect '{EFFECT}:'")
    return config


FINAL_VALIDATE_SCHEMA = _needs_effect


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    cg.add(var.set_panel(await cg.get_variable(config[CONF_PANEL_ID])))
    cg.add(var.set_base(await cg.get_variable(config[CONF_WEB_SERVER_BASE_ID])))
    page = gzip.compress((Path(__file__).parent / "page.html").read_bytes(), mtime=0)
    data = cg.progmem_array(config[CONF_RAW_DATA_ID], [HexInt(b) for b in page])
    cg.add(var.set_page(data, len(page)))


@register_addressable_effect(
    EFFECT, TileColoursEffect, "Tile colours", {cv.GenerateID(CONF_LAYOUT_ID): cv.use_id(TileLayout)}
)
async def tile_colours_to_code(config, effect_id):
    var = cg.new_Pvariable(effect_id, config[CONF_NAME])
    layout = await cg.get_variable(config[CONF_LAYOUT_ID])
    cg.add(var.set_layout(layout))
    cg.add(layout.set_effect(var))
    return var
