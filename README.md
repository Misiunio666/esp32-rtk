# ESP32 RTK receiver

Handheld high-precision GNSS receiver:

- An **ESP32** connects to a phone hotspot and runs an **NTRIP client**.
- RTCM3 corrections go over UART to a **Quectel LC29H(DA)** (Waveshare board), an L1/L5 RTK rover with 1 Hz output.
- Position, fix type and accuracy are shown on a small **SPI display**.
- A button press **records tracks** (raw NMEA) to an **SD card**.
- [tools/nmea2gpx.py](tools/nmea2gpx.py) converts the tracks to GPX/CSV.
- [tools/nmea_plot.py](tools/nmea_plot.py) plots a track with its accuracy and fix statistics ([example 1](docs/img/example_20261101_140851.png), [example 2](docs/img/example_20261101_152814.png)).

The default board is the **LilyGO TTGO T-TS V1.4** (classic ESP32, ST7735 128×160 display, three buttons, microSD slot), but it should be adaptable to any esp32 with wifi and uart. Display helps (you can see fix type, mode, stats) but is not necessary for operation, you will need a button to start/stop recording. Same reason for working SD card slot.

## Prototype

<p>
  <img src="docs/img/20261125_232846.jpg" width="400" alt="Closed prototype in a 3D-printed case, display and buttons on the front">
  <img src="docs/img/20261125_232942.jpg" width="400" alt="Open case: TTGO T-TS board beside the Waveshare LC29H(DA) HAT">
</p>

Left: the receiver in its 3D-printed case. Right: opened, with the TTGO T-TS (left) and the Waveshare LC29H(DA) HAT (right). Both were taken indoors with no antenna connected, hence `NO FIX`.

<p>
  <img src="docs/img/antenna-pole.jpg" height="220" alt="Antenna ground plane mounted on top of a broomstick">
  <img src="docs/img/antenna-top.jpg" height="220" alt="Patch antenna in a 3D-printed holder on the ground plane, seen from above">
  <img src="docs/img/antenna-mount.jpg" height="220" alt="3D-printed pole adapter under the ground plane">
</p>

The antenna used in the field: the patch antenna in a 3D-printed holder on a 177×145 mm aluminium plate (its ground plane), mounted on a 150 cm broomstick.

## What you need

