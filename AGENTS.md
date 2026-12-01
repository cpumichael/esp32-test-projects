# AGENTS.md

ESP-IDF apps for an Ai-Thinker **ESP-32S** module (ESP-WROOM-32 equivalent: classic ESP32, dual-core Xtensa, rev v3.1, 4 MB flash). Each app is a standalone ESP-IDF project, and they share code through `components/`.

## Environment
- ESP-IDF v6.1.1, `idf.py` on `$PATH` once the IDF environment is loaded in the shell (`$IDF_PATH` = `~/.espressif/v6.1.1/esp-idf`).
- Target: `esp32` for every app.
- Board serial port: `/dev/cu.usbserial-0001` (CP2102).

## Commands (run from repo root; `<app>` = `hello_world` | `pir_led` | `oled_demo`)
- Build: `idf.py -C <app> build`
- Flash: `idf.py -C <app> -p /dev/cu.usbserial-0001 flash`
- Monitor (interactive, needs a TTY): `idf.py -C <app> -p /dev/cu.usbserial-0001 monitor` (exit with Ctrl-])
- Non-interactive serial capture: reset via RTS with pyserial from the IDF venv (`~/.espressif/tools/python/v6.1.1/venv/bin/python`) and read at 115200. The first read right after flashing may come back empty; retry.
- Fresh clone / reset config: `idf.py -C <app> set-target esp32` (wipes that app's `sdkconfig` and `build/`)
- Config: `idf.py -C <app> menuconfig`; Size: `idf.py -C <app> size`

## Layout
- `components/board/`: shared component.
  - `Kconfig`: "Board pins" menu: `CONFIG_BOARD_LED_GPIO` (2, onboard blue LED, confirmed), `CONFIG_BOARD_EXT_LED_GPIO` (26, -1 = none), `CONFIG_BOARD_PIR_GPIO` (27), `CONFIG_BOARD_I2C_SDA_GPIO` (21), `CONFIG_BOARD_I2C_SCL_GPIO` (22).
  - `include/board.h`: `BOARD_*_GPIO` macros, `board_leds_init()`, `board_leds_set(bool)` (drives all configured LEDs together), `board_log_chip_info()`.
- `components/wifi/`: `wifi_start()` (non-blocking STA connect, exponential-backoff reconnect, mDNS `<CONFIG_WIFI_HOSTNAME>.local` + `_http._tcp`), `wifi_is_connected()`. Kconfig: `WIFI_SSID`, `WIFI_PASSWORD`, `WIFI_HOSTNAME`. Depends on managed component `espressif/mdns` (`idf_component.yml`). Apps using it must set `CONFIG_MDNS_ENABLE_CONSOLE_CLI=n` in `sdkconfig.defaults`.
- `components/oled/`: SSD1306 128x64 over I2C, built on ESP-IDF's `esp_lcd` (`esp_lcd_new_panel_io_i2c` + `esp_lcd_new_panel_ssd1306`), with no LVGL or third-party libraries. `oled_init()` creates the I2C master bus on the board pins and probes `CONFIG_OLED_I2C_ADDR` (0x3C) first, returning `ESP_ERR_NOT_FOUND` with a wiring hint. Drawing (`oled_clear/fill/pixel/rect/text/text_width`) changes only a 1 KB framebuffer in SSD1306 page layout (byte `x + W*(y/8)`, bit `y%8`, set = lit). `oled_show()` pushes the whole buffer (measured: 25 ms at 400 kHz, 11 ms at 1 MHz; logged at init). `oled_all_on(bool)` sends SSD1306 0xA5/0xA4 (every pixel on / show RAM): an instant full-white with no transfer. Font: `font5x7.c`, ASCII 0x20–0x7E, 6*scale px per char. Kconfig "OLED display": `OLED_I2C_ADDR`, `OLED_I2C_HZ` (default 400000, the spec maximum; `oled_demo` sets 1000000, which is out of spec but tested OK on this module), `OLED_WIDTH`, `OLED_HEIGHT`.
- `oled_demo/`: boot intro (zooming rectangles, then "ESP32 / OLED OK"), then full-screen white/black every 1 s via `oled_all_on` (no frame transfers) with the LEDs following. Fast LED blink means `oled_init` failed.
- `hello_world/`: logs "Hello world!" + chip info, blinks the LEDs at 1 Hz with a tick log. Uses `board` only.
- `pir_led/`: polls the HC-SR501 OUT pin (pull-down, 50 ms) and mirrors it to the LEDs; logs `Motion detected` / `Motion ended (lasted X s)` on changes. State is shared with the web server through `pir_state_get()` (spinlock-guarded). `web.c` serves `GET /` (embedded `main/index.html`, polls every 1 s) and `GET /api/state` → `{"motion":bool,"last_motion_s_ago":int|null,"motion_count":int,"uptime_s":int}`. Hostname `pir`, 1.5 MB app partition.
- Each app: `CMakeLists.txt` lists exactly the shared components it uses in `EXTRA_COMPONENT_DIRS` (not all of `../components`, so apps don't pull in each other's dependencies), `sdkconfig.defaults` (4 MB flash), `main/`.
- Generated and git-ignored: `**/build/`, `**/sdkconfig`, `**/managed_components/`, `**/dependencies.lock`. The kit PDF (`*.pdf`) is also ignored and must not be committed.

## Secrets (Wi-Fi credentials)
- They live in `secrets.defaults` at the repo root (git-ignored); `secrets.defaults.example` shows the format. Apps that need Wi-Fi append it to `SDKCONFIG_DEFAULTS` in their `CMakeLists.txt`.
- **Never read, print, log or commit `secrets.defaults`**, or the `CONFIG_WIFI_SSID`/`CONFIG_WIFI_PASSWORD` lines of a generated `sdkconfig`. Check them by key name and length only.
- String values must be double-quoted. After changing the file, delete `<app>/sdkconfig` so the defaults are applied again.
- Credentials are compiled into the firmware: build output and `.bin` files contain them.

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
- OLED: SSD1306 0.96" 128x64, I2C 0x3C, powered from **3.3V** (not 5 V), SDA GPIO21, SCL GPIO22.
- HC-SR501: powered from VIN (5 V); OUT is a 3.3 V digital signal, HIGH while it detects motion. The hold time and sensitivity are set by the trimmer pots on the sensor, not in firmware. It needs ~30–60 s to warm up after power-on.
- External LED: GPIO → 220–330 Ω → LED anode, cathode → GND.

## Troubleshooting
- Stuck at `Connecting...` during flash: hold BOOT (IO0), tap EN, release BOOT.
- No serial port appears: install the CP2102 or CH340 USB-UART driver; try a data-capable USB cable.
- clangd shows "file not found" errors before the first build: there's no compile database yet; build the app first.
