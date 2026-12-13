# LCD demo concurrency

Updated 2026-12-11 for the FNK0104B. The earlier review described a single
core-0 task polling touch inside drawing and interaction loops. The current
firmware separates acquisition, UI state and screenshot publication.

## Task ownership

| Owner | Priority | Core | Work |
|---|---:|---|---|
| main | 1 | 0 on S3 | Starts settings, power, statistics, networking and UI, then exits |
| ui | 1 | 1 on S3, 0 on single-core targets | LCD and touch startup, widget and gesture state, display I/O, canvas LEDs, panel sleep |
| input | 2 | any | Sole touch reader after startup, BOOT sampling, user activity and ordered input events |
| httpd | 5 | any | Either AP setup handlers or operational handlers including screenshots, never both |
| websocket_task | 5 | any | HA authentication, subscriptions, cache updates and notifications |
| ha_cmd | 4 | any | HA commands, timeouts and light coalescing |
| wifi_manager | 5 | any | [Wi-Fi setup](../components/wifi/README.md), station retries, NVS credentials, HTTP and HA lifecycle |
| settings | 1 | any | Debounced NVS writes |
| Tmr Svc | 1 | any | One-second sysstats sample |

ESP-IDF also runs its Wi-Fi driver, system event loop, TCP/IP, mDNS and
esp_timer tasks. The power timeout runs in esp_timer. The power component
serializes state transitions and its callback requests Wi-Fi power save asynchronously under
that lock. The callback must never reenter power management. HTTP power
changes signal the UI after updating power and settings.

## Events and power

Touch and BOOT level ISRs mask their source and give the input semaphore.
When released, input arms the interrupts before blocking, with a 30 s
safety timeout. Without IRQ support it polls every 20 ms or 200 ms in idle.
During contact the task delays 10 ms between reads. Every down sample and
BOOT press records activity, even if the coordinates have not changed.
Read errors cancel a gesture until a confirmed release.

The UI has a 16-entry input ring, coalesced HA, Wi-Fi and power flags,
and a binary wake semaphore. Short critical sections protect the ring
and flags. The semaphore only indicates that the dispatcher should check
again. Adjacent moves retain the newest position and maximum excursion.
On overflow the producer replaces stale contacts with a cancel and preserves
a new down or clear. Orphan moves and releases are ignored.

The UI owns the captured control until release or cancellation. It handles
pressed feedback, drag, tap, swipe and canvas strokes without polling touch.
Grabbing a slider knob preserves the starting value. On Widgets, slow
horizontal movement uses one-quarter of the normal sensitivity, rising
smoothly to full sensitivity at higher speeds. Touching elsewhere on the
track jumps on contact. The knob and backlight update during the drag and
the final applied value is queued for persistence when the contact ends.
Only the Themes page runs the long-press sweep.

HA and network callbacks only set flags and wake
the UI. The dispatcher reads fresh state after the interaction. It blocks
until an event, animation step or light reconciliation deadline. Screen
off preserves the last publication, optionally caps the CPU at 80 MHz and
consumes the entire waking contact. Background updates never reset idle.

## Display and snapshots

The single drawing task brackets each update with `lcd_begin_frame()` and
`lcd_end_frame()`. The private PSRAM working frame retains unchanged pixels.
At most four dirty rectangles are kept. At capacity the new area expands the
region with the smallest added area. No SPI traffic starts mid-frame in
buffered mode. End stages the regions into two internal DMA buffers, waits
for completion, then copies the changed rows into the published frame under
a mutex. Abort restores uncommitted regions from the last publication.
`lcd_flush()` drains DMA without publishing.

HTTP copies the last complete publication under the same mutex, converting
to bottom-up RGB565. The mutex is released before sending. A reader racing
presentation can see the previous frame. Before first publication, on
snapshot timeout (500 ms) or on display failure, HTTP returns 503. One
HTTP worker owns the BMP and last-snapshot timing fields. A slow socket
can delay other HTTP responses including stats.

The additional publication costs 150 KiB. Two immutable gallery images
use up to another 300 KiB in PSRAM to avoid repeated JPEG decoding and
ring generation. Allocation failure falls back to direct drawing without
screenshots or to generating images on demand, respectively. Direct draws
can already be in flight when aborted. Each DMA buffer is reused only after
its sequence completes. A transfer timeout latches a fault to prevent reuse
after a late completion. Recovery requires reinitialization by reset.

## Diagnostics and reproduction

`GET /api/stats` retains the sysstats fields and adds `ui`. Heartbeat counts
stage transitions. A long age in `waiting` or `screen_off` is expected.
Check `lcd_error`, `touch_errors`, `overflows`, `merged` and the current
stage before attributing a stall to rendering. Compare touch IRQ counts
and INT level with `GET /api/power`. A stopped UI can leave HTTP running.

Timing counters are cumulative since boot, including benchmarks. Each has
count, sum, mean, maximum and disjoint bins in microseconds. The last bin
is unbounded. Subtract sums and counts across a test interval. Active
polling excludes gaps between contacts. Input latency runs from the sample
that triggered a visible update through presentation and publication.
Render time covers begin to end entry, including application work. Direct
mode rendering can include DMA waits. DMA waits measure individual
completion takes. Publication mutex wait and hold are separate from snapshot
wait and copy.

Run from the repository root with a board IP in HOST.

```sh
tools/test_ui.sh
tools/test_ha.sh
tools/test_settings.sh
tools/test_sysstats.sh
./idf.sh all build
python3 tools/stress_lcd.py "$HOST" --seconds 30
```

The host script samples stats and checks BMP length and signature during
idle, one-per-second and continuous requests. Repeat the same swipes and
canvas strokes in each interval. For electrical power measurements use an
external meter. Sleep residency alone cannot measure current.

## Measurements

At 240 MHz with automatic power saving off, eight-second continuous
screenshot samples averaged 2.81 requests/s on the instrumented original,
1.47 after moving the UI to core 1, 2.87 after separating input, and
2.47 after separate publication and 3.11 on the final production build.
All returned valid-size BMPs without
request errors. These short samples vary with network conditions. Maximum
startup writer lock hold fell from 40.8 ms to 7.9 ms.

A temporary test build posted timestamped gallery swipes, canvas taps,
20-step strokes and returns to the gallery six times each at 80, 160 and
240 MHz under continuous screenshots. This bypassed the physical sensor.
Before image caching the longest observed input-to-present time was 699 ms.
With caching it was 109 ms, with 448 of 449 updates within 100 ms, zero
queue overflows, zero LCD faults and 162 screenshots in 70 seconds.
Minimum reported free heap was 7,646,064 bytes. These measurements describe this workload only. The first run also exercised screen off and
wake, observing the CPU return from 80 to 240 MHz. Replay is absent from
normal firmware.

The original loss of responsiveness was not reproduced. No physical
touch latency, live HA command stress, forced AP outage or electrical
power figures were established by this replay. Automatic light sleep was
disabled to keep native USB available during flashing.
