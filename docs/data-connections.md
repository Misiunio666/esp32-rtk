# ESP32 RTK Receiver – Data Connections

## Overview

The ESP32 is the hub. It fetches corrections over the phone hotspot and forwards them to the LC29H over UART. It then sends the resulting fixes to the display and the SD card.

![Data paths: 1 network link, 4 local links](img/data-paths.svg)

Corrections come in from the top. Fixes go back up to the caster as GGA, and down to the display and SD card. On the TTGO T-TS the display, SD slot and buttons are on the board, so the GNSS receiver is the only external wiring.

## Network: phone hotspot to NTRIP caster

The device has one external connection: a plain TCP session to the NTRIP caster, routed through the phone hotspot. Corrections flow down continuously; one GGA position line goes up every 10s (default, can be set to 0 to stop).

| Hop | Transport | Direction | Carries |
| --- | --- | --- | --- |
| ESP32 to phone | WiFi station, 2.4 GHz only, WPA2/WPA3 | both | IP traffic to the internet |
| ESP32 to caster | TCP, port 2101 by default, unencrypted | up | HTTP `GET /<mountpoint>` with Basic auth, once per connection |
| Caster to ESP32 | same TCP session | down | RTCM 3 stream, roughly 0.5–2 kB/s depending on mountpoint (approximate) |
| ESP32 to caster | same TCP session | up | Last `$GPGGA` with a valid fix, every `gga_interval` s (default 10) |

**Protocol details**

- **NTRIP v1 (default):** request is HTTP/1.0; caster answers `ICY 200 OK` and starts streaming.
- **NTRIP v2:** request is HTTP/1.1 with `Ntrip-Version: Ntrip/2.0`; the answer is `HTTP/1.1 200`, possibly with chunked transfer, which the firmware decodes.
- **Error answers:** `401` means a wrong user or password. A `SOURCETABLE` answer means the mountpoint does not exist.
- **VRS mountpoints** start sending only after they receive the first GGA, so corrections begin once the receiver has a standalone fix. **NOT TESTED**

**Recovery behaviour**

- WiFi: retries every 3 s, indefinitely.
- NTRIP: reconnects when the socket closes, WiFi drops, or no data arrives for 30 s. Backoff grows from 2 s to 30 s and resets after a session that delivered data.

**Configuration keys** (menuconfig, or `rtk.cfg` on the SD card, which wins): `wifi_ssid`, `wifi_pass`, `ntrip_host`, `ntrip_port`, `ntrip_mount`, `ntrip_user`, `ntrip_pass`, `ntrip_version`, `gga_interval`.

NTRIP credentials travel in clear text, as with any standard NTRIP client.

## GNSS link: ESP32 to LC29H(DA)

UART carries RTCM corrections into the receiver and NMEA out of it: UART1, 115200 baud, 8N1, no flow control, 3.3 V logic.

![TTGO T-TS V1.4 to LC29H(DA) HAT wiring: 4 wires](img/gnss-wiring.svg)

The header pin names on the HAT are from the Raspberry Pi's side. Pin 8 is the Pi's TXD, so it feeds the module's RXD; pin 10 is the Pi's RXD, fed by the module's TXD. The ESP32 takes the Pi's place, so its TX goes to pin 8 and its RX to pin 10. Header pins 1 and 17 (3.3 V) are not connected on the HAT, which runs from 5 V alone. Pin-by-pin positions on both headers: [ttgo-lc29h-wiring.md](ttgo-lc29h-wiring.md).

| Signal | TTGO T-TS header | ESP32-S3 (custom) | Waveshare HAT header | Direction | Carries |
| --- | --- | --- | --- | --- | --- |
| TX | IO32 | GPIO 17 | pin 8 (Pi TXD), goes to LC29H RXD | ESP32 to GNSS | RTCM 3 corrections, `$PQTM` configuration commands |
| RX | IO33 | GPIO 18 | pin 10 (Pi RXD), comes from LC29H TXD | GNSS to ESP32 | NMEA sentences |
| 5 V | 5V | 5 V rail | pin 2 or 4 | power | Board supply |
| GND | GND | GND | pin 6 | — | Common ground (required) |

**Messages on the link**

| Message | Direction | Rate | Used for |
| --- | --- | --- | --- |
| RTCM 3 MSM4/MSM5/MSM7 + 1005/1006 (MSM5 verified) | in | as the caster sends | RTK solution |
| `$PQTMCFGMSGRATE,W,PQTMEPE,1,2` | in | once at boot | Turns on `$PQTMEPE` output (the LC29H(DA) has no GST) |
| GGA | out | 1 Hz | Fix quality, position, satellites, HDOP, correction age; also uploaded to the caster |
| RMC | out | 1 Hz | UTC date and time for track file names and the system clock (SD file timestamps) |
| `$PQTMEPE` | out | 1 Hz | Estimated north/east/down/2D/3D error. 2D and down are shown as accuracy |
| All other NMEA (GSA, GSV, VTG…) | out | 1 Hz | Written raw to the track file only |

