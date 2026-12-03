# LCD driver optimization (FNK0104B, ILI9341 over SPI)

The LCD driver was made faster: a full-screen fill went from 33.5 ms at 40 MHz to 16.3 ms at 80 MHz, close to the 15.4 ms the SPI bus allows. This note records the measurements, what changed and why, and options for later.

## Results

Numbers come from the benchmark that `lcd_demo` logs at boot (`lcd_demo: Benchmark: ...`). Each figure is the average over the loop (4 fills, 100 rects, 10 of each text) and includes `lcd_flush()`, so the DMA transfers have finished. Measured on the Freenove FNK0104B (ESP32-S3 rev v0.2), RGB565, 320x240 landscape.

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
   - Before, each 20-line chunk went through `esp_lcd_panel_draw_bitmap()`. That sends CASET, RASET and RAMWR as blocking "polling" SPI transfers, and esp_lcd first waits for every queued colour transfer to finish (`esp_lcd_panel_io_spi.c`, `panel_io_spi_tx_param`). So each chunk waited for the previous one, with a gap in between.
   - Now each draw sets the window once with `esp_lcd_panel_io_tx_param()` (CASET, RASET), then sends `esp_lcd_panel_io_tx_color(io, RAMWR, ...)` for the first chunk and `tx_color(io, -1, ...)` for the rest.
   - With `lcd_cmd = -1` there's no command phase and no wait, so esp_lcd queues the chunks and they go out back to back. The ILI9341 keeps writing to memory until it receives a new command.
2. **Two DMA buffers (2 × 12.8 KB).**
   - Text is drawn into one buffer while the other is being sent.
   - Transfers complete in order. A counting semaphore is given once per completed colour transfer, and each buffer remembers the sequence number of its last transfer. A buffer is free once the completion count reaches that number (`wait_seq`, `next_buf`).
   - A solid `lcd_rect` fills a buffer once and queues every chunk from it without waiting.
3. **Drawing calls no longer wait for the DMA.**
   - `lcd_rect`, `lcd_text` and the rest return once their pixels are queued. Drawing order stays the same, because everything goes through one SPI device queue.
   - The new `lcd_flush()` waits until everything has been sent. Use it before timing a draw, or before anything that must not run while a transfer is still in progress.
4. **Cheaper text drawing.**
   - With `scale > 1`, each glyph row repeats `scale` times. Repeated rows are now copied with `memcpy` from the row above instead of being drawn again.
   - The inner loop writes runs of `scale` pixels per glyph column, so there's no division per pixel any more.
5. **Two pixels per store.** `fill16()` writes two pixels at a time with 32-bit stores. The buffers come from `heap_caps_malloc` and are 4-byte aligned.
6. **SPI at 80 MHz** (`CONFIG_BOARD_LCD_SPI_HZ=80000000` in `boards/fnk0104b/board.defaults`).
   - GPIO 10, 11, 12 and 13 are the ESP32-S3's dedicated SPI2 pins (CS, MOSI, SCLK, MISO), so 80 MHz is possible without going through the GPIO matrix.
   - This is faster than the ILI9341 datasheet's write clock, but these panels usually cope. Freenove's TFT_eSPI setup uses 40 MHz.
   - If you see speckles, shifted lines or wrong colours, go back to 60 or 40 MHz.

## Error handling

A failed or timed-out transfer (100 ms per completion) sets `s_draw_error`. After that, every drawing call returns immediately, so a late DMA completion can't race with a buffer being reused.

## Options for later

- **PSRAM framebuffer.** Turn on the 8 MB octal PSRAM, keep a full 150 KB RGB565 framebuffer, and send only the rectangles that changed. That gives flicker-free updates and room for animation.
- **PIE SIMD.** Once there's a framebuffer, the CPU does per-pixel work over 76,800 pixels per frame: fills, copies, colour blends, gradients, scaling. That's where 128-bit `EE.*` vector instructions pay off.
- **Small rects.** A 12×12 rect (about 0.2 ms) is mostly the cost of the window commands, not pixel data. A framebuffer with batched dirty rectangles would remove most of that.
