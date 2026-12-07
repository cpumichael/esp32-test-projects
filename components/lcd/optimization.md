# LCD driver optimization (FNK0104B, ILI9341 over SPI)

The LCD driver was made faster: a full-screen fill went from 33.5 ms at 40 MHz to 16.3 ms at 80 MHz, close to the 15.4 ms the SPI bus allows. This note records the measurements, what changed and why, and options for later.

## Results

Numbers come from the benchmark that `lcd_demo` logs at boot. Each figure is the average over the loop (4 fills, 100 rects, 10 of each text) and includes `lcd_flush()`, so the DMA transfers have finished. Measured on the Freenove FNK0104B (ESP32-S3 rev v0.2), RGB565, 320x240 landscape.

| | Before (40 MHz) | New driver, 40 MHz | New driver, **80 MHz** |
|---|---|---|---|
| Full-screen fill | 33.5 ms (29.8 fps) | 31.6 ms | **16.3 ms (61.5 fps)** |
| 12×12 rect (finger dot) | 253 µs | 237 µs | 209 µs |
| 26 chars, scale 2 | 2.54 ms | 2.37 ms | 1.49 ms |
| "FNK0104B", scale 5 | 4.85 ms | 3.82 ms | 2.13 ms |

The SPI bus sets the floor. A full frame is 320 × 240 × 2 = 153,600 bytes, which takes 30.7 ms at 40 MHz and 15.4 ms at 80 MHz. After these changes a fill is within about 1 ms of that limit.

## The bottleneck is the SPI bus, not the CPU

Filling a 6,400-pixel buffer takes the CPU a few microseconds, while sending it takes milliseconds. So the speed comes from a faster bus clock and from keeping the bus busy without gaps. PIE SIMD (the `esp32s3-pie-simd` skill) would not help this driver as it is.

## What changed and why

1. **One window per draw, then stream the chunks.**
   - Before, each 20-line chunk went through `esp_lcd_panel_draw_bitmap()`. That sends CASET, RASET and RAMWR as blocking "polling" SPI transfers, and esp_lcd first waits for every queued color transfer to finish (`esp_lcd_panel_io_spi.c`, `panel_io_spi_tx_param`). So each chunk waited for the previous one, with a gap in between.
   - Now each draw sets the window once with `esp_lcd_panel_io_tx_param()` (CASET, RASET), then sends `esp_lcd_panel_io_tx_color(io, RAMWR, ...)` for the first chunk and `tx_color(io, -1, ...)` for the rest.
   - With `lcd_cmd = -1` there's no command phase and no wait, so esp_lcd queues the chunks and they go out back to back. The ILI9341 keeps writing to memory until it receives a new command.
2. **Two DMA buffers (2 × 12.8 KB).**
   - Text is drawn into one buffer while the other is being sent.
   - Transfers complete in order. A counting semaphore is given once per completed color transfer, and each buffer remembers the sequence number of its last transfer. A buffer is free once the completion count reaches that number (`wait_seq`, `next_buf`).
   - A solid `lcd_rect` fills a buffer once and queues every chunk from it without waiting.
3. **Drawing calls no longer wait for the DMA.**
   - `lcd_rect`, `lcd_text` and the rest return once their pixels are queued. Drawing order stays the same, because everything goes through one SPI device queue.
   - The new `lcd_flush()` waits until everything has been sent. Use it before timing a draw, or before anything that must not run while a transfer is still in progress.
4. **Cheaper text drawing.**
   - With `scale > 1`, each glyph row repeats `scale` times. Repeated rows are now copied with `memcpy` from the row above instead of being drawn again.
   - The inner loop writes runs of `scale` pixels per glyph column, so there's no division per pixel any more.
5. **Two pixels per store.** `fill16()` writes two pixels at a time with 32-bit stores. The buffers come from `heap_caps_malloc` and are 4-byte aligned.
6. **Experimental SPI at 80 MHz**.
   - GPIO 10, 11, 12 and 13 are the ESP32-S3's dedicated SPI2 pins (CS, MOSI, SCLK, MISO), so 80 MHz is possible without going through the GPIO matrix.
   - This is faster than the ILI9341 datasheet's write clock, but these panels usually cope. Freenove's TFT_eSPI setup uses 40 MHz.
   - The board profile uses 40 MHz after corruption appeared on the color bars and touch canvas during testing at 80 MHz. An existing generated sdkconfig can retain the old value.

## Error handling

A failed or timed-out transfer (100 ms per completion) sets `s_draw_error`. After that, every drawing call returns immediately, so a late DMA completion can't race with a buffer being reused.

