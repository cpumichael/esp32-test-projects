# OLED component code review

Reviewed the SSD1306 component at commit `e6d046b`, its three app callers, and the ESP-IDF v6.1.1 panel and I²C implementations. The highest-priority issues are unchecked framebuffer dimensions, initialization failures that leave the I²C port allocated, and display transfers with no finite timeout.

## P2

### Unsupported dimensions can make the driver read past the framebuffer

The height setting accepts arbitrary integers. The framebuffer allocates `width × (height / 8)` bytes, rounding down, while the ESP-IDF draw routine transmits `width × height / 8` bytes. At 128×63, the buffer is 896 bytes and the requested transfer is 1,008 bytes. The pixel renderer can also address a final page that was never allocated. Widths above 128 exceed the controller's column range. Constrain Kconfig and add compile-time checks for widths of 1–128 and the supported 32- and 64-row layouts. [Geometry settings](Kconfig#L17), [page allocation](oled.c#L14), [pixel addressing](oled.c#L108), [full-frame transfer](oled.c#L250).

### Failed initialization leaves I²C resources allocated

If I²C panel I/O creation fails, the master bus remains allocated. Later failures can also leave the panel or its I²C device allocated. The bus handle is local, so a retry cannot clean up the first attempt and can exhaust the available ports. An initial framebuffer transfer failure also falls through to the “ready” log. Keep the handles local until initialization succeeds, release acquired resources in reverse order on failure, and reject display commands until the initial upload succeeds. [Resource acquisition](oled.c#L33), [initial upload and ready log](oled.c#L77), [public display commands](oled.c#L224).

### The 50 ms deadline covers only the probe

The probe maps every failure to `ESP_ERR_NOT_FOUND`, so a bus timeout looks like an absent panel. The I²C panel configuration also leaves `transaction_timeout_ms` zero, which the installed ESP-IDF treats as an infinite wait. A stalled transaction can therefore block the display task before the app's retry logic runs. Preserve the probe's error, use the wiring hint for a missing device, and set a finite transaction timeout that covers a full frame at the slowest supported clock. At 100 kHz, a 128×64 frame takes about 93 ms on the wire, including acknowledgments and the addressing transactions. [Probe and I²C setup](oled.c#L50), [clock range](Kconfig#L9), [PIR retry path](../../pir/main/pir_oled.c#L85).

### A warm reset can leave the panel stuck in forced-white mode

The board supplies no panel reset pin. A microcontroller reset during the demo's white phase can leave the powered SSD1306 in its `0xA5` mode. ESP-IDF's panel initialization does not send `0xA4`, and uploading the framebuffer only writes RAM. The intro can therefore remain white until the next command explicitly selects RAM display. Startup also turns the display on before clearing RAM, which can expose stale pixels. Select RAM display and write the initial black frame while the display is off, then turn it on. [Reset and initial presentation](oled.c#L71), [display override](oled.c#L272), [demo white/black loop](../../oled_demo/main/main.c#L63).

### The demo reports successful updates when display I/O fails

`oled_demo` ignores the results of its intro uploads, the final black-frame upload, and the white/black commands. It changes the LED and logs “white” or “black” even if the OLED command failed. If the black upload fails, the next successful `0xA4` can reveal the old intro instead of a black screen. Check these results, retry or transition to the demo's visible error indication, and update the LED only after the corresponding OLED operation succeeds. The ADC meter and PIR loop already check their regular updates. [Intro uploads](../../oled_demo/main/main.c#L20), [flash loop](../../oled_demo/main/main.c#L63), [ADC update](../../adc_oled/main/main.c#L327), [PIR update](../../pir/main/pir_oled.c#L85).

## P3

### A runtime redraw cannot restore controller settings after a panel power cycle

A failed upload invalidates the cached framebuffer, so the next attempt sends the full image. This repairs a partial RAM write if the panel remains configured. If the module loses power independently between polls, the controller can lose its horizontal addressing mode and display-enable settings. A later upload can succeed at the I²C layer and mark the framebuffer cache valid while the display is still blank or addressed incorrectly. Provide explicit reinitialization that restores configuration, RAM, and display mode. Use it after a known panel power cycle or when recovering from a transport failure. If silent panel resets must recover automatically, schedule a deliberate resync because an acknowledged RAM write cannot establish the controller's configuration. [Panel initialization](oled.c#L71), [RAM-only retry](oled.c#L250), [runtime mode commands](oled.c#L272).

### Rectangle clipping and text measurement disagree at API boundaries

`oled_rect()` adds the origin and dimensions in signed `int` before clipping. For example, UBSan flagged `oled_rect(1, 0, INT_MAX, 1, true)`. The text functions also disagree about nonpositive scales. At scale 0, `oled_text_width("A", 0)` returns zero, while the drawing call uses scale 1 and advances six pixels. Very large scales can overflow text coordinates and width calculations. Compute endpoints and pen positions in a wider type, share scale normalization, and bound the returned width and pen position. [Rectangle endpoints](oled.c#L150), [text drawing and measurement](oled.c#L192).

### Scaled text spends time on pixels that clipping will discard

For each lit font pixel at scale greater than one, the renderer issues `scale²` calls to `oled_pixel()`, including for a glyph that lies entirely off-screen. The driver already has a clipped page-mask fill that can write each scaled block without visiting its individual pixels. Reuse it for scaled glyphs and skip glyphs outside the visible rectangle. Keep the packed scale-1 path. [Page-mask fill](oled.c#L121), [scaled glyph loop](oled.c#L192).

### Dirty writes overpay for sparse changes

The planner allows one horizontal span per page and never merges across pages. Two changed pixels at opposite ends of a page send 140 I²C bytes under the driver's cost model. Two one-byte writes would send 26. A one-column change across all eight pages sends 104 bytes. One packed eight-byte window would send 20. Compare estimated wire cost for separate runs, adjacent-page rectangles, and a full frame. Use a bounded packing buffer for partial-width windows spanning more than one page. [Wire-cost model](oled.c#L14), [dirty-span planner](oled.c#L224).

### The intro title card is clipped on a supported 32-row panel

The configured 32-row layout is supported by the component, but the demo places its 21-pixel title at row 12 and the subtitle at row 44. The title extends a row beyond the screen and the subtitle is entirely off-screen. Fit the title scale and both vertical positions to `OLED_HEIGHT`. [Height setting](Kconfig#L21), [title card layout](../../oled_demo/main/main.c#L36).

## Verification

Host probes compiled the current component with mocked I²C and panel operations for 32-, 63-, and 64-row layouts. They verified the invalid framebuffer transfer length, retained bus after initialization failure, masked probe timeout, retained forced-white state, scale-zero mismatch, and both sparse transfer costs. UBSan reproduced the rectangle endpoint overflow. The I²C timeout and SSD1306 initialization behavior were checked against the installed ESP-IDF source. Wire costs are estimates. No hardware tests or new timings were collected.
