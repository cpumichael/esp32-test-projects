# LCD component code review

Reviewed the ILI9341 driver at commit `8265010`, including the drawing API, the FNK0104B board profile, the screenshot caller, and the installed ESP-IDF v6.1.1 SPI implementation. The highest-priority fixes are to reject screenshots after failed transfers, release resources after failed initialization, and report backlight failures.

## P2

### Screenshots succeed after the panel fails to update

`lcd_flush()` releases the framebuffer mutex even when presentation fails. `lcd_snapshot()` checks that the framebuffer exists and that the mutex is available, then returns `ESP_OK` without checking the latched transfer error. A timeout can leave the panel showing the old frame or only some of the new bands while the screenshot endpoint returns the intended framebuffer as a successful BMP. The server remains running when the demo exits its drawing loop on that error. Check presentation status under the framebuffer lock before copying. Also distinguish an allocated framebuffer from one that has completed its first successful flush, since the HTTP server starts before the framebuffer is enabled. [Flush and snapshot](lcd.c#L236), [framebuffer activation](lcd.c#L255), [HTTP response](../../lcd_demo/main/web.c#L58), [startup order](../../lcd_demo/main/main.c#L1682).

### Failed initialization leaves SPI2 and DMA resources allocated

Once `spi_bus_initialize()` succeeds, subsequent failures return without releasing the resources acquired so far. If either DMA buffer allocation fails, for example, the other allocation and the completion semaphore can remain live and SPI2 is still registered. A retry then hits ESP-IDF's already-initialized bus check. Failures after panel creation can also leave `s_panel` non-null even though initialization never completed. Unwind acquired resources in reverse order, and publish driver readiness only after initialization succeeds. If failure occurs after a color transfer was queued, drain or stop that transfer before freeing anything its callback or DMA can access. [Bus and buffer allocation](lcd.c#L374), [panel initialization and first flush](lcd.c#L425).

### Backlight errors are reported as successful state changes

The GPIO fallback ignores errors configuring the output, and `bl_apply()` discards errors from both GPIO and LEDC writes. `lcd_init()` can log that the display is ready even if the backlight could never be driven. At runtime, the brightness getter reports the requested level because the cache is updated before the driver call. Check the fallback and hardware write results, log or return failures, and update the applied brightness only after a successful write. A board with no backlight pin can still use the existing no-op behavior. [Backlight initialization and writes](lcd.c#L320), [success and brightness state](lcd.c#L447).

## P3

### A failed gamma switch can leave half of a preset installed

The gamma selector and the positive and negative tables are separate SPI commands. If the positive table is written and the negative-table write fails, the getter still returns the previous preset even though its positive table is gone. The Gamma page redraws with that stale preset name. Restore the previous pair on failure and report an unknown gamma state if the restore also fails. A host probe injected failure on the negative-table write and observed the old preset ID with no restore commands. [Gamma writes](lcd.c#L945), [Gamma page caller](../../lcd_demo/main/main.c#L1514).

### Text clips visible pixels at the ends of proportional strings

The renderer uses total pen advance as the clipping box. The generated fonts contain glyphs whose visible ink extends beyond their advance or starts before the pen. A host probe found three nonzero pixels beyond the nine-column advance of a trailing Atkinson 16 `q`. A leading `j` also has ink to the left of its pen. Compute the drawing bounds from both pen advance and glyph ink extents, and keep the pen advance available for callers that lay out consecutive text. [Proportional text clipping and width](lcd.c#L716), [Atkinson 16 glyph metrics](../font/font_atkinson16.c#L338).

### Thick rectangular outlines can draw beyond their requested bounds

`lcd_frame()` uses the thickness directly for its strip geometry. For a 3×3 box and thickness 4, the bottom strip starts one row above the box and the top strip reaches one row below it. A zero-height box with positive thickness can also emit horizontal strips. Reject empty bounds and nonpositive thickness, and define an outline with no interior as a filled box. [Rectangular frame](lcd.c#L532).

### Full framebuffer updates open a new panel window for every DMA band

The full 320×240 framebuffer goes out in twelve 20-row bands. Each band calls `begin()`, which drains the prior transfer and reissues the window commands before sending pixels. The repository's historical 80 MHz benchmark recorded 21.831 ms and twelve windows for a framebuffer fill, versus 16.369 ms and one window for a direct fill. The separate windows deliberately limit the damage if the panel write cursor loses alignment. Evaluate bounded multi-band bursts at the supported 40 MHz setting and verify pixel correctness on the FNK0104B before expanding them. [Band presentation](lcd.c#L162), [queue drain](lcd.c#L121), [recorded benchmark](optimization.md#L68).

### Alternating between distant framebuffer regions sends intermediate pixels

The framebuffer tracks one dirty rectangle. Updating distant areas in the sequence A, B, A, B emits three regions before the caller's flush, even though only the two final regions need to be sent. These submissions also hold the framebuffer mutex, which can increase the time a screenshot waits. A host probe confirmed the three pre-flush submissions. Keep a small bounded set of dirty regions, merge within that set, and flush when the set fills or the caller explicitly presents. [Dirty-region handling](lcd.c#L199), [snapshot lock](lcd.c#L243).

## Verification

Host probes exercised the actual snapshot, gamma, glyph rasterization, outline geometry, and dirty-region logic with mocked hardware calls where needed. The performance comparison above comes from the repository's existing measurements. No new on-device timings or hardware fault-injection results were collected.
