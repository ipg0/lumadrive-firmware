# Single-board slave standby checks

`standby_test` is an opt-in ESP32 test image. It uses the normal slave worker,
clock manager, heartbeat parser/handler, ESP-NOW driver and Wi-Fi driver. It
injects controller heartbeats locally; no second radio is simulated.

The updated image also enables automatic CPU light sleep in standby. An ESP-IDF
sleep-exit callback must report at least 300 ms spent sleeping per approximately
1.2 second standby sample while the 200 ms radio wake events continue. It checks
that the active CPU lock is reacquired after heartbeat recovery. See
[power management](../../docs/power_management.md) for the implementation and
host checks. The recorded run below predates CPU light sleep and establishes
only the earlier radio standby behavior; it does not validate these new checks.

CPU-sleep update status (2026-12-01): normal and `standby_test` firmware builds
passed, along with driver/power-lock, matrix worker/runtime, clock and hardware
configuration host tests. The ESP32 was no longer connected over USB when the
updated test was ready, so this update has not been flashed or verified on the
board. The normal image SHA-256 is
`db0290ed01d3cc9ec12a1b553831d4c207028c277168ed5ba3cec5893e8a7853`.

Back up flash/NVS before running this image. It clears mesh pairing, temporarily
subscribes to test MAC `02:4C:55:4D:41:01`, then clears that subscription and ends
in discovery. It never belongs in a release or OTA package. It aborts with
`standby_test: FAIL:` on a failed check.

## Run

Use the correct node wiring header and serial port:

```sh
LUMADRIVE_HARDWARE_CONFIG=.configs/slave.hpp pio run -e esp32dev -t provision-hardware --upload-port /dev/ttyUSB0
pio run -e standby_test -t upload --upload-port /dev/ttyUSB0
pio device monitor --port /dev/ttyUSB0 -b 115200
```

Within approximately 32 seconds of boot, expect:

```text
standby_test: ALL CHECKS PASSED: 3 standby cycles, 2 heartbeat recoveries, discovery wake
```

The checks cover unpaired discovery remaining awake, the paired five-second
controller timeout, playback/identification state being cleared, successful
standby/active radio API calls, roughly 200 ms Wi-Fi wake interval events,
rejection of a foreign heartbeat, recovery on a configured controller heartbeat,
and discovery waking the node and keeping it awake beyond the timeout.

Restore the normal image after testing:

```sh
pio run -e esp32dev -t upload --upload-port /dev/ttyUSB0
```

Restore any required NVS backup with the test image stopped in the bootloader,
before booting normal firmware. Changing from master to slave intentionally
invalidates the old master mesh pairing; pair the slave with a real controller
through normal discovery afterward.

## Hardware run: 2026-12-01

- ESP32-D0WD-V3 revision 3.1, MAC `5C:01:3B:BF:15:94`, CH340 USB at `/dev/ttyUSB0`.
- Provisioned existing `.configs/slave.hpp`: WS2812 driver 1 on GPIO22, 60 pixels;
  HC595 driver 2 on data GPIO19, clock GPIO5, latch GPIO18, one RGB pixel,
  10 microsecond BCM base period. Active-low pulled-up inputs GPIO13/14/26/33.
- Live partition table matched `partitions.csv`; firmware and provisioning
  uploads verified flash hashes. No whole-chip erase was performed.
- Test image SHA-256:
  `2dc09f77c0902f83d44ae91195dcf0a612737bc37d34054f51b26b66b8b4b1f1`.
- All on-device checks passed. Standby entries occurred at boot log times
  11,925 / 18,135 / 24,335 ms. Both heartbeat recoveries completed on the next
  worker iteration. Each 1.2 second standby sample recorded six Wi-Fi wake events.
- [Captured serial evidence](hardware-run-2026-12-01.log) begins after initial
  boot: opening the monitor missed the first role/power-policy checks. Reaching
  the final success marker also requires those checks to have passed.
- Existing matrix runtime, worker, clock and hardware configuration host suites
  passed, including output blanking and playback recovery with driver fakes.
- Restored pre-test NVS and the normal `esp32dev` firmware after testing. A
  complete reset capture confirmed `Lighting initialized on core 1: ESP_OK`,
  `Booting as SLAVE`, and matrix worker startup with no crash or test execution
  over ten seconds. See [normal slave boot](normal-slave-boot-2026-12-01.log).
  No saved mesh peer was present, so the final board is unpaired and available
  for discovery; an unpaired slave deliberately does not enter standby.
- Final normal firmware SHA-256:
  `512381dd4d894aa8010447e3e4cc37f0d7df1012ae0fcd6fcacd9756cf2a6944`.
  Both builds used working-tree changes on base commit
  `016f1508fbf6dc4170adf9c2a6b7490ab20c62ce`.

The pre-test 2 MiB flash backup is
`/tmp/lumadrive-before-slave-test-20261201.bin`; its SHA-256 is
`0945ad38636c832353e8d7aa9804dc3d87f65df998176ae421a4eab3c0e8e78e`.
The extracted 24 KiB NVS backup is
`/tmp/lumadrive-before-slave-test-nvs-20261201.bin`. These are temporary local
backups and are not committed.

## What the original radio-only run establishes

The slave standby state machine and real radio power-saving API calls work on
this ESP32. `CONFIG_ESP_WIFI_STA_DISCONNECTED_PM_ENABLE=y` enables disconnected
station modem power saving. The requested standby window is 40 ms per 200 ms;
the wake events verify interval scheduling, not measured radio-on duration.

`CONFIG_PM_ENABLE` is disabled: this is radio modem standby, with CPU tasks and
the HC595 BCM timer still running, rather than CPU light/deep sleep. No current
meter, oscilloscope or second controller was available. Current consumption,
physical LED blanking, reception during the radio wake window, controller
rediscovery over the air, and complete snapshot/playback restoration on two
devices remain unverified. The on-device fixture starts without active playback;
its empty-player check covers state fencing, while host tests cover discarding
an active player and blanking its output.
