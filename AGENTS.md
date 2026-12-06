# AGENTS.md

ESP-IDF apps for several boards. Each app is a standalone ESP-IDF project, they share code through `components/`, and every app builds for every board profile in `boards/`:
- `esp32s`: Ai-Thinker ESP-32S (classic ESP32, Xtensa dual-core, rev v3.1, 4 MB). Tested; pins confirmed.
- `xiao_esp32c6`: Seeed Studio XIAO ESP32-C6 (RISC-V single-core, 4 MB flash) with an active-low GPIO15 user LED. Native USB uses `/dev/cu.usbmodem*`.
- `fnk0104b`: Freenove FNK0104B, ESP32-S3 rev v0.2 (Xtensa dual-core, 16 MB flash, 8 MB octal PSRAM, enabled in `board.defaults`) with a built-in ILI9341 SPI touch display, on `/dev/cu.usbmodem1101` (native USB). Tested with hello_world. Onboard LED: WS2812 on GPIO42 (from Freenove's example). External LED is -1 so no display pin gets driven; PIR/ADC/I2C pins are placeholders.

## Environment
- ESP-IDF v6.1.1, `idf.py` on `$PATH` once the IDF environment is loaded in the shell (`$IDF_PATH` = `~/.espressif/v6.1.1/esp-idf`).
- The chip target comes from the board profile (`CONFIG_IDF_TARGET` in `boards/<board>/board.defaults`); never run `set-target`.
- Serial ports: ESP-32S `/dev/cu.usbserial-0001` (CP2102). C6/S3 native USB `/dev/cu.usbmodem*`; DevKitC UART port `/dev/cu.usbserial-*`.

## Commands (run from repo root; `./idf.sh list` shows boards and apps)
- Always go through `./idf.sh <board> <app> <idf.py args>`, which runs `idf.py -C <app> -B <app>/build-<board> -DBOARD=<board> -DIDF_TARGET=<target from board.defaults> -DSDKCONFIG=<app>/sdkconfig.<board> ...`. The explicit target matters: `idf.py` resolves the chip **before** CMake runs, from `<app>/sdkconfig` or `<app>/sdkconfig.defaults`, else the default esp32, so it never sees `board.defaults`. `app.cmake` fails the configure if `IDF_TARGET` differs from the board's target. Check a build's real chip with `grep IDF_TARGET:STRING <app>/build-<board>/CMakeCache.txt`.
- Build: `./idf.sh <board> <app> build`; every app × board: `./idf.sh all build` (logs in `$TMPDIR/idf-sh-logs/`)
- Flash: `./idf.sh <board> <app> flash -p <port>`
- Monitor (interactive, needs a TTY): `./idf.sh <board> <app> monitor -p <port>` (exit with Ctrl-])
- Non-interactive serial capture: reset via RTS with pyserial from the IDF venv (`~/.espressif/tools/python/v6.1.1/venv/bin/python`) and read at 115200. The first read right after flashing may come back empty; retry.
- Reset an app's config for a board: delete `<app>/sdkconfig.<board>` (it's regenerated from the defaults on the next build)
- Config: `./idf.sh <board> <app> menuconfig` (only for experiments; persistent changes go in `board.defaults` or `<app>/sdkconfig.defaults`); Size: `./idf.sh <board> <app> size`

## Layout
- `boards/<board>/board.defaults`: sdkconfig fragment with `CONFIG_IDF_TARGET`, flash size, `CONFIG_BOARD_NAME`, `CONFIG_BOARD_LED_TYPE_{NONE,GPIO,WS2812}`, and all `CONFIG_BOARD_*_GPIO`. **All pin numbers live here**, never in apps or component Kconfig defaults.
- `cmake/app.cmake`: included by every app's `CMakeLists.txt` before `project()`. It reads `BOARD` (`-DBOARD`, else `$BOARD`, else `esp32s`), sets `SDKCONFIG=<app>/sdkconfig.<board>`, and sets `SDKCONFIG_DEFAULTS` = board.defaults → `<app>/sdkconfig.defaults` → `../secrets.defaults` (if `APP_USES_SECRETS`). It turns `APP_COMPONENTS` into `EXTRA_COMPONENT_DIRS`.
- `idf.sh`: wrapper described under Commands. Apps are detected as directories whose `CMakeLists.txt` includes `cmake/app.cmake`.
- `components/board/`: shared component.
  - `Kconfig` "Board" menu: `BOARD_NAME`, `BOARD_LED_TYPE` choice, `BOARD_LED_GPIO`, `BOARD_EXT_LED_GPIO` (-1 = none), `BOARD_PIR_GPIO`, `BOARD_ADC_GPIO`, `BOARD_I2C_SDA_GPIO`, `BOARD_I2C_SCL_GPIO` (ranges 0–48; validity is checked at runtime with `GPIO_IS_VALID_OUTPUT_GPIO`). The defaults equal the esp32s pins.
  - `include/board.h`: `BOARD_NAME`, `BOARD_*_GPIO` macros (`BOARD_LED_GPIO` is -1 when the LED type is None), `board_leds_init()`, `board_leds_set(bool)` (onboard LED, plain GPIO or WS2812 dim white through managed `espressif/led_strip` on RMT, plus the external GPIO LED), `board_log_chip_info()` (logs board name + chip).
