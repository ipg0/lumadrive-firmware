# Slave standby and CPU light sleep

A paired slave enters standby five seconds after controller synchronization
stops. It blanks playback, pauses lighting peripherals, and allows ESP-IDF
automatic light sleep. Unpaired discovery and active playback retain the normal
CPU frequency and stay awake. The master retains its existing power policy.

`CONFIG_PM_ENABLE` and FreeRTOS tickless idle enable automatic light sleep.
`node_power` holds a CPU-frequency lock during startup, discovery and playback.
On standby it suspends outputs before releasing this lock; on wake it acquires
the lock before resuming them. A peripheral failure retains the lock and is
retried, keeping partially resumed hardware out of the sleep path.

The HC595 modules latch their correct off pattern and stop/disable their shared
GPTimer. WS2812 drivers send black and disable RMT. Both retain their allocations
and release the peripheral power locks. Wake resumes those same peripherals
without reallocating them; old frames do not reappear.

The standby worker waits for notifications with a 200 ms fallback instead of
polling every 10 ms. Processed mesh heartbeats and discovery control frames
notify it immediately. ESP-IDF coordinates CPU sleep with the existing ESP-NOW
40 ms listening window every 200 ms. The firmware does not force manual sleep
across a radio window. GPIO edges are ignored in standby, as before; controller
heartbeats or discovery recover the node.

The standby idle CPU frequency can drop to the 40 MHz crystal clock. The active
lock retains the configured 160 MHz clock for normal lighting timing. Successful
standby logs `Outputs paused; CPU light sleep allowed`; that line reports policy,
not a current measurement or proof that all system locks permit sleep.

## Standby maintenance restart

Slaves run a separate `standby_reboot` task. It checks local monotonic uptime
once per minute and restarts the node when both conditions hold: uptime is
greater than 24 hours, and the node has been continuously in standby for at
least 10 hours. A node already idle for 10 hours at the 24-hour boundary restarts
on the first check after that boundary. The master has no maintenance task.

The matrix worker reports standby before blanking peripherals. Repeated reports
keep the original standby start time. A successful wake with a fresh controller
heartbeat, or entering discovery, cancels the idle period; a failed wake retains
the idle period. A subsequent standby
starts a new period. The maintenance task uses its own short state lock and
never calls matrix, radio or lighting code, so it can still restart a slave
whose matrix worker stops progressing after entering standby.

Missing nodes also receive a repeated controller wake burst: every 10 seconds,
heartbeats are sent every 20 ms for one second until a reply makes the node
available again. This covers the 40/200 ms receive windows without relying on
the two clocks drifting into alignment.

WS2812 transactions use nonblocking queue submission and a completion timeout
based on strip length plus 100 ms of scheduling margin. A failed transaction
stops and resets the existing channel, retaining its allocations. Wire buffers
are neither rewritten nor resized while a transaction that failed to stop can
still read them. Channel stopping uses ESP-IDF's `rmt_disable()`; a hardware or
scheduler failure inside the SDK remains outside the host tests.

## Verification

```sh
bash test/test_shift_register_driver/run.sh
bash test/test_matrix_runtime/run.sh
bash test/test_mesh_interop/run.sh
bash test/test_standby_reboot/run.sh
pio run -e esp32dev
pio run -e standby_test
```

Driver tests cover shared timer stop/resume, active-low off patterns, retained
allocations, disabled RMT channels, repeated calls, and failures retaining the
CPU lock. Worker tests cover the standby/wake transitions and playback recovery.
The maintenance test executes the independent task with a fake monotonic clock,
including both time thresholds, zero start time, repeated standby reports and
timer reset on wake. Mesh tests cover repeated discovery without allocating
timers and recovery bursts for all receiver phases in a deterministic radio model.

The opt-in [hardware test](../test/test_standby_hardware/README.md) additionally
registers an ESP-IDF sleep-exit callback. Each standby sample must accumulate at
least 300 ms of actual sleep during approximately 1.2 seconds while radio wake
events continue. It dumps PM locks before failing if sleep time is insufficient.
This verifies sleep execution rather than only the requested policy. The fixture
temporarily changes mesh pairing; back up NVS and restore normal firmware after
running it.

Current reduction still needs a meter. USB serial chips, board regulators,
power LEDs and attached lighting retain their own draw. Radio airtime and other
active tasks can reduce the time available for CPU sleep.

ESP-IDF describes automatic sleep and peripheral locks in its
[power management reference](https://docs.espressif.com/projects/esp-idf/en/v6.0.1/esp32/api-reference/system/power_management.html).