Set the HAT's yellow UART jumper to **B** (module UART to the 40-pin header, the factory default). In position A the module talks to the HAT's USB port instead and the header pins carry nothing.

## Display link: SPI2

The display is write-only (no MISO) and redrawn 4 times a second from two DMA buffers.
So missing display does not affect system operations, but you do not see the status.

**TTGO T-TS V1.4: on-board ST7735, 128 × 160**

| Signal | GPIO | Notes |
| --- | --- | --- |
| SCLK | 5 | SPI clock, 20 MHz |
| MOSI | 23 | Pixel and command data |
| CS | 16 | |
| DC | 17 | Low = command, high = data |
| RESET | 9 | Not driven: GPIO9 is a flash pin, so the firmware sends a software reset |
| Backlight | — | Always on |

Panel settings: column offset 2, row offset 1, mirrored X and Y, RGB colour order, no inversion. Screens narrower than 200 px use a compact layout with 10–16 px fonts.

![screen](img/screen-rtk-fixed-rec.png "Screen")

The screen shows:
- link status (WiFi RSSI, NTRIP correction age, SD present)
- fix type
- latitude/longitude and altitude
- horizontal/vertical accuracy
- satellites, HDOP and correction age
- recording status

## SD card link: SPI

**TTGO T-TS V1.4:** the microSD slot runs in **SPI mode** on SPI3 (verified with an 8 GB SDHC card at 20 MHz). The pins are the classic ESP32's SDMMC slot-1 pins, but the slot does not answer in SDMMC 1-bit mode (ACMD41 timeout).

| Signal | GPIO | SD card pin |
| --- | --- | --- |
| SCK | 14 | CLK |
| MOSI | 15 | CMD |
| MISO | 2 | DAT0 |
| CS | 13 | DAT3 |

**Remove the card before flashing.** GPIO2 is a boot-mode pin and must be low to enter download mode. An inserted card pulls it high, and esptool reports `Wrong boot mode detected (0xb)`. Booting normally with the card inserted works.

**Data on the card** (FAT32):

- **Reads** `/sdcard/rtk.cfg` once at boot (optional overrides; there is an example in repo).
- **Writes** `/sdcard/tracks/YYYYMMDD_HHMMSS.nmea` while recording: every valid NMEA sentence, about 1.8 kB/s (roughly 6.4 MB per hour, measured on the files in `example_data`). The file is synced every 5 s.

## Buttons and power

**Buttons:** the TTGO T-TS has three front buttons. All are active low, with pull-ups on the board; GPIO 34–39 have no internal pulls. Verified on hardware.

| Button | GPIO | Function |
| --- | --- | --- |
| Left | 35 | Start / stop recording |
| Middle | 34 | None yet (logged) |
| Right | 39 | None yet (logged) |

A press is accepted after 60 ms (3 polls of 20 ms).

**Power**

Approximate current values.

| Rail | Source | Feeds | Approximate load |
| --- | --- | --- | --- |
| 5 V | USB (TTGO: micro-USB) | ESP32 board, Waveshare LC29H board via the 5V header pin | 150–300 mA total, WiFi transmit peaks higher |
| 3.3 V | ESP32 board regulator | Display, SD card | Display backlight 20–40 mA, SD during write up to about 100 mA in bursts |


## Pin and bus allocation

**TTGO T-TS V1.4** (13 GPIOs in use)

| GPIO | Function | Peripheral | Direction |
| --- | --- | --- | --- |
| 2 | SD MISO (card DAT0) | SPI3 | in |
| 5 | LCD SCLK | SPI2 | out |
| 13 | SD CS (card DAT3) | SPI3 | out |
| 14 | SD SCK | SPI3 | out |
| 15 | SD MOSI (card CMD) | SPI3 | out |
| 16 | LCD CS | SPI2 | out |
| 17 | LCD DC | SPI2 | out |
| 23 | LCD MOSI | SPI2 | out |
| 32 | GNSS TX (RTCM out) | UART1 | out |
| 33 | GNSS RX (NMEA in) | UART1 | in |
| 34 | Middle button | GPIO input | in |
| 35 | Left button (record) | GPIO input | in |
| 39 | Right button | GPIO input | in |

