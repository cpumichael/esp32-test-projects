# esp32-test-projects

Small [ESP-IDF](https://docs.espressif.com/projects/esp-idf/) apps for several ESP32 boards. Each app is its own ESP-IDF project. Apps share code in `components/`, and every app builds for every board: the board-specific settings (chip, flash, pins, LED type) live in one file per board under `boards/`.

## Boards
| Board | Profile | Chip | Status |
|---|---|---|---|
| Ai-Thinker ESP-32S | `esp32s` | ESP32 (Xtensa, 2 cores) | Tested; pins confirmed |
| Seeed Studio XIAO ESP32-C6 | `xiao_esp32c6` | ESP32-C6 (RISC-V, 1 core) | GPIO15 user LED, active low |
| Freenove FNK0104B | `fnk0104b` | ESP32-S3 (Xtensa, 2 cores) + ILI9341 touch display | RGB LED, LCD, and touch tested |

Pins per board (from `boards/<profile>/board.defaults`):

| Function | esp32s | xiao_esp32c6 | fnk0104b |
|---|---|---|---|
| Onboard LED | 2 (plain blue) | 15 (active low) | 42 (WS2812 RGB, on the back) |
| External LED | 26 | none | none |
| PIR sensor OUT | 27 | 21 (D3) | 21 (breakout unconfirmed) |
| Analog input | 36 (marked VP) | 2 (D2) | 9 (battery voltage divider) |
| I2C SDA / SCL | 21 / 22 | 22 / 23 (D4 / D5) | 16 / 15 (shared by touch and audio codec) |

To change a board's pins or LED type (`CONFIG_BOARD_LED_TYPE_NONE` / `_GPIO` / `_WS2812`), edit its `board.defaults`, delete `<app>/sdkconfig.<profile>`, and rebuild. To add a board, add a new `boards/<profile>/board.defaults`; nothing else changes.

| App | What it does |
|---|---|
| [`adc_oled/`](adc_oled/) | Displays an analog input as an ADC count and bar. On the XIAO ESP32-C6, hold a button on D3 to calibrate pot endpoints, saved across reboots. |
| [`hello_world/`](hello_world/) | Prints `Hello world!` and chip info, then blinks the LEDs once per second |
| [`lcd_demo/`](lcd_demo/) | [Set up Wi-Fi from a phone](components/wifi/README.md) on first boot or swipe right from the photo to change networks. Swipe between a full-screen JPEG and RGB rings on the FNK0104B. The brightness slider setting survives reboots. The Power page turns the screen off; touch anywhere to wake it. Tap to draw. BOOT clears the canvas and the Gallery button returns to the demos. Joins Wi-Fi and serves the current screen at `http://lcd-demo.local/screenshot.bmp` and CPU, heap and task statistics at `http://lcd-demo.local/api/stats`. |
| [`oled_demo/`](oled_demo/) | Boot animation on a 0.96" SSD1306 OLED, then flashes the screen white/black every second |
| [`pir/`](pir/) | HC-SR501 motion sensor with selectable LED, HTTP dashboard, OLED, and Zigbee outputs |

The LCD demo's [Cosmic Cliffs photograph](lcd_demo/main/cosmic_cliffs.jpg) is cropped
to 320×240. Image credit NASA, ESA, CSA, and STScI. [Original Webb image](https://science.nasa.gov/asset/webb/cosmic-cliffs-in-the-carina-nebula-nircam-image/).

## Requirements
- ESP-IDF v6.1.1 installed, with its environment loaded so `idf.py` is on your `PATH`
- One of the boards above and a USB **data** cable (some cables only carry power)
- USB-UART driver if macOS doesn't detect the board (CP2102 or CH340; the C6 and S3 native USB ports need no driver)

## Build, flash, monitor
Use `./idf.sh <board> <app> <idf.py commands>` from the repo root:
```sh
./idf.sh esp32s pir build
./idf.sh esp32s pir flash monitor -p /dev/cu.usbserial-0001
./idf.sh xiao_esp32c6 hello_world build flash monitor -p /dev/cu.usbmodem1101
./idf.sh all build          # every app for every board, prints a pass/fail table
./idf.sh list               # boards and apps
```
Each app and board pair has its own build folder (`<app>/build-<board>/`) and config (`<app>/sdkconfig.<board>`), so builds never interfere with each other. The chip target comes from the board profile, so there's no `set-target` step. Press **Ctrl-]** to exit the monitor.

`./idf.sh` runs `idf.py -C <app> -B <app>/build-<board> -DBOARD=<board> -DIDF_TARGET=<chip> -DSDKCONFIG=<app>/sdkconfig.<board> ...`, so any `idf.py` command works (`menuconfig`, `size`, `fullclean`, ...). Don't call `idf.py` directly: it picks the chip before reading the board profile and would fall back to a plain ESP32 (the build stops with an error if that happens).

**Finding the port:** run `ls /dev/cu.*` with the board plugged in.
- ESP32-S (USB-UART chip): `/dev/cu.usbserial-0001` on the development Mac (CH340 boards show `/dev/cu.wchusbserial-XXXX`).
- ESP32-C6 / FNK0104B (ESP32-S3): the native USB port shows as `/dev/cu.usbmodemXXXX`. Boards with a second USB connector have a USB-UART chip on it (`/dev/cu.usbserial-*`). Either one works for flashing, and the log appears on both.

## Serial console
The apps log to the USB serial port at 115200 baud. To watch it, open a terminal where the ESP-IDF environment is loaded and run, from the repo root:
```sh
./idf.sh esp32s pir monitor -p /dev/cu.usbserial-0001
```
Opening the monitor resets the board, so you see the startup messages first.

| Keys | Action |
|---|---|
| **Ctrl-]** | Exit the monitor |
| **Ctrl-T**, then **Ctrl-R** | Reset the board without quitting |
| **Ctrl-T**, then **Ctrl-H** | List the other shortcuts |

- **Only one program can use the port at a time.** Quit the monitor before flashing, or flashing fails with "port busy". To flash and then watch in one step: `idf.py -C <app> -p /dev/cu.usbserial-0001 flash monitor`.
- **Match `-C` to the app that's on the board.** If the firmware crashes, the monitor uses that app's build files to show which line of code caused it.
- **Use a real terminal.** The monitor needs a live keyboard, so it won't work when run from inside an AI coding agent such as Claude Code.
- **Without ESP-IDF loaded,** macOS's built-in `screen` works too: `screen /dev/cu.usbserial-0001 115200`. To quit, press **Ctrl-A**, then **K**, then **Y**. You get plain text, without the crash decoding or reset shortcuts.

**Note:** the wiring tables below give the `esp32s` pins. For the other boards, use the matching row from the [Boards](#boards) pin table.

## adc_oled
Connect the analog signal to GPIO36 and share ground with the ESP32. Use the same [OLED wiring](#wiring) as `oled_demo`. The screen updates every 100 ms with an average of 16 readings. Before calibration, the display shows raw ADC counts. After calibration, it maps the measured endpoints to `0`–`4096`. On the XIAO ESP32-C6, connect a normally open button between D3 (GPIO21) and GND. Press it to capture the fully open and fully closed pot endpoints. The calibration is saved across reboots.

## hello_world
The quickest check for a new board: the log shows the board name, chip, cores and flash even if the LED settings are wrong. On a WS2812 board the RGB LED blinks dim white. If no LED blinks, fix `CONFIG_BOARD_LED_*` in the board's `board.defaults`.

Output captured from the ESP-32S:
```
I (236) hello: Hello world!
I (236) board: Board: Ai-Thinker ESP-32S
I (236) board: Chip: esp32, 2 core(s), revision v3.1, 4 MB flash
I (246) hello: tick 0 (LED on)
I (1246) hello: tick 1 (LED off)
...
```

## oled_demo
Based on Project 10 of the ESP32 Basic Starter Kit guide. It uses ESP-IDF's built-in SSD1306 driver (`esp_lcd`), a framebuffer in `components/oled`, and the shared 5×7 font in `components/font`.

### Wiring
| OLED | ESP32 |
|---|---|
| **VIN** (or VCC) | **3.3V**, not 5 V |
| GND | GND |
| SCL | GPIO22 |
| SDA | GPIO21 |

On boot, a rectangle grows from the centre to the edge, then **ESP32 / OLED OK** shows for 2 s. After that the whole screen alternates white and black every second, and the onboard LED follows it.

Expected output:
```
I (370) oled: SSD1306 128x64 ready at 0x3C, I2C 1000 kHz, full frame: 11.0 ms
I (370) oled_demo: Boot intro
I (3350) oled_demo: Flashing white/black every 1000 ms
I (3350) oled_demo: white
I (4350) oled_demo: black
```

### Screen update speed
The display only gets data over I2C, so every full-screen update sends 1 KB. The SSD1306 shows pixels as they arrive and has no second buffer, so a slow transfer shows as a top-to-bottom "paint":

| I2C clock | Full frame | Notes |
|---|---|---|
| 400 kHz | 25 ms | SSD1306 rated maximum; the paint is visible on full-screen changes |
| 1 MHz | 11 ms | Out of spec but works on our module; `oled_demo` uses this (`CONFIG_OLED_I2C_HZ` in `oled_demo/sdkconfig.defaults`) |

For whole-screen white/black, `oled_all_on(true/false)` uses the controller's "entire display on" command (0xA5/0xA4). It's one byte, so it switches instantly with no paint. That's what the flash loop uses. If the picture ever looks garbled, go back to 400 kHz (menuconfig → OLED display → I2C clock).
If the display isn't found, the log says `OLED not found at 0x3C ...` and the LEDs blink fast. The I2C address (0x3C, or 0x3D on some modules) and the size are in `idf.py -C oled_demo menuconfig` → **OLED display**.

## pir
Based on Project 4 of the ESP32 Basic Starter Kit guide, with an LED instead of the buzzer.

`PIR_OUTPUTS` selects which outputs are compiled in. The default is `led,httpd,oled`. Choose any combination of `led`, `httpd`, `oled`, and `zigbee`, or use `none` for serial logs only. HTTP includes Wi-Fi and the dashboard. Zigbee requires the XIAO ESP32-C6.

```sh
PIR_OUTPUTS=led ./idf.sh xiao_esp32c6 pir build
PIR_OUTPUTS=led,zigbee ./idf.sh xiao_esp32c6 pir flash monitor -p /dev/cu.usbmodem1101
```

Pass the same selection to `build`, `flash`, and `monitor`. Each non-default combination has its own build directory and generated config, such as `pir/build-xiao_esp32c6-led-zigbee` and `pir/sdkconfig.xiao_esp32c6-led-zigbee`.

### Zigbee pairing

Enable joining on your coordinator and boot the XIAO with `zigbee` selected. It joins as a Zigbee end device named `PIR` and exposes the standard Occupancy Sensing cluster on endpoint 1. The coordinator can bind that cluster and configure reporting. Pairing is saved in the dedicated `zb_storage` partition. All `pir` combinations share its flash address, so normal `pir` flashes preserve it. `erase-flash` clears pairing.

### Wiring
| From | To |
|---|---|
| HC-SR501 **VCC** | ESP32 **VIN** (5 V from USB; the sensor needs 5 V) |
| HC-SR501 **GND** | ESP32 **GND** |
| HC-SR501 **OUT** | ESP32 **GPIO27** |
| ESP32 **GPIO26** → 220–330 Ω resistor → LED long leg (anode) | LED short leg (cathode) → **GND** |

The OUT pin is a simple on/off signal: HIGH (3.3 V, safe for the ESP32) while it detects motion, LOW otherwise. The onboard blue LED and the external LED both follow it.

### Tuning the sensor
- **Warm-up:** for about 30–60 s after power-on the sensor can trigger for no reason. That's normal.
- **Time knob:** sets how long OUT stays HIGH after motion (about 3 s up to about 5 min). Turn it down if the LED stays on too long.
- **Sensitivity knob:** sets detection range (about 3–7 m).
- It detects warm things that *move*. A person standing still isn't detected.

### Wi-Fi and web page
1. Copy `secrets.defaults.example` (repo root) to `secrets.defaults` and fill in your network. The values **must be in double quotes**:
   ```
   CONFIG_WIFI_SSID="MyNetwork"
   CONFIG_WIFI_PASSWORD="my password"
   ```
   `secrets.defaults` is git-ignored. The credentials are compiled into the firmware, so don't share `build/` or the `.bin` files.
2. Build and flash `pir` with `httpd` enabled. If the build can't find the file, it warns, and the app runs without Wi-Fi.
3. The serial log shows `wifi: Connected: IP 10.x.x.x, http://pir.local/`. Open **http://pir.local/** in a browser on the same network.

The ESP32 only uses **2.4 GHz**. A dual-band router that uses the same network name on both bands is fine; the board joins the 2.4 GHz side.

The page asks the board for `/api/state` every second and updates itself. You can query the same endpoint from scripts:
```sh
curl http://pir.local/api/state
{"motion":false,"last_motion_s_ago":12,"motion_count":3,"uptime_s":812}
```
`last_motion_s_ago` is `null` until the first motion after boot. There's no login: anyone on your network can view the page. It's read-only, so nothing can be controlled from it.

The hostname (`pir`) is `CONFIG_WIFI_HOSTNAME` in `pir/httpd.defaults`.

Expected output:
```
I (237) pir: PIR motion -> LED
I (237) board: Chip: esp32, 2 core(s), revision v3.1, 4 MB flash
I (247) pir: PIR on GPIO27
I (247) pir: Sensor needs ~30-60 s to warm up after power-on; false triggers are normal until then
I (776) wifi: Connecting to "MyNetwork"...
I (786) web: HTTP server on port 80
I (786) pir: No motion
I (5856) wifi: Connected: IP 10.1.10.137, http://pir.local/
I (...) pir: Motion detected
I (...) pir: Motion ended (lasted 3.1 s)
```

## Troubleshooting
| Problem | Fix |
|---|---|
| Flashing hangs at `Connecting...` | Hold **BOOT**, tap **EN**, release **BOOT** |
| No new serial port appears | Install the CP2102/CH340 driver; try another USB cable |
| `Resource busy` / port busy when flashing | Quit the serial monitor (or `screen`) first; see [Serial console](#serial-console) |
| An LED doesn't light | Check its type and pin in `boards/<board>/board.defaults` (an `is not a valid output` error in the log names the bad pin); for the external LED, check polarity and the resistor |
| PIR LED never turns off | Wait for the warm-up to finish, then turn the time knob down |
| `No SSID configured` in the log | `secrets.defaults` is missing or the values aren't in double quotes. Fix it, delete the generated `pir/sdkconfig.<board>` (including any output suffix), and rebuild. |
| Wi-Fi keeps retrying (`Disconnected (reason N)`) | Wrong password, or the network is 5 GHz only. Some routers' "band steering"/"smart connect" settings need turning off for 2.4 GHz devices |
| `pir.local` doesn't open | The first `.local` lookup can take a few seconds; retry. Otherwise use the IP address from the serial log |
| `OLED not found at 0x3C` / LEDs blinking fast in `oled_demo` | Check that SDA→GPIO21 and SCL→GPIO22 aren't swapped and VIN is on 3.3V. Some modules use address 0x3D (menuconfig → OLED display) |
| `phy_init: failed to load RF calibration data` on first boot | Harmless; the board calibrates the radio once and saves the result |

## Project layout
```
boards/<profile>/    board.defaults: chip target, flash size, board name, LED type, pins
cmake/app.cmake      shared app setup (board selection, per-board sdkconfig, shared components)
idf.sh               ./idf.sh <board> <app> <idf.py args>
components/board/    shared code: pin config (Kconfig), LED helpers (GPIO or WS2812), chip info
components/wifi/     shared code: Wi-Fi station, optional hotspot setup, auto-reconnect and mDNS
components/widgets/  shared LCD buttons, toggles, sliders and slider touch handling
components/oled/     shared code: SSD1306 OLED over I2C, 1-bit framebuffer, 5x7 font
adc_oled/            analog input → OLED number + bar; XIAO C6 endpoint calibration
hello_world/         hello world app (CMakeLists.txt, sdkconfig.defaults, main/)
oled_demo/           OLED boot intro + white/black flash
pir/                 PIR sensor with selectable LED, HTTP, OLED, and Zigbee outputs
secrets.defaults     your Wi-Fi credentials (git-ignored; copy from secrets.defaults.example)
AGENTS.md            notes for AI coding agents (CLAUDE.md imports it)
```
