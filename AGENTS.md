# AGENTS.md

ESP-IDF hello-world firmware for an Ai-Thinker **ESP-32S** module (ESP-WROOM-32 equivalent: classic ESP32, dual-core Xtensa, 4 MB flash).

## Environment
- ESP-IDF v6.1.1, `idf.py` on `$PATH` once the IDF environment is loaded in the shell (`$IDF_PATH` = `~/.espressif/v6.1.1/esp-idf`).
- Target: `esp32` (already set; don't change it unless the hardware changes).

## Commands
- Build: `idf.py build`
- Flash + serial monitor: `idf.py -p /dev/cu.usbserial-XXXX flash monitor` (exit monitor with Ctrl-])
- Find the port: `ls /dev/cu.*` (CP2102 → `cu.usbserial-*`, CH340 → `cu.wchusbserial-*`)
- Size report: `idf.py size`
- Config menu: `idf.py menuconfig`
- Reset target (wipes `sdkconfig` and `build/`): `idf.py set-target esp32`

## Layout
- `main/main.c`: `app_main()` logs "Hello world!" + chip info, then toggles `BLINK_GPIO` (GPIO2, onboard LED on most ESP-32S dev boards) every 1 s with a tick log.
- `main/CMakeLists.txt`: component registration; add IDF components to `REQUIRES` when including their headers.
- `sdkconfig.defaults`: committed config overrides (4 MB flash). Put persistent config changes here, not in `sdkconfig`.
- `sdkconfig`, `build/`: generated, git-ignored.

## Conventions
- Log with `ESP_LOGI/W/E` (`esp_log.h`), not `printf`.
- Delay with `vTaskDelay(pdMS_TO_TICKS(ms))`; never busy-wait in tasks.
- Use `PRIu32`/`PRIx32` from `<inttypes.h>` for `uint32_t` in format strings.

## Troubleshooting
- Stuck at `Connecting...` during flash: hold BOOT (IO0), tap EN, release BOOT.
- No serial port appears: install the CP2102 or CH340 USB-UART driver; try a data-capable USB cable.
- Serial works but LED doesn't blink: board's LED is on another pin (or absent); change `BLINK_GPIO`.
