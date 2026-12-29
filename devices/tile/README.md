# LIFX Tile

The first tile of a chain is the master. It is on Wi-Fi and shows up in Home Assistant as one light
for the whole chain. The other tiles follow it over the cable. All tiles run the same image.

Works: light and effects, automatic rotation, taps, updates over Wi-Fi and over the cable.

The master's web page, `http://<address>/`, sets the colour of all tiles or a single one, starts effects and
stores how the tiles hang. It expects the light to be called "Tile". An older configuration needs
`tile_layout:` and the light effect `tile_colours:` for it.

All other buttons and settings, such as "Keep this firmware", are on ESPHome's own page, behind
"All settings" (`/?settings=1`).

Not supported: HomeKit, the LIFX app, more than five tiles in a chain.

## Updating

```
esphome upload lifx-tile.yaml
```

A new build runs on trial. Press "Keep this firmware", or leave it on the network for five minutes.
A restart before that brings the previous build back.

Update the master first and keep it, then press "Chain update tiles" for the others. Before the
first cable update, install this firmware once over Wi-Fi on every follower, so that both of its
slots hold it.

If a cable update breaks off midway, the follower goes back to its previous build and refuses further cable
updates. Turn on "Wi-Fi on chained tiles" and update that tile over Wi-Fi.

## Boot guard

The tile has two app slots. An update goes into the slot that is not running.

- A build on trial starts once. The next start uses the other slot, unless the build was kept.
- Five starts in a row shorter than 20 seconds switch a kept build to the other slot.
- "Back to previous firmware" does the same by hand.

It cannot help when a build crashes before the guard runs, has no `tile_guard`, or when the other
slot holds no working image.

## Chain

### Tile order

Each tile finds its place from the frequency on its ID line. The tile at the power supply sees about
50 Hz and becomes the master. It sends 150 Hz to the second tile, which sends 190 Hz to the third,
and so on.

### Bus

RS-485, half duplex, 4 Mbaud. Only the master starts an exchange. Little endian:

```
DD CC BB AA | u16 length | u16 ~length | version 1 | reply wanted | u16 sequence
command | address mode (1 all, 2 position, 3 MAC) | destination[6] | source[6]
payload | CRC-32 | EF BE AD DE
```

| command | |
|---|---|
| 0x40, 0x41 | hello with settings, answer |
| 0x42 | 64 pixels, RGB |
| 0x43 | show |
| 0x44 to 0x4A | firmware update |
| 0x4B, 0x4C | back to previous firmware |
| 0x4D, 0x4E | taps |
| 0x4F | restart |

### Wi-Fi on followers

"Wi-Fi on chained tiles" switches the followers' Wi-Fi. A follower turns it back on by itself when it
has not heard its master for a minute.

## Security

- `ota_password` or `api_key` is enough to install firmware. Keep both secret.
- The web page has no login. Anybody on the network can use its buttons. Add `auth:` under
  `web_server:` if that matters.

## Hardware

| | |
|---|---|
| processor | ESP32-D0WDQ6, 2 MB flash |
| flash pins | 6, 9, 10, 11, 16, 17. Never use them for anything else |
| LED drivers | 12 x MY9262: data 19, clock 23, read-back 22, latch 5, grayscale clock 18, enable 2 |
| accelerometer | MSA301, I2C 0x26: SDA 33, SCL 32, interrupt 35 |
| EEPROM | 16 KB, I2C 0x50: SDA 4, SCL 0. Read only |
| chain bus | receive 34, transmit 8, direction 25 |
| ID lines | 26, 27 |

## Flash

The bootloader and partition table are the tile's own and are never written. Do not set
`allow_partition_access` under `ota:`. An image can be up to 983,040 bytes.

| | offset | size |
|---|---|---|
| otadata | 0xD000 | 0x2000 |
| ota_0 | 0x10000 | 0xF0000 |
| ota_1 | 0x100000 | 0xF0000 |
| nvs (not used) | 0x1F0000 | 0x8000 |
| oem (read only) | 0x1F8000 | 0x1000 |
| misc1 (guard and settings) | 0x1F9000 | 0x7000 |
