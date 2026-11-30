# ESP32 Hello World

A minimal [ESP-IDF](https://docs.espressif.com/projects/esp-idf/) project for an Ai-Thinker **ESP-32S** dev board (ESP-WROOM-32 equivalent, classic ESP32, 4 MB flash).

On boot it prints `Hello world!` and chip info over serial, then blinks the onboard LED (GPIO2) once per second while logging a tick counter.

## Requirements
- ESP-IDF v6.1.1 installed, with its environment loaded so `idf.py` is on your `PATH`
- An ESP-32S dev board and a USB **data** cable (some cables only carry power)
- USB-UART driver for your board's chip if macOS doesn't detect it (CP2102 or CH340)

## Build
```sh
idf.py build
```
The target is already set to `esp32`. On a fresh clone, if the build complains about the target, run `idf.py set-target esp32` first.

## Flash and monitor
1. Plug in the board and find its serial port:
   ```sh
   ls /dev/cu.*
   ```
   Look for something like `/dev/cu.usbserial-XXXX` or `/dev/cu.wchusbserial-XXXX`.
2. Flash and open the serial monitor:
   ```sh
   idf.py -p /dev/cu.usbserial-XXXX flash monitor
   ```
   Press **Ctrl-]** to exit the monitor.

Expected output:
```
I (...) hello: Hello world!
I (...) hello: Chip: esp32, 2 core(s), revision vX.Y, 4 MB flash
I (...) hello: tick 0 (LED on)
I (...) hello: tick 1 (LED off)
...
```

## Troubleshooting
| Problem | Fix |
|---|---|
| Flashing hangs at `Connecting...` | Hold **BOOT**, tap **EN**, release **BOOT** |
| No new serial port appears | Install the CP2102/CH340 driver; try another USB cable |
| Serial output works but LED doesn't blink | Your board's LED is on another pin (or there isn't one); change `BLINK_GPIO` in `main/main.c` |

## Project layout
```
main/main.c          application code (app_main)
main/CMakeLists.txt  component definition
CMakeLists.txt       top-level project
sdkconfig.defaults   config overrides (4 MB flash)
AGENTS.md            notes for AI coding agents (CLAUDE.md imports it)
```
