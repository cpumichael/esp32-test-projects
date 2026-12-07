# lcd_demo code review

Reviewed the gallery, touch interactions, Home Assistant controls, and screenshot server at commit `efaca0f`, including the shared code those paths call. The highest-priority issue is a division by zero when opening a color-temperature light before its first state update. Touch read errors can also execute release actions, and screenshot timeouts can return pixels copied during a redraw.

## P1

### Opening a light before its first state update can abort the demo

The entity parser zero-initializes the cached Kelvin range. The 2000–6500 K fallback is installed only when Home Assistant publishes a state. The Home page lets users open a configured light while Home Assistant is offline or still connecting. If the first tab is White, the initial render computes the knob position by dividing by `max_kelvin - min_kelvin`, which is zero. A host probe using the real parser and the knob-position expression reproduced the undefined behavior with UBSan. Initialize the fallback before the first render and guard the position calculation against a nonpositive range. [Entity initialization](../components/homeassistant/ha_core.c#L108), [Kelvin defaults](../components/homeassistant/ha_core.c#L229), [slider calculation](main/main.c#L913), [Home navigation](main/main.c#L1363).

## P2

### Touch read failures can commit a tap

`touch_read()` returns false for both a failed I²C read and a confirmed release. The Home page, preset buttons, and color swatches use false to end a gesture and can commit an action using the last in-bounds sample. A failed poll while a finger is down can therefore send a light command, and a successful poll while that same finger is still down can start a second gesture. Expose a separate read-error result and cancel the gesture on error until a clean release is observed. [Touch read](../components/touch/touch.c#L68), [button tracking](main/main.c#L642), [Home gesture handling](main/main.c#L1343).

### Screenshots can report success with a partial update

If a draw holds the frame mutex beyond 500 ms, `lcd_snapshot()` copies the live framebuffer without the mutex and returns success. An HTTP request can receive a 200 BMP containing a partial frame or pixels from different updates. Return `ESP_ERR_TIMEOUT` when the mutex cannot be acquired so the existing HTTP 503 path can respond without reading the framebuffer. Also return the actual send status from that 503 path and from the terminating BMP chunk. [Framebuffer snapshot](../components/lcd/lcd.c#L241), [screenshot response](main/web.c#L54), [final chunk](main/web.c#L103).

### A Home Assistant update during page entry can be missed

Both Home and Light capture the generation after rendering and flushing their first frame. A pushed update can arrive after the page copied its entity state but before it reads the generation. The UI then treats the newer generation as already displayed and can stay stale until a later update. Capture the generation before reading and rendering the page state, including the initial Wi-Fi flag for Home, so a concurrent update triggers another pass. [Light page entry](main/main.c#L1133), [gallery page entry](main/main.c#L1280).

### Rejected light edits can remain on screen

A slider, preset, or swatch updates local state and starts the three-second hold even when the command is rejected immediately, such as when Home Assistant is disconnected or the queue is full. The worker also drops the service-call result. Resync only replaces attributes that Home Assistant supplied, so an off light that reports no brightness or color can keep displaying the unsent value indefinitely. Preserve the last confirmed display values, discard a rejected edit, and surface both local queue failures and remote service failures on the Light page. [Light state sync and send](main/main.c#L1035), [light command worker](../components/homeassistant/homeassistant.c#L510).

### Home Assistant startup can leave controls permanently busy

`ha_start()` sets its started flag and ignores both task creation results. If the connection task starts and the command worker fails to allocate, Home Assistant can reach ready and accept commands into a queue nobody drains. Light controls can stay busy indefinitely, and the same worker is responsible for expiring pending toggles. Make worker creation a prerequisite for accepting commands, check both task creation results, and roll back failed startup so it can be reported and retried. [Home Assistant startup](../components/homeassistant/homeassistant.c#L579), [pending command cleanup](../components/homeassistant/homeassistant.c#L530).

### Home hides configured entities after the seventh entry

The client accepts up to 24 entities and subscribes to all of them. Home advertises that full count, but both rendering and hit testing stop at seven rows and there is no paging or scrolling. An eighth entity consumes a subscription and remains inaccessible from the display. Add paging or scrolling and apply the same visible offset to rendering and hit testing. [Client limit](../components/homeassistant/ha_core.h#L12), [Home rendering and hit testing](main/main.c#L788).

### Unrelated Home Assistant updates trigger expensive LCD transfers

Home redraws every visible row on any generation change. Light redraws all 76,800 pixels when idle and outside its hold, even for a change to an entity on a different page. At 40 MHz, one 320×240 RGB565 frame takes about 31 ms in pixel data alone, before drawing and command overhead. The same loop polls for touch and waits for the flush, so frequent sensor updates can delay touch processing. Compare a screen's new display state with the last rendered state and redraw only changed rows or controls. [Light update loop](main/main.c#L1144), [Home update loop](main/main.c#L1308), [SPI clock configuration](../boards/fnk0104b/board.defaults).

## P3

### The screenshot viewer loses or duplicates its refresh schedule

Auto-refresh schedules its next request only on image load. One failed request stops automatic refresh until another load succeeds. A manual refresh during the pending interval can add a second timer, and switching Auto off leaves scheduled callbacks free to request more screenshots. A Node harness using the shipped script confirmed duplicate timers, requests after disabling Auto, and the missing error handler. Retain a single timer, cancel it when Auto is disabled or Refresh is clicked, and retry after either a load or an error while Auto remains enabled. [Viewer script](main/web.c#L20).

### Gradient slider drags regenerate unchanged pixels

Every knob move recomputes every gradient column and writes the entire ten-row track. On the Kelvin slider that means 272 evaluations of the color conversion, including logarithms or powers, for each rendered drag step. A hue drag also repaints the saturation slider, whose gradient does depend on hue. Cache each gradient by its actual inputs and restore the old knob region from the cached track in framebuffer mode. This cost follows from the draw path. Its contribution to drag latency requires a board measurement. [Kelvin conversion](main/main.c#L854), [gradient drawing](main/main.c#L926), [hue redraw](main/main.c#L1098).

## Verification

- `./idf.sh fnk0104b lcd_demo build` passed with ESP-IDF v6.1.1.
- `tools/test_ha.sh` passed all 158 host checks.
- Targeted host checks reproduced the Kelvin division by zero and the viewer timer behavior.
- Findings about touch, LCD transfers, and Home Assistant task scheduling come from source inspection. No board was flashed, no live Home Assistant calls were made, and no on-device timings were collected.
