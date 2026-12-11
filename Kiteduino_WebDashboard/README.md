# Kiteduino Board Dashboard

A web dashboard for the Kiteduino v3 light alarm, modelled on Matty Benedetto's MATTY32 test
dashboard. Click a part on the board render and its live test
panel opens: watch the inputs, switch the outputs, and tick each part off in the checklist.

```
Browser (Chrome / Edge)  ── Web Serial over USB-C, 115200 baud ──  ESP32-C3 running Kiteduino_Dashboard
   text commands  →   e.g.  "led fill 255 120 40 40"
   ←  JSON lines          e.g.  {"t":"state","time":"…","ldr":{"raw":1834},…}   (5× per second)
```

![Kiteduino board dashboard in demo mode](assets/dashboard-screenshot.png)

## Quick start

1. **Flash the firmware** `Kiteduino_Dashboard/` (two tabs: `Kiteduino_Dashboard.ino` + `Serial_Dashboard.ino`)
   - Arduino IDE: board **ESP32C3 Dev Module**, **USB CDC On Boot: Enabled**, libraries *Adafruit SSD1306*, *Adafruit GFX*, *Adafruit NeoPixel*
   - or in the browser: dashboard → **⤒ Flash firmware** (uses `firmware/kiteduino-dashboard.merged.bin`)
2. **Start the dashboard**: double-click `start-dashboard.command` (Mac), or run
   `python3 -m http.server 8000` in this folder and open <http://localhost:8000> in **Chrome or Edge**.
3. Click **Connect**, choose the ESP32-C3 port (*USB JTAG/serial debug unit*), and pick a part.

There is no board at hand? **Demo mode** simulates one, which is handy for presenting the workshop.

## What you can do

| Part | Live view | Controls |
|---|---|---|
| LEDs · GPIO3 (15× WS2812B) | Pixel preview laid out as on the PCB | colour + brightness, *Fill*, paint single pixels, *Rainbow / Chase / Sunrise / Breathe*, off |
| Buzzer · GPIO4 | sounding / off, mode, frequency | beep, long beep, alarm pattern, Tone/DC mode, frequency (saved on the board) |
| OLED · I²C 0x3C | mirror of the clock screen | show your own message, **remote control** of the real menu (turn, OK, back) |
| RTC · RX8130CE | board time vs. PC time, drift | **Sync with this computer**, set by hand |
| Buttons · GPIO1/5 | live "pressed" lamps + counters | simulate presses |
| Encoder · GPIO20/21 | turning dial + position | simulate turns |
| Light sensor · GPIO0 | raw/mV, bar with dark threshold, 60 s graph, min/max | reset min/max |
| Wake-up alarm | idle / sunrise / ringing | wake-up time, on/off, **Test sunrise now**, stop |
| ESP32-C3 | firmware, uptime, heap, pins | **I²C scan** (checks RTC 0x32 + OLED 0x3C), flash firmware |

`■ Stop outputs` switches everything off. When the page disconnects, the board also switches off whatever the page had turned on.
The alarm clock keeps working normally the whole time: the dashboard is an extra, not a replacement.

## Files

```
Kiteduino_WebDashboard/
  index.html  style.css  app.js     the dashboard (no build step, no internet needed)
  assets/board.png                  board render
  assets/dashboard-screenshot.png   screenshot for the README
  vendor/esptool-js-0.7.1.bundle.js browser flasher (Apache-2.0, see esptool-js-LICENSE.txt)
  firmware/                         kiteduino-dashboard.merged.bin (bootloader+partitions+app @ 0x0)
  start-dashboard.command           local web server + opens Chrome
Kiteduino_Dashboard/                the firmware
```

## Rebuilding the firmware .bin

```bash
arduino-cli compile --fqbn esp32:esp32:esp32c3:CDCOnBoot=cdc --export-binaries \
  --output-dir /tmp/kd-build Kiteduino_Dashboard
cp /tmp/kd-build/Kiteduino_Dashboard.ino.merged.bin Kiteduino_WebDashboard/firmware/kiteduino-dashboard.merged.bin
```
In the Arduino IDE: *Sketch → Export Compiled Binary*, then use the `*.merged.bin`.

## Protocol (for your own extensions)

Commands (one per line): `hello`, `ping`, `state`, `stop`,
`led fill R G B BRIGHT%`, `led px I R G B BRIGHT%`, `led fx rainbow|chase|sunrise|breathe [BRIGHT%]`, `led off`,
`buz beep MS`, `buz off`, `buz mode tone|dc`, `buz freq HZ`,
`time YYYY MM DD hh mm ss`, `alarm HH MM`, `alarm on|off|test|stop`,
`oled msg TEXT`, `oled clear`, `input b1|b2|cw|ccw`, `i2c scan`.
You can type them in **Connection details & activity → raw command**.

To add a feature: add a branch in `dashHandleLine()` (firmware), add an entry in `PARTS` + `PANELS` (`app.js`),
and add a hotspot in `HOTSPOTS` if it is a physical part.

## Troubleshooting

- **No port in the list**: use a data USB-C cable. If the board hangs, hold **BOOT**, tap **RESET**, release BOOT, then flash.
- **"Port open, no hello"**: the old firmware (without the dashboard tab) is still on the board, so flash `Kiteduino_Dashboard`.
- **Port busy**: close the Arduino serial monitor; only one program can use the port at a time.
- **Safari / Firefox**: no Web Serial. Use Chrome or Edge.
