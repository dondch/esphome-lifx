# esphome-lifx

ESPHome firmware for LIFX hardware. Works locally with Home Assistant, no LIFX cloud.

Supported so far: [LIFX Tile](devices/tile/README.md). Experimental.

Not affiliated with LIFX.

## Warning

- A Tile has no accessible serial port. If a build does not start, the tile has to be opened and
  soldered.
- There is no installer here for the first image, and no way back to the LIFX firmware.
- Never install a build without `tile_guard`, and leave the `esp32:` section as it is.

## Build

Needs ESPHome 2026.12 or later.

```
cd devices/tile
cp secrets.example.yaml secrets.yaml      # fill it in
esphome compile lifx-tile.yaml
```

Warnings about `safe_mode`, the OTA password and `flash_mode` are normal.

Without a checkout, copy `lifx-tile.yaml` and `partitions.csv` and use:

```yaml
external_components:
  - source: github://dondch/esphome-lifx
```

## Components

| | |
|---|---|
| `tile_guard` | falls back to the previous build when a new one fails |
| `tile_led` | LED panel |
| `tile_id` | position in the chain |
| `tile_chain` | pictures, taps and updates over the chain cable |
| `tile_layout` | web page: colours, effects and the arrangement of the tiles |
| `tile_backup` | download of flash and EEPROM |
| `tile_eeprom` | reads the settings EEPROM |

Tests for the boot guard: `cd tests/guard && make test`

## Licence

[MIT](LICENSE). Built images include ESPHome and fall under GPL-3.0.
