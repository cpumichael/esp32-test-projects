# UI concurrency refactor

Use `CONCURRENCY.md` as the architectural baseline. Verify its findings against the current source before making changes.

The objective is to implement a responsive, event-driven UI with bounded latency, explicit resource ownership, and support for low-power operation.

Preserve existing functionality, visual appearance, Home Assistant integration, settings persistence and public HTTP interfaces.

## Phase 1 — Instrumentation

- Instrument touch polling intervals, UI latency, rendering time, DMA waits, framebuffer lock acquisition and hold times.
- Expose latency statistics and a UI heartbeat through `/api/stats`.
- Establish baseline behavior under sustained screenshot requests.
- Investigate the previously observed loss of UI responsiveness.

## Phase 2 — Scheduling

- Move UI execution to core 1.
- Review task priorities and affinities.
- Measure responsiveness and throughput before and after changes.

## Phase 3 — Event-driven UI

- Establish a centralized UI event queue.
- Separate touch acquisition from rendering.
- Implement nonblocking gesture recognition using a state machine.
- Eliminate nested touch polling and interaction loops.
- Replace HA and Wi-Fi polling with change notifications.
- Preserve single-task ownership of widget state.
- Implement appropriate event coalescing and overflow handling.
- Ensure the UI can block when there is no work.

## Phase 4 — Framebuffer ownership

- Eliminate implicit framebuffer locking across arbitrary sequences of drawing calls.
- Establish explicit rendering and presentation boundaries.
- Investigate immutable published frames or double buffering.
- Ensure framebuffer lifetime is correct during asynchronous DMA and concurrent snapshots.
- Avoid holding application mutexes during peripheral or network I/O wherever practical.

## Phase 5 — Validation

- Test at 80, 160 and 240 MHz.
- Stress concurrent HTTP screenshots, touch interactions and Home Assistant updates.
- Validate screen sleep, wake, CPU scaling and reconnect behavior.
- Measure memory consumption, responsiveness and power consumption.
- Add regression tests where practical.
- Update `CONCURRENCY.md` to reflect the implemented architecture.

Perform each phase independently. Do not proceed with speculative optimizations without measurements. Keep the application functional and buildable throughout the refactor.
