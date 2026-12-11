# lcd_demo concurrency architecture

Written 2026-12-10 from the code at commit 4a604ff and from `lcd_demo/sdkconfig.fnk0104b` (FNK0104B, ESP32-S3). It was not checked on the board: `/api/stats` was unreachable when this was written. Priorities marked † are ESP-IDF defaults, not values set in this repo. Line numbers refer to that commit.

## 1. Tasks

| Task | Created at | Priority | Core | What it does |
|---|---|---|---|---|
| `main` (`app_main`) | ESP-IDF | **1** | **0** (`CONFIG_ESP_MAIN_TASK_AFFINITY_CPU0`) | Everything in the UI: polls touch, recognizes gestures, updates widgets, renders, sends LCD SPI and DMA, backlight, gamma, panel sleep, and CPU frequency scaling. Startup is `main.c:1809`, the UI loop runs forever at `main.c:1881` |
| `httpd` | `web_start` `web.c:182` | 5 | any | One task for every HTTP handler: `/`, `/screenshot.bmp` (`web.c:81`), `/api/stats` (`web.c:158`) |
| `websocket_task` | `esp_websocket_client_start` (`homeassistant.c:559`) | 5 | any | HA socket. Our `on_ws_event` (`homeassistant.c:302`) runs here: frame reassembly, cJSON parsing, diff apply, `publish()` into the cache, and auth and subscribe sends |
| `ha_cmd` | `homeassistant.c:584` | 4 | any | Takes queued toggles and light commands, makes one blocking service call at a time, ends toggles that time out |
| `ha_start` | `homeassistant.c:620` | 4 | any | Polls `wifi_is_connected()` every 500 ms until the client starts, then deletes itself |
| `wifi_reconnect` | `wifi.c:307` | 5 | any | Connects and reconnects with backoff, and rotates APs |
| `settings` | `settings.c:111` | 1 | any | Debounced NVS writes |
| `Tmr Svc` | FreeRTOS | 1 | any | Runs the `sysstats` 1 s sampler callback (`sysstats.c:36`) |
| `mdns` | managed component | 1 | 0 | mDNS |
| `sys_evt` | ESP-IDF | 20† | 0† | Default event loop: Wi-Fi and IP handlers in `wifi.c:181` and `wifi.c:203` |
| `tiT` (lwIP tcpip) | ESP-IDF | 18 | any | TCP/IP stack. It does the copy into TCP buffers for socket sends (lwIP internals; not verified here) |
| `wifi` | ESP-IDF | 23† | 0 | Wi-Fi driver |
| `esp_timer` | ESP-IDF | 22† | 0 | esp_timer callbacks. The app registers none |

**What each job runs on:**
- **Touch input, gestures, widgets, rendering, CPU scaling:** all in `main`, one after another, in one loop. There is no separate input or render task.
- **HTTP:** `httpd`.
- **HA events:** `websocket_task`, which writes the cache. `main` reads the cache by polling.
- **HA commands:** `ha_cmd`.
- **CPU frequency scaling:** `main` calls `esp_pm_configure` from `screen_off()` (`main.c:1462`, `main.c:1519`).

## 2. Architecture diagram

```
                         ┌──────────────────────────── core 0 pinned ───────────────────────────┐
                         │ wifi(23)  esp_timer(22)  sys_evt(20)  mdns(1)                        │
                         │                                                                      │
 FT6336 ──I2C poll 20ms──┼─► main (prio 1)                                                      │
 BOOT GPIO ──poll────────┼─►  gallery()/draw_canvas()/light_page()/screen_off()                 │
                         │     │ draw → s_frame (PSRAM) ──lcd_flush──► SPI DMA ──► ILI9341      │
                         │     │ lcd_set_brightness ──► LEDC        esp_pm_configure ──► CPU MHz │
                         └─────┼────────────────────────────────────────────────────────────────┘
                               │ holds s_frame_lock from first draw until lcd_flush
         ┌─────────────────────┼───────────────────────────────┐
         │ settings_set()      │ ha_toggle()/ha_light_set()    │ polls every 20 ms:
         │ (spinlock + notify) │ (s_lock + s_cmds queue)       │ ha_generation(), wifi_is_connected()
         ▼                     ▼                               │
   settings(1) ──► NVS    ha_cmd(4) ── call(): s_call_mx ──────┼──► esp_websocket_client_send_text
                               ▲   waits s_call_done (≤5 s)    │          │
                               │                               │          ▼
                               └──── result / s_call_done ◄────┴── websocket_task(5)
                                                                   on_ws_event → parse → publish()
                                                                   (holds client lock, takes s_lock)
   Tmr Svc(1) ── sample() ──► s_snap[2] ──spinlock flip──┐
                                                         ▼
   browser ──TCP──► tiT(18) ◄──► httpd(5) ── /api/stats: sysstats_get (spinlock memcpy)
                                    └──── /screenshot.bmp: take s_frame_lock (≤500 ms) → copy
                                          150 KB → release → httpd_resp_send (blocks on TCP)
   sys_evt(20) ── Wi-Fi/IP events ──► wifi s_lock (spinlock) ──notify──► wifi_reconnect(5)
```