- `components/wifi/`: `wifi_start()` (non-blocking STA connect, exponential-backoff reconnect, mDNS `<CONFIG_WIFI_HOSTNAME>.local` + `_http._tcp`), `wifi_is_connected()`, `wifi_ip_str()`. Kconfig: `WIFI_SSID`, `WIFI_PASSWORD`, `WIFI_HOSTNAME`, `WIFI_POWER_SAVE` (default y; turn it off in apps that serve requests, because modem sleep makes the board miss ARP and mDNS broadcasts and hosts see it as down). Depends on managed component `espressif/mdns` (`idf_component.yml`). Apps using it must set `CONFIG_MDNS_ENABLE_CONSOLE_CLI=n` in `sdkconfig.defaults`.
- `components/oled/`: SSD1306 128x64 over I2C, built on ESP-IDF's `esp_lcd` (`esp_lcd_new_panel_io_i2c` + `esp_lcd_new_panel_ssd1306`), with no LVGL or third-party libraries. `oled_init()` creates the I2C master bus on the board pins and probes `CONFIG_OLED_I2C_ADDR` (0x3C) first, returning `ESP_ERR_NOT_FOUND` with a wiring hint. Drawing (`oled_clear/fill/pixel/rect/text/text_width`) changes only a 1 KB framebuffer in SSD1306 page layout (byte `x + W*(y/8)`, bit `y%8`, set = lit). `oled_show()` pushes the whole buffer (measured: 25 ms at 400 kHz, 11 ms at 1 MHz; logged at init). `oled_all_on(bool)` sends SSD1306 0xA5/0xA4 (every pixel on / show RAM): an instant full-white with no transfer. Font: `font5x7.c`, ASCII 0x20–0x7E, 6*scale px per char. Kconfig "OLED display": `OLED_I2C_ADDR`, `OLED_I2C_HZ` (default 400000, the spec maximum; `oled_demo` sets 1000000, which is out of spec but tested OK on this module), `OLED_WIDTH`, `OLED_HEIGHT`.
- `components/lcd/`: ILI9341 320x240 landscape over SPI2 (`espressif/esp_lcd_ili9341`), only on boards with `CONFIG_BOARD_LCD_ILI9341` (stubs elsewhere). Pixels go through two 320x20-line DMA buffers in byte-swapped RGB565; `lcd_enable_framebuffer()` adds a 150 KB PSRAM framebuffer that tracks changed areas (`lcd_demo` enables it whenever `CONFIG_SPIRAM` is set). `lcd_snapshot(dst, timeout_ms)` copies it (RGB565, normal byte order) from any task: the drawing task holds a frame lock from its first framebuffer write until `lcd_flush()`, so a snapshot only ever shows complete updates. Each draw sets the window once (CASET/RASET/RAMWR via `esp_lcd_panel_io_tx_param`/`tx_color`) and streams chunks with `tx_color(-1, ...)`, which esp_lcd queues without waiting; `draw_bitmap` would block before each chunk. Drawing calls return once queued; `lcd_flush()` waits for the DMA. SPI runs at 40 MHz, because 80 MHz corrupted pixels on the FNK0104B. A full fill takes about 31.6 ms; `lcd_demo` logs a benchmark at boot, and `components/lcd/optimization.md` has the measurements. Widget primitives (all clipped, and working in both direct and framebuffer mode through the internal `draw_rows()` helper): `lcd_bitmap()` (RGB565 in normal C order), `lcd_bitmap1()` (1-bit icons, fg/bg), `lcd_text_font()`/`lcd_text_font_width()`/`lcd_font_height()` (anti-aliased, fills the text box with bg), and `lcd_round_rect()`/`lcd_round_frame()` (anti-aliased corners; without the framebuffer the area outside the corners gets bg), and `lcd_round_layers()`/`lcd_round_box()` for overlapping shapes (a knob on a track, a fill inside a border). Those are composited in one pass, because drawing a second rounded shape on its own paints its corner area with a flat bg and leaves square artifacts. The default UI theme is **Midnight** (bg 14,18,30; surface 32,40,64; accent 0,170,255), and button labels use Atkinson Bold 18. Text on accent fills (`on_accent`) is black for the light accents (Midnight, Ocean, Rose), because white on them is too low in contrast. Pressed buttons show while the finger is down (normal again if it slides off; the action runs on release over the button): primary darkens its accent by 50 % (a black label turns white while pressed), secondary and neutral get an accent tint, so the change is visible even in themes whose text colour matches the accent. `lcd_set_brightness(0..100)` drives the backlight with LEDC PWM (timer 3, channel 7, 20 kHz, duty = (percent/100)^2.2, at least one PWM step); `lcd_backlight(bool)` turns it off and back to the last level. `lcd_set_gamma(curve)` switches the panel gamma live (0 Espressif, the default and best for photos on the FNK0104B; 1 Freenove, which looks washed out; 2 Adafruit). The `lcd_demo` Gamma page shows test patterns and switches curves on tap.
- `components/font/`: `font5x7` (fixed 5×7, used by `oled` and `lcd_text`) and the UI font, Atkinson Hyperlegible, chosen on the FNK0104B over DejaVu, Inter, Roboto, Noto, Open Sans, Plex, Source Sans, Lato, Fira and Ubuntu: `font_atkinson12/14/16/24` and `font_atkinson_bold12/16/24/40` in `font.h` (4-bit alpha, ASCII 0x20–0x7E). The `font_*.c` files are generated by `tools/fontgen.py <ttf> <px> <name> <out.c> [--axis wght=700] [--license TEXT]`; the TTF comes from github.com/google/fonts `ofl/atkinsonhyperlegible`. It needs Pillow in a throwaway venv (not the IDF one). Don't edit the generated files and don't commit TTFs. List new `font_*.c` files in `components/font/CMakeLists.txt` (ESP-IDF evaluates component CMake files in script mode, so a GLOB with CONFIGURE_DEPENDS fails); apps only link the fonts they use. The license is in `licenses/Atkinson-OFL.txt`.
- `oled_demo/`: boot intro (zooming rectangles, then "ESP32 / OLED OK"), then full-screen white/black every 1 s via `oled_all_on` (no frame transfers) with the LEDs following. Fast LED blink means `oled_init` failed.
- `adc_oled/`: reads `BOARD_ADC_GPIO` with `adc_oneshot` (16-sample average) and shows the value + bar on the OLED every 100 ms. The XIAO ESP32-C6 uses `BOARD_ADC_CAL_BUTTON_GPIO` (D3/GPIO21) to capture 100-sample potentiometer endpoints, maps the range to 0–4096, and stores calibration in NVS.
- `lcd_demo/`: FNK0104B gallery (photo, rings, gamma, widgets, fonts, themes) and touch canvas. It joins Wi-Fi (`APP_USES_SECRETS`, hostname `lcd-demo`) and serves `GET /` (viewer with auto-refresh) and `GET /screenshot.bmp` (the current screen as a 16-bit RGB565 BMP, 153,666 bytes, from `lcd_snapshot`; 503 without a framebuffer or LCD). The Widgets status bar and the Themes Wi-Fi row show the board's IP. Wi-Fi power save is off. Custom `partitions.csv` with a 3 MB app, since Wi-Fi puts it over 1 MB.
- `hello_world/`: logs "Hello world!" + board/chip info, blinks the LEDs at 1 Hz with a tick log. Uses `board` only. The first thing to flash on a new board.
- `pir/`: polls the HC-SR501 OUT pin (pull-down, 50 ms) and logs motion transitions. `PIR_OUTPUTS` selects `led`, `httpd`, `oled`, and `zigbee` at build time. Default `led,httpd,oled`; Zigbee requires `xiao_esp32c6`. `idf.sh` adds a build and sdkconfig suffix for other combinations. The HTTP and OLED tasks share `pir_state_get()`. HTTP serves the dashboard at `GET /` and JSON state at `GET /api/state`. Zigbee reports occupancy on endpoint 1 and stores pairing in `zb_storage` (fixed offset across the PIR builds).
- Each app: `CMakeLists.txt` sets `APP_COMPONENTS` to exactly the shared components it uses (so apps don't pull in each other's dependencies), optionally `APP_USES_SECRETS ON`, includes `../cmake/app.cmake`, then `project(<name>)`. `sdkconfig.defaults` holds app-only settings (no flash size or pins), plus `main/`.
- Generated and git-ignored: `**/build-*/`, `**/sdkconfig.*` (except `sdkconfig.defaults`; generated configs contain the Wi-Fi credentials), `**/managed_components/`, `**/dependencies.lock` (plus legacy `**/build/`, `**/sdkconfig`). The kit PDF (`*.pdf`) and `*-resume.txt` are also ignored and must not be committed.

