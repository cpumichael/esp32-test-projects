# AGENTS.md

ESP-IDF apps for an Ai-Thinker **ESP-32S** module (ESP-WROOM-32 equivalent: classic ESP32, dual-core Xtensa, rev v3.1, 4 MB flash). Each app is a standalone ESP-IDF project, and they share code through `components/`.

## Environment
- ESP-IDF v6.1.1, `idf.py` on `$PATH` once the IDF environment is loaded in the shell (`$IDF_PATH` = `~/.espressif/v6.1.1/esp-idf`).
- Target: `esp32` for every app.
- Board serial port: `/dev/cu.usbserial-0001` (CP2102).

## Commands (run from repo root; `<app>` = `hello_world` | `pir_led`)
- Build: `idf.py -C <app> build`
- Flash: `idf.py -C <app> -p /dev/cu.usbserial-0001 flash`
- Monitor (interactive, needs a TTY): `idf.py -C <app> -p /dev/cu.usbserial-0001 monitor` (exit with Ctrl-])
- Non-interactive serial capture: reset via RTS with pyserial from the IDF venv (`~/.espressif/tools/python/v6.1.1/venv/bin/python`) and read at 115200. The first read right after flashing may come back empty; retry.
- Fresh clone / reset config: `idf.py -C <app> set-target esp32` (wipes that app's `sdkconfig` and `build/`)
- Config: `idf.py -C <app> menuconfig`; Size: `idf.py -C <app> size`

## Layout
- `components/board/`: shared component.
  - `Kconfig`: "Board pins" menu: `CONFIG_BOARD_LED_GPIO` (2, onboard blue LED, confirmed), `CONFIG_BOARD_EXT_LED_GPIO` (26, -1 = none), `CONFIG_BOARD_PIR_GPIO` (27).
  - `include/board.h`: `BOARD_*_GPIO` macros, `board_leds_init()`, `board_leds_set(bool)` (drives all configured LEDs together), `board_log_chip_info()`.
- `hello_world/`: logs "Hello world!" + chip info, blinks the LEDs at 1 Hz with a tick log.
- `pir_led/`: polls the HC-SR501 OUT pin (pull-down, 50 ms) and mirrors it to the LEDs; logs `Motion detected` / `Motion ended (lasted X s)` on changes.
- Each app: `CMakeLists.txt` (sets `EXTRA_COMPONENT_DIRS ../components`), `sdkconfig.defaults` (4 MB flash), `main/`.
- Generated and git-ignored: `**/build/`, `**/sdkconfig`. The kit PDF (`*.pdf`) is also ignored and must not be committed.

## Adding an app
1. Copy an existing app directory and change `project(<name>)` in its `CMakeLists.txt`.
2. List `board` (plus any IDF components whose headers you include) in `main/CMakeLists.txt` `REQUIRES`.
3. New pins go in `components/board/Kconfig`, not hard-coded in apps.
4. Add the app to the table in `README.md`.

## Conventions
- Shared, board-level code goes in `components/board`; app-specific code goes in `<app>/main`.
- Persistent config changes go in `<app>/sdkconfig.defaults` or Kconfig defaults, never only in the generated `sdkconfig`.
- Log with `ESP_LOGI/W/E` (`esp_log.h`), not `printf`.
- Delay with `vTaskDelay(pdMS_TO_TICKS(ms))`; never busy-wait in tasks.
- Use `PRIu32`/`PRId64` etc. from `<inttypes.h>` in format strings.
- Commits: no Co-Authored-By / attribution trailers.

## Hardware notes
- HC-SR501: powered from VIN (5 V); OUT is a 3.3 V digital signal, HIGH while it detects motion. The hold time and sensitivity are set by the trimmer pots on the sensor, not in firmware. It needs ~30–60 s to warm up after power-on.
- External LED: GPIO → 220–330 Ω → LED anode, cathode → GND.

## Troubleshooting
- Stuck at `Connecting...` during flash: hold BOOT (IO0), tap EN, release BOOT.
- No serial port appears: install the CP2102 or CH340 USB-UART driver; try a data-capable USB cable.
- clangd shows "file not found" errors before the first build: there's no compile database yet; build the app first.