## Follow-up benchmark at 80 MHz

Both builds ran on the same FNK0104B with the same benchmark workload and a final `lcd_flush()` for each measurement. The baseline used `41095a4` with the new benchmark cases and its original drawing code. Stroke cases used 24 segments, each spanning 60 pixels along the longest axis.

| Operation | Baseline | With range caching and merged stamps |
|---|---:|---:|
| Full-screen fill | 16.263 ms | 16.152 ms |
| 12×12 rect, same position | 209 µs | 113 µs |
| 26 chars, scale 2 | 1.493 ms | 1.402 ms |
| 8 chars, scale 5 | 2.140 ms | 2.046 ms |
| Horizontal stroke | 2.095 ms, 10 windows | 0.345 ms, 1 window |
| Vertical stroke | 2.093 ms, 10 windows | 0.344 ms, 1 window |
| Diagonal stroke | 2.093 ms, 10 windows | 2.140 ms, 10 windows |

The driver caches column and row ranges independently and sends RAMWR for each draw. The demo merges overlapping stamps when their union is a rectangle. Before opening another window or submitting into a full queue, the driver waits for the relevant DMA completion with its timeout. `lcd_flush()` returns the latched error so a failed benchmark can stop without logging a timing.

## Optional PSRAM framebuffer

The FNK0104B board profile enables its 80 MHz octal PSRAM, and `lcd_demo` turns the framebuffer on whenever PSRAM is available: it keeps the copy of the screen that `GET /screenshot.bmp` serves. The demo runs the benchmark in both modes at boot, then uses the framebuffer. (This used to be an opt-in `LCD_FRAMEBUFFER=1` build.)

The framebuffer holds 150 KiB of RGB565 pixels in panel byte order. Nearby writes merge into as many as four pending dirty rectangles. Distant writes share a flush until that list fills. Both paths send pixels through the same two internal DMA buffers. At up to 40 MHz, the framebuffer sends at most two DMA bands per address window before resetting the panel's write position. At higher clocks it opens a separate window for each band. `lcd_flush()` sends pending regions and waits for all SPI transfers.

Historical measurements on the FNK0104B at 80 MHz LCD SPI with one window per DMA band, including DMA completion after each sample:

| Workload | Direct | PSRAM framebuffer | Windows per sample, direct → PSRAM |
|---|---:|---:|---:|
| Full fill | 16.369 ms | 21.831 ms | 1 → 12 |
| 12×12 rect | 0.126 ms | 0.134 ms | 1 → 1 |
| 26 chars, scale 2 | 1.420 ms | 1.464 ms | 1 → 1 |
| 8 chars, scale 5 | 2.067 ms | 2.331 ms | 1 → 2 |
| Horizontal stroke | 0.395 ms | 0.420 ms | 1 → 1 |
| Vertical stroke | 0.395 ms | 0.445 ms | 1 → 1 |
| Diagonal stroke | 2.370 ms | 1.182 ms | 10 → 2 |
| Moving 24×24 sprite | 0.487 ms | 0.366 ms | 2 → 1 |

The sprite moves 6 pixels per sample. Its erase and redraw are composited before the panel transfer. The panel still scans independently of SPI updates, so tearing is possible.

At the board profile's 40 MHz setting, the diagonal stroke took 2.639 ms direct and 1.829 ms with the framebuffer. The moving sprite took 0.718 ms direct and 0.510 ms with the framebuffer.

With the two-band bursts at 40 MHz, the FNK0104B boot benchmark averaged 31.882 ms per direct fill with one window and 38.320 ms per framebuffer fill with six windows. Each average includes four fills and waits for DMA completion.

## Widget primitives (40 MHz, direct drawing, after the Freenove init change)

| Workload | Time |
|---|---:|
| `lcd_text_font` Sans 16, 25 chars | 2.12 ms |
| `lcd_text_font` Bold 40, "100%" | 2.85 ms |
| `lcd_round_rect` 92×36 pill (r = 18) | 2.39 ms |

The first version of the pill took 4.1 ms, against about 1.3 ms to send its pixels. Three changes brought it down:
- `round_row` fills the span between the corners directly and computes coverage only for the edge pixels.
- `round_cover` compares squared distances, so `sqrtf` runs only for pixels within half a pixel of the curve.
- `draw_rows` renders in bands of about 2,048 pixels (`DRAW_BAND_PIXELS`), so drawing one band overlaps with the DMA transfer of the previous one.