## Secrets (Wi-Fi credentials)
- They live in `secrets.defaults` at the repo root (git-ignored); `secrets.defaults.example` shows the format. Apps that need Wi-Fi append it to `SDKCONFIG_DEFAULTS` in their `CMakeLists.txt`.
- **Never read, print, log or commit `secrets.defaults`**, or the `CONFIG_WIFI_SSID`/`CONFIG_WIFI_PASSWORD` lines of a generated `sdkconfig`. Check them by key name and length only.
- String values must be double-quoted. After changing the file, delete `<app>/sdkconfig.<board>` so the defaults are applied again.
- Credentials are compiled into the firmware: build output and `.bin` files contain them.

## Adding an app
1. Copy an existing app directory, change `project(<name>)` and `APP_COMPONENTS` in its `CMakeLists.txt`.
2. List `board` (plus any IDF components whose headers you include) in `main/CMakeLists.txt` `REQUIRES`.
3. New pins: add a `CONFIG_BOARD_*` option to `components/board/Kconfig` + a macro in `board.h`, and set it in **every** `boards/*/board.defaults`.
4. Check with `./idf.sh all build`, and add the app to the table in `README.md`.

## Adding a board
1. Add `boards/<name>/board.defaults` (copy one with the same chip family; set `CONFIG_IDF_TARGET`, flash size, name, LED type and every pin).
2. `./idf.sh all build <name>`, then flash `hello_world` and check the log and LED.
3. Add it to the Boards tables in `README.md` and the list at the top of this file.

