# esp32-test-projects

Small [ESP-IDF](https://docs.espressif.com/projects/esp-idf/) apps for an Ai-Thinker **ESP-32S** dev board (ESP-WROOM-32 equivalent, classic ESP32, 4 MB flash). Each app is its own ESP-IDF project, and they share board code in `components/board`.

| App | What it does |
|---|---|
| [`hello_world/`](hello_world/) | Prints `Hello world!` and chip info, then blinks the LEDs once per second |
| [`pir_led/`](pir_led/) | Lights the LEDs while an HC-SR501 PIR sensor detects motion |

## Requirements
- ESP-IDF v6.1.1 installed, with its environment loaded so `idf.py` is on your `PATH`
- An ESP-32S dev board and a USB **data** cable (some cables only carry power)
- USB-UART driver for your board's chip if macOS doesn't detect it (CP2102 or CH340)

## Build, flash, monitor
Choose an app with `-C <app>`:
```sh
idf.py -C pir_led build
idf.py -C pir_led -p /dev/cu.usbserial-0001 flash monitor
```
Press **Ctrl-]** to exit the monitor. Each app has its own `build/` folder and `sdkconfig`, so the apps don't interfere with each other. On a fresh clone, run `idf.py -C <app> set-target esp32` once before the first build.

**Finding the port:** run `ls /dev/cu.*` with the board plugged in. On the development Mac the board shows up as `/dev/cu.usbserial-0001`. Other machines or USB-UART chips may use a different name, such as `/dev/cu.wchusbserial-XXXX` for CH340.

## Serial console
The apps log to the USB serial port at 115200 baud. To watch it, open a terminal where the ESP-IDF environment is loaded and run, from the repo root:
```sh
idf.py -C pir_led -p /dev/cu.usbserial-0001 monitor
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

## Pins
Pins are set in `idf.py -C <app> menuconfig` → **Board pins**. The defaults are:

| Function | GPIO | Notes |
|---|---|---|
| Onboard LED | 2 | Blue LED; tested on the Ai-Thinker ESP-32S board |
| External LED | 26 | Optional; set to -1 if not wired |
| PIR sensor OUT | 27 | Used by `pir_led` |

## hello_world
Output captured from the real board:
```
I (236) hello: Hello world!
I (236) board: Chip: esp32, 2 core(s), revision v3.1, 4 MB flash
I (246) hello: tick 0 (LED on)
I (1246) hello: tick 1 (LED off)
...
```

## pir_led
Based on Project 4 of the ESP32 Basic Starter Kit guide, with an LED instead of the buzzer.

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

Expected output:
```
I (237) pir: PIR motion -> LED
I (237) board: Chip: esp32, 2 core(s), revision v3.1, 4 MB flash
I (247) pir: PIR on GPIO27, LEDs on GPIO2 / GPIO26
I (247) pir: Sensor needs ~30-60 s to warm up after power-on; false triggers are normal until then
I (257) pir: No motion
I (...) pir: Motion detected
I (...) pir: Motion ended (lasted 3.1 s)
```

## Troubleshooting
| Problem | Fix |
|---|---|
| Flashing hangs at `Connecting...` | Hold **BOOT**, tap **EN**, release **BOOT** |
| No new serial port appears | Install the CP2102/CH340 driver; try another USB cable |
| `Resource busy` / port busy when flashing | Quit the serial monitor (or `screen`) first; see [Serial console](#serial-console) |
| An LED doesn't light | Check its pin in menuconfig → Board pins; for the external LED, check polarity and the resistor |
| PIR LED never turns off | Wait for the warm-up to finish, then turn the time knob down |

## Project layout
```
components/board/    shared code: pin config (Kconfig), LED helpers, chip info
hello_world/         hello world app (CMakeLists.txt, sdkconfig.defaults, main/)
pir_led/             PIR → LED app (same structure)
AGENTS.md            notes for AI coding agents (CLAUDE.md imports it)
```