- [LC29H (DA)](https://www.waveshare.com/lc29h-gps-hat.htm?sku=25279) module [LC29H chip](https://www.quectel.com/product/gnss-lc29h/); pay attention that it should be DA chip/module variant. And yes, this is raspberry pi hat, but we will be using it without raspberry pi. Buy the module with antenna.
- [TTGO T-TS V1.4](https://github.com/LilyGO/TTGO-TS) long discontinued; any classic ESP32 board with display and SD slot will do **WITH ADAPTATION**; I used this one as it was lying in my box with ESP32 boards with no use. Also display is not crucial.
- Power bank (enough for testing)
- Source of reliable RTK corrections, in Poland this is easy as those are public and free [ASG eupos](https://www.asgeupos.pl/) but you need to register; by default receiver is configured for Łódź (LODZ_RTCM_3_2). Commercial RTK solutions are also available AND you can make your own RTK base station (the LC29H (BS) module is precisely for that purpose) - this is not scope of this repo.
- Wifi with internet connectivity (2.4GHz band) - I use my phone as hotspot relying 5G and it works flawlessly.

## Wiring

Full wiring and data-flow reference with diagrams: [docs/data-connections.md](docs/data-connections.md).

### TTGO T-TS V1.4

[TTGO-TS github](https://github.com/LilyGO/TTGO-TS)

The display, buttons and SD slot are on the board. The GNSS receiver needs four wires from the board's pin header. Pin positions on both headers: [docs/ttgo-lc29h-wiring.md](docs/ttgo-lc29h-wiring.md).

| TTGO T-TS header | Waveshare LC29H HAT header | Carries |
|------------------|----------------------------|---------|
| IO32 (UART TX)   | pin 8 (Pi TXD), the module's RXD | RTCM corrections in |
| IO33 (UART RX)   | pin 10 (Pi RXD), the module's TXD | NMEA out |
| 5V               | pin 2                      | Power |
| GND              | pin 6                      | Ground |

On-board pins:

| Function | GPIO |
|----------|------|
| Display ST7735: SCLK / MOSI / CS / DC | 5 / 23 / 16 / 17. Reset goes to GPIO9, a flash pin, so the firmware uses a software reset. |
| SD slot (SPI mode, SPI3) | SCK 14, MOSI 15, MISO 2, CS 13. The slot doesn't answer in SDMMC mode. |
| Buttons, left / middle / right | 35 (record) / 34 / 39. Active low, external pull-ups on the board. |


Notes:
- **Logic levels:** the HAT's header UART is 3.3 V, so connect it directly. The Waveshare board needs 5 V power, under 40 mA (in case you want LiPo power: connecting the LiPo straight to 5V should be OK for testing, as the module's LDO converts it to 3.3 V, but use proper battery management (protection, charging, regulated supply) for anything beyond that). Also set its yellow UART jumper to **B** (header UART).
- **SD card:** cheap "Micro SD module" breakouts with a level-shifter chip are **SPI-only**. For those, select *SD card → SPI* in IDF menuconfig.
- **TTGO: remove the SD card before flashing.** Its data line is on GPIO2, a boot-mode pin, and an inserted card stops the chip entering download mode (`Wrong boot mode detected`). Normal booting with the card inserted works fine.
- **GPS Antenna:** use one that came with the module. This is patch antenna, so it **REQUIRES** a metal plane (at least 100x100mm) underneath. Also to get RTK fix you will need unobstructed sky view (no vegetation, no buildings close by (~10-15m))

## Configuration

The settings live in two places. Values in the SD card file override menuconfig.

1. **menuconfig:** `idf.py menuconfig` → *RTK receiver*. This holds the board choice, WiFi and NTRIP credentials, pins and display options.
   The committed `sdkconfig` is set up for the TTGO T-TS with empty WiFi and NTRIP credentials.
2. **`rtk.cfg` on the SD card root:** copy [rtk.cfg.example](rtk.cfg.example). It is read once at boot, so you can change caster or hotspot without reflashing.

NTRIP options:
- `ntrip_version = 1` is the safest choice. v2 (HTTP/1.1, including chunked transfer) is supported too.
- **GGA upload:** the last GGA with a valid fix is sent every `gga_interval` seconds. VRS and "nearest base" mountpoints need this, so a VRS stream only starts once the receiver has its first standalone fix.
- **Which mountpoint:** The LC29H tracks L1 + L5. In Poland, ASG-EUPOS offers free corrections after registration. `LODZ_RTCM_3_2`, a single station, is the example here: use it for tests, but expect much better results with a station near you (< 20 km). VRS mountpoints and GGA upload were never tested; be warned.

## Build & flash

Requires ESP-IDF ≥ 5.2. LVGL 9.3 and `esp_lvgl_port` are fetched by the component manager. The ST7735 driver is in [components/esp_lcd_st7735](components/esp_lcd_st7735).

```bash
. ~/esp/esp-idf/export.sh
idf.py menuconfig              # RTK receiver → WiFi / NTRIP
idf.py -p /dev/ttyUSB0 flash monitor
```

The console prints a status line every 5 s, so you can debug without the display.

## Using it
![screen](docs/img/screen-rtk-fixed-rec.png "Screen")

The screen shows, top to bottom:
- **Top bar:** WiFi signal as 5 bars, NTRIP status in the centre (`N1.2s` = age of the last correction data; `Nconn`, `Nwait`, `Nerr`, `Noff`, `N--` otherwise). The NTRIP label is green while corrections arrive on time (≤ 3 s old), yellow when they are late (3–10 s), orange while connecting or waiting (for WiFi or for the first data), and red on an error, when corrections are older than 10 s, or when no caster is configured, and `SD` on the right. The bars show 1–5 lit by signal strength, coloured red, orange, yellow or green, and dark grey when WiFi isn't connected. `SD` is green when the card is mounted and red when not.
- **Fix banner:** RTK FIXED (green), RTK FLOAT (orange), DGPS (olive), GPS (blue) or NO FIX (red). It reads NO DATA when the receiver has sent nothing for 3 s.
- **Position:** latitude/longitude (8 decimals ≈ 1 mm), and altitude above the geoid.
- **Accuracy:** `H` and `V` lines: the receiver's horizontal (2D) and vertical (down) error estimate from Quectel's `$PQTMEPE` message, in metres. The LC29H(DA) doesn't output GST.
- **Info line:** satellites, HDOP, and the age of corrections reported by the receiver.
- **Recording status.**
- **Button bar**: a label above each front button. The left one shows a red dot and REC, or a red square and STOP (in red) while recording. The middle and right buttons show `-` until they get a function. Turn it off under *Display → Show button labels*.

**Press on the record button** (TTGO: left button) starts or stops recording. The other two TTGO buttons have no function yet; presses are logged on the console.

Each recording creates `/sdcard/tracks/YYYYMMDD_HHMMSS.nmea`, named after the GNSS UTC time, or `trkNNNN.nmea` if no date is known yet. The receiver reports a placeholder date (6 Jan 1980) until it has decoded the time from satellites; that date is ignored.
- **File dates:** the ESP32 clock is set from GNSS (RMC) as soon as a real date arrives, and re-synced every 10 min, so the dates a PC shows for files on the card are correct. FAT stores local time; the time zone is *SD card → Time zone for file timestamps* (default Central European time with summer time). Files written before the first GNSS time still get 1 Jan 1980.
- **Contents:** every valid NMEA sentence the receiver outputs.
- **Power loss:** the file is synced every 5 s, so you lose at most ~5 s of data.

Convert on a PC:

```bash
tools/nmea2gpx.py 20261010_221300.nmea                    # GPX, all fixes
tools/nmea2gpx.py --min-quality fixed 20261010_221300.nmea # RTK-fixed points only
tools/nmea2gpx.py --csv 20261010_221300.nmea              # CSV incl. sigma lat/lon/alt
```

Plot a track and its statistics (needs matplotlib):

```bash
tools/nmea_plot.py 20261010_221300.nmea                   # -> 20261010_221300_stats.png
tools/nmea_plot.py --width-scale 10 20261010_221300.nmea  # exaggerate the accuracy corridor 10x
tools/nmea_plot.py --fixed-x10 20261010_221300.nmea       # only RTK fixed: corridor and line 10x wider
tools/nmea_plot.py --fixed-x100 20261010_221300.nmea      # ... 100x wider (--fixed-scale K for any factor)
tools/nmea_plot.py -o track.svg 20261010_221300.nmea      # vector output, zoom in on RTK fixed
tools/nmea_plot.py --svg *.nmea                           # SVG instead of PNG: <name>_stats.svg per file
tools/nmea_plot.py --show 20261010_221300.nmea            # interactive window
tools/nmea_plot.py --ellipsoidal 20261010_221300.nmea     # elevation profile in ellipsoidal height
tools/nmea_plot.py --basemap geoportal 20261010_221300.nmea  # aerial imagery on the overview (Poland)
tools/nmea_plot.py --basemap esri 20261010_221300.nmea       # ... worldwide
```
- **Map:** the track is drawn as a corridor ±σh wide, true to scale in metres and coloured by fix type (RTK fixed / float / GPS), with the centreline on top. RTK fixed errors are cm-sized, below PNG pixel size; in SVG/PDF output the RTK fixed centreline is 1 mm wide on the ground, so zooming in shows its corridor.
- **Elevation profile** (under the map): height above the geoid over time, with a ±σv band coloured by fix type. The x axis is the sample number if the file has no date. The y range follows the heights, so a wide GPS band doesn't flatten the profile.
- **Time panels:** σh, σv and satellites.
- **Overview:** the bare track, without the accuracy corridor.
- **Basemap** (`--basemap`, off by default): downloads aerial imagery and puts it under the overview map, so it needs a network connection and tells the imagery server where you were. [Geoportal](https://www.geoportal.gov.pl) covers Poland; `esri` uses Esri World Imagery, whose terms apply if you publish the picture. Imagery can be offset from the true position by more than the RTK error, so don't read centimetres off the map.
- **Summary:** epochs, share, median and 95th-percentile σh/σv per fix type, distance, and time to first RTK fix. It is shown under the map and printed to stdout.

Heights are in the caster's reference frame (ETRF2000 for ASG-EUPOS):
- GGA altitude is relative to the receiver's internal geoid model.
- `--ellipsoidal` gives ellipsoidal heights instead.

## License

[MIT](LICENSE). Dependencies fetched at build time keep their own licenses: ESP-IDF and `esp_lvgl_port` are Apache-2.0, LVGL is MIT.