## 3. Shared resources

| Resource | Kind | Protects | Taken by | Held for | Blocking work while held? |
|---|---|---|---|---|---|
| `s_frame_lock` (`lcd.c:69`) | mutex (priority inheritance) | `s_frame`, `s_dirty`, `s_frame_presented`, `s_draw_error` | `main`, taken implicitly by the first `mark_dirty` (`lcd.c:228`) or `lcd_draw_rgb565_frame` (`lcd.c:720`) and released in `lcd_flush` (`lcd.c:252`) | From the first draw call until `lcd_flush` returns. That covers all rendering in between, **plus SPI DMA of the dirty regions** (about 31.6 ms for a full screen) | **Yes, peripheral I/O.** `present_dirty` and `wait_seq` wait on DMA completion with 100 ms timeouts each. `mark_dirty` can also present early when there are more than 4 dirty regions (`lcd.c:247`) |
| `s_frame_lock` (same lock) | | | `httpd` in `snapshot()` (`lcd.c:267`), with a 500 ms timeout (`web.c:101`) | Copying 150 KB PSRAM→PSRAM (logged as `copy`) | **No.** Released before `httpd_resp_send` (`web.c:137`) |
| `s_done` (`lcd.c:530`) | counting semaphore, given from the ISR | DMA completions | `main` only | n/a | It is the DMA wait itself |
| HA `s_lock` (`homeassistant.c:43`) | mutex | entity cache, `s_generation`, `s_state`, `s_call`, light want/queued/status | `main` (`ha_generation`, `ha_connected`, `ha_entity_get`, `ha_toggle`, `ha_light_set`, `ha_light_status`); `websocket_task` (`publish`, state changes, call results); `ha_cmd` | Struct copies, plus loops over ≤ `HA_MAX_ENTITIES` in `publish` and in the timeout sweep | No. JSON parsing (`ha_core_ws_message`) runs before the lock is taken, and `call()` releases it before sending (`homeassistant.c:370`) |
| `s_call_mx` (`homeassistant.c:44`) | mutex | one service call at a time | `ha_cmd` only in this app (`ha_set_on`/`ha_set_value` aren't called from main.c) | **Up to 2 s send + 5 s wait for the result** | **Yes, network**, by design |
| `s_call_done` | binary semaphore | call result handoff | given by `websocket_task`, taken by `ha_cmd` | n/a | |
| `s_cmds` (`homeassistant.c:47`) | queue, 8 ints | main → `ha_cmd` | `xQueueSend(…, 0)` from main, never blocks; `ha_cmd` receives with a 250 ms timeout | n/a | |
| websocket client `lock`/`tx_lock` (managed component, `esp_websocket_client.c:1108`, `:715`) | recursive mutexes | socket | `websocket_task` holds `lock` **while it dispatches our DATA handler**; `ha_cmd` sends take them with a 2 s timeout | Handler time, including parsing up to 16 KB of JSON | Yes, socket I/O inside the library |
| `settings` `s_lock` (`settings.c:21`) | spinlock | values and debounce state | `main` (`settings_set`), `settings` task | Microseconds | No. The NVS write is outside it (`settings.c:60`) |
| `sysstats` `s_lock` (`sysstats.c:31`) | spinlock | `s_pub` and the published snapshot | `Tmr Svc` (pointer flip), `httpd` (one ~1.8 KB memcpy) | Microseconds | No |
| `wifi` `s_lock` (`wifi.c:38`) | spinlock | IP, association, backoff, avoid list | `sys_evt`, `wifi_reconnect`, `main`/`ha_start`/`httpd` via `wifi_is_connected` and `wifi_ip_copy` | Microseconds (copies at most a small avoid list) | No |
| `s_frame_available` (`lcd.c:65`) | atomic, release/acquire | publishes the `s_frame` pointer | `main` writes it once, `httpd` reads it | | |
| `web.c` `s_bmp`, `s_send`; `lcd.c` `s_snap_*_us` | plain statics | | `httpd` only | | Safe only because there is one `httpd` task |
| UI state: `s_lp`, `s_home_rows`, `s_theme`, `poll_gesture`'s `cancelled`, `lcd.c` `s_brightness`/`s_asleep`/`s_bl_on` | plain statics | | `main` only | | |

**Lock order.**
- `ha_cmd` holds `s_call_mx`, then takes `s_lock` (briefly) or the client lock (while sending).
- `websocket_task` holds the client lock, then takes `s_lock`.
- `main` takes only `s_lock`, or only `s_frame_lock`, never both.
- `httpd` takes only `s_frame_lock`, or only the sysstats spinlock.

Nobody takes `s_call_mx` or the client lock while holding `s_lock`, so there is no cycle and no deadlock path.

## 4. How events and state changes travel

| From → to | Mechanism | Latency |
|---|---|---|
| Touch → UI | **Polled, nothing buffered.** `touch_poll` reads the controller's *current* state over I2C (`touch.c:113`); `poll_gesture` (`main.c:42`) is called every 20 ms (100 ms when the screen is off). Gestures are built from consecutive polls inside nested loops in `gallery`, `track_press_hit`, `slider_drag`, `lp_drag` and `lp_release` | Poll interval plus however long `main` was busy |
| HA → UI | `websocket_task` → `publish()` bumps `s_generation` under `s_lock`. `main` **polls** `ha_generation()` every 20 ms on Home (`main.c:1583`) and the Light page (`main.c:1344`), then rereads with `ha_entity_get` | ≤ 20 ms plus render time |
| UI → HA | `ha_toggle` and `ha_light_set` update the cache right away (an optimistic `pending` state), then `xQueueSend(…, 0)` → `ha_cmd` → `call()` → socket. Light values merge in `s_light_want` while queued | Light sends are ≥ 250 ms apart |
| Wi-Fi → UI | `sys_evt` writes `s_ip` under the spinlock; `main` polls `wifi_is_connected()` | ≤ 20 ms on Home |
| UI → NVS | `settings_set` → task notify → `settings` writes 2 s after the last change | 2 s |
| Kernel → `/api/stats` | `Tmr Svc` samples every 1 s into a double buffer; `httpd` copies the latest one | Pull |
| Framebuffer → `/screenshot.bmp` | Pull: `httpd` takes `s_frame_lock` and copies | Pull |

## 5. Can sustained screenshot requests delay or block touch and LCD updates?

**What the code does:**
- The HTTP send (about 95 % of a request, measured earlier) runs with no app lock held. `httpd` shares only `s_frame_lock` with `main`, and holds it only for the copy.
- If `main` reaches a draw call during that copy, `mark_dirty` blocks it (`portMAX_DELAY`) until the copy finishes. Since `main` also polls touch, input stops for that long too. That can happen at most once per request (about once a second with auto-refresh).
- If `httpd` instead waits on a lock `main` holds, `main` inherits priority 5 until it calls `lcd_flush`.
- Nothing in the code can block `main` *indefinitely* because of HTTP. All lock waits are bounded by the copy time.

**Possible effects (not measured):**
1. **CPU preemption on core 0.** `main` has the lowest application priority (1) and is pinned to core 0, which also runs the Wi-Fi driver (23). `tiT` (18) and `httpd` (5) can run there too. A screenshot pushes 150 KB through lwIP and Wi-Fi TX, and every cycle of that on core 0 delays `main`. Watching `/api/stats` (per-core load, `main` CPU) during auto-refresh would quantify it.
2. **PSRAM bandwidth.** The snapshot copy (PSRAM→PSRAM) and lwIP's copy out of `s_bmp` (PSRAM) compete with `main` rendering into the PSRAM framebuffer, which could slow rendering while a request runs.
3. **Lost taps.** Touch isn't buffered, so a press-and-release that fits entirely inside a stall of `main` is never seen. Stalls from (1) and (2) are probably a few ms against a ~100 ms tap, so this is unlikely to show up from screenshots alone. Long renders such as the photo page are more likely to cause it.

## 6. Problems found, by type

**Observed, and safe today:**
- No deadlock cycle (see the lock order above).
- Every draw path followed flushes right after drawing, before any touch wait: `gallery`, `track_press_hit`, `slider_drag`, `slider_set_brightness`, `lp_drag`, `lp_update`, and `update_home` with its `changed` return. So `s_frame_lock` is never held while waiting for a finger.
- The mutexes have priority inheritance. Spinlocks cover only copies of a few µs.
- `sysstats` double buffer: the writer fills the unpublished buffer outside the lock, and readers copy under the lock, so a reader never sees a half-written sample.
- HA fields read without the lock (`s_entities[i].type`, `controls`, `id`, `s_count`) never change after `ha_init`.

**Possible problems (none observed failing):**

1. **Rendering and input share one task, and it has the lowest priority.** Touch latency is whatever `main` spent rendering, plus anything that preempted it on core 0. Examples: a full-screen flush (about 31.6 ms), the JPEG decode in `show_photo` (`main.c:220`), or `slider_sweep`.
2. **`s_frame_lock` is taken by any drawing call and released only by `lcd_flush`.** Correctness depends on every caller flushing before it blocks. That holds today, but nothing enforces it. A future path that draws and then waits for touch would hold the lock with no time limit, and every screenshot would return 503 after 500 ms. The lock is also held across SPI DMA waits, so a screenshot can wait one full present (≥ 31.6 ms), and up to 100 ms per DMA wait if the bus stalls.
3. **HTTP has one worker.** A slow or stalled client blocks `/api/stats` and every other request for up to `send_wait_timeout` (5 s per send). Screenshots also queue behind each other. This affects HTTP only, not the UI.
4. **HA receive and send share the client lock.** `websocket_task` runs our cJSON parse while holding the library's `lock`, so `ha_cmd` sends (and the library's own ping and pong) wait behind large state messages. `ha_cmd` can also sit in `call()` for up to 7 s. That delays later queued commands, but the UI never waits on it, because `ha_toggle` and `ha_light_set` don't block.
5. **NVS writes from `settings`.** A flash write turns off the cache on both cores for its duration, which stalls PSRAM and flash-resident code, including `main`. Debouncing means this happens at most once, 2 s after the slider stops. The stall hasn't been measured.
6. **Screen off.** `esp_pm_configure` runs while Wi-Fi and HTTP are active (a supported API). Screenshot throughput at 80 MHz has never been measured. `/screenshot.bmp` keeps serving the last frame while the panel is asleep, because `s_frame_presented` stays true.
7. **Safe only because there is one HTTP task.** `s_snap_wait_us`/`s_snap_copy_us` (`lcd.c:263`), `s_bmp` and `s_send` (`web.c`) are unsynchronized statics. Calling `lcd_snapshot` from a second task, or setting httpd to more than one worker, would make them data races. The counting send override is installed on the session; if a client ignores `Connection: close` and reuses the socket, later requests on that socket add to the screenshot counters. That skews the stats but isn't a memory race.
8. **Starvation.** None found. `main`, `settings`, `Tmr Svc` and `mdns` all run at priority 1, and `main` sleeps at least 10–20 ms on every loop. With an `IDLE0` watchdog check, a future CPU-bound UI loop without delays on core 0 would trip the 5 s task watchdog.

## 7. Next measurement

Possible problems 1 and 2 need numbers from the board. During sustained screenshots (the viewer's 1 s auto-refresh), poll `/api/stats` and watch the per-request screenshot log line while measuring touch-to-draw latency.
