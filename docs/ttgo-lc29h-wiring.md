# TTGO T-TS V1.4 to LC29H HAT wiring

Connecting the receiver takes four jumper wires (female–female Dupont), from the TTGO's side pin header to the Waveshare HAT's 40-pin Raspberry Pi header. Or you can use a breadboard or a dedicated PCB ;) A fifth wire, for PPS, is optional and not used by the firmware (yet).

![TTGO side header to LC29H HAT 40-pin header](img/ttgo-lc29h-headers.svg)

| Wire | TTGO header pin | Position on TTGO header | HAT header pin | HAT pin name | Carries |
| --- | --- | --- | --- | --- | --- |
| 1 (red) | 5V | right column, row 9 (bottom) | 2 | 5V | Power for the HAT, under 40 mA |
| 2 (black) | GND | right column, row 5 | 6 | GND | Ground |
| 3 (blue) | IO32 | right column, row 3 | 8 | RXD | RTCM corrections, ESP32 → module |
| 4 (orange) | IO33 | left column, row 2 | 10 | TXD | NMEA position data, module → ESP32 |
| 5 (optional) | IO26 | right column, row 4 | 12 | PPS | 1 pulse per second, not used yet |

Any GND on either header works for wire 2. On the HAT that's pins 6, 9, 14, 20, 25, 30, 34 or 39; on the TTGO, either GND in the left column also works. Pin 4 on the HAT is a second 5V.

The HAT names pins 8 and 10 from the module's side. Pin 8 is the module's receive input and pin 10 its transmit output. That's why ESP32 TX (IO32) goes to "RXD" and ESP32 RX (IO33) to "TXD".

## Before powering up

1. **HAT jumper:** set the yellow UART jumper to **B**, which connects the module's UART to the 40-pin header. B is the factory default. A means the HAT's own USB port, and the header UART is then disconnected.
2. **Don't use the TTGO's RXD / TXD pins.** They are UART0, wired to the USB serial chip, and carry the console and flashing traffic.
3. **Leave HAT pin 1 (3.3 V) unconnected.** The HAT doesn't use it, and makes its own 3.3 V and 2.8 V from 5 V.
4. **Logic levels:** both sides run 3.3 V logic, the same as the Raspberry Pi the HAT is designed for, so no level shifter is needed.
5. **Header orientation:** the TTGO positions above follow LilyGO's pinout drawing. Check the pin names printed next to the header on your board before connecting.

## Checking the link

Flash the firmware (`idf.py -p /dev/ttyUSB0 flash monitor`) and look for:

- `gnss: -> $PQTMCFGMSGRATE,W,PQTMEPE,1,2*1D` right after boot, followed by `gnss: <- $PQTMCFGMSGRATE,OK*29`. Any reply means the module received the command, so the IO32 → pin 8 wire works. Since the reply comes back on the other wire, it also shows that IO33 ← pin 10 works.
- The status line every 5 s shows `sats=` > 0 within a minute or so outdoors, which means the IO33 ← pin 10 wire works.

## Power

The LC29H HAT runs from the TTGO's 5V pin. That pin is fed from the micro-USB connector.

## Sources

- [Waveshare LC29H(XX) GPS/RTK HAT wiki](https://www.waveshare.com/wiki/LC29H(XX)_GPS/RTK_HAT): 40-pin header pinout, jumper positions A/B, 5 V supply, under 40 mA, 115200 baud default.
- [LilyGO TTGO-TS repository](https://github.com/LilyGO/TTGO-TS), `Image/T10_V1.4.jpg`: TTGO T-TS V1.4 header layout and on-board pins.