## Conventions
- For ESP32-S3 PIE SIMD work, see [esp32s3-pie-simd](tools/agents/skills/esp32s3-pie-simd/SKILL.md).
- Shared, board-level code goes in `components/board`; app-specific code goes in `<app>/main`.
- Persistent config changes go in `<app>/sdkconfig.defaults` or Kconfig defaults, never only in the generated `sdkconfig`.
- Log with `ESP_LOGI/W/E` (`esp_log.h`), not `printf`.
- Delay with `vTaskDelay(pdMS_TO_TICKS(ms))`; never busy-wait in tasks.
- Use `PRIu32`/`PRId64` etc. from `<inttypes.h>` in format strings.
- Commits: no Co-Authored-By / attribution trailers.

## Hardware notes
- Board and kit references: [Freenove FNK0104B](tools/agents/skills/Freenove-FNK0104B.md), [LAFVIN ESP32 starter kit](tools/agents/skills/LAFVIN-ESP32-Basic-Starter-Kit.md), and [Seeed XIAO ESP32C6](tools/agents/skills/Seeed-XIAO-ESP32C6.md).
- FNK0104B LCD: needs `CONFIG_BOARD_LCD_ILI9341_ALT_INIT=y` (TFT_eSPI's ILI9341_2 power/VCOM/gamma sequence, which Freenove's setup uses). With Espressif's default init, bright shapes leave shadows on pure-black backgrounds. After adding a Kconfig option, run `./idf.sh <board> <app> reconfigure` so an existing `sdkconfig.<board>` picks it up.
- OLED: SSD1306 0.96" 128x64, I2C 0x3C, powered from **3.3V** (not 5 V); SDA/SCL per board profile (esp32s: GPIO21/22).
- HC-SR501: powered from VIN/5V; OUT is a 3.3 V digital signal, HIGH while it detects motion. The hold time and sensitivity are set by the trimmer pots on the sensor, not in firmware. It needs ~30–60 s to warm up after power-on.
- External LED: GPIO → 220–330 Ω → LED anode, cathode → GND.

## Troubleshooting
- Stuck at `Connecting...` during flash: hold BOOT (IO0), tap EN, release BOOT.
- No serial port appears: install the CP2102 or CH340 USB-UART driver; try a data-capable USB cable.
- clangd shows "file not found" errors before the first build: there's no compile database yet; build the app first.
