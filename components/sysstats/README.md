# sysstats

CPU, heap and per-task statistics, sampled once per second; lcd_demo serves them at `GET /api/stats`.

## How it works

- A FreeRTOS software timer (runs in the existing `Tmr Svc` task, so no new task or stack) calls
  `uxTaskGetSystemState()` every `SYSSTATS_PERIOD_MS` (1000 ms). `sysstats_start()` takes the
  baseline sample.
- Utilization is computed from the **difference** between two consecutive samples, not from the
  totals since boot: per-task = run-time delta / elapsed time (share of **one** core, so 0–100 %
  for every task); per-core = 100 % − that core's idle-task share; total = average of the cores.
  Tasks are matched by `xTaskNumber`, which is never reused; a task that is new since the previous
  sample was created during the interval, so all of its counter counts.
- The clock is the run-time stats counter on `esp_timer` (1 MHz, independent of the 80–240 MHz
  dynamic frequency scaling). Counters are 32-bit and wrap every 2^32 µs ≈ 71.6 min; deltas are taken
  modulo 2^32, which is exact while samples are less than 71.6 min apart.
- Sampling does no allocation, no floating point and no string formatting: integer tenths of a
  percent, 64-bit only for `delta * 1000`. Memory is static: two snapshots plus the
  `TaskStatus_t` array, about 3.7 KB with `SYSSTATS_MAX_TASKS` = 32. JSON is formatted per request
  (in the HTTP handler, which allocates for it).
- Concurrency: the timer fills the unpublished snapshot of the two and flips the published index
  under a spinlock; `sysstats_get()` copies the published one under the same spinlock. A request
  never waits for a sample and never changes the interval.

The pure logic (`sysstats_core.c`: deltas, rollover, initial sample, JSON) has host tests:
`tools/test_sysstats.sh`.

## JSON

```json
{"sample":18,"valid":true,"interval_ms":999,"uptime_s":17,"cpu_mhz":240,
 "cpu":{"total":0.8,"cores":[1.4,0.2]},
 "heap":{"free":8367583,"min_free":8163952},
 "tasks_complete":true,
 "tasks":[{"name":"IDLE0","cpu":98.6,"core":0,"priority":0,"stack_hwm":752}, ...]}
```

- `valid` is false (and every `cpu` value `null`) until two complete samples exist: right after
  boot, and for one sample after a task-list overflow.
- `core` is the pinned core, or `null` for a task with no affinity. `priority` is the current
  priority (it may be inherited from a mutex). `stack_hwm` is the least free stack ever, in bytes.
- `heap` and `cpu_mhz` are read when the sample is taken. `cpu_mhz` is the frequency at that moment,
  not an average over the interval.

## Measurement limitations

- FreeRTOS credits a task's run time when it is switched **out**. The time since the running task's
  last switch-in shows up in the next sample, so a single sample can be off by up to one switch
  interval; values above 100 % are clamped. On the dual-core chips the two idle tasks share
  priority 0, so the tick switches them every 10 ms and the error is around 1 %. On a single-core
  chip (ESP32-C6) an idle task that runs undisturbed for a whole second gets no switch, so its
  time arrives late, and that core can read busy for one sample and idle for the next.
- Interrupt time is charged to whatever task it interrupted, so it is not reported separately.
- When the 32-bit counter wraps (every ~71.6 min), the kernel drops the time slice in progress on each
  core (`tasks.c` only adds the delta when the counter has not wrapped). The loss is at most one
  switch interval, about 10 ms.
- Utilization is wall-clock time, not work done: 50 % at 80 MHz is a third of the work of 50 % at
  240 MHz.
- At most `SYSSTATS_MAX_TASKS` (32) tasks. With more, `uxTaskGetSystemState()` returns nothing:
  the snapshot has no tasks, `tasks_complete` is false, a warning is logged once, and the heap, uptime
  and frequency fields are still updated.
- If a task is deleted between `uxTaskGetSystemState()` and the name copy, its name can come out
  garbled. The copy is bounded and escaped, so this can't crash or produce invalid JSON.
- Sampling runs in `Tmr Svc` at priority 1, so busy higher-priority tasks can delay it. The
  measured interval adjusts, and the sampling cost itself (tens of µs) is counted in `Tmr Svc`.
