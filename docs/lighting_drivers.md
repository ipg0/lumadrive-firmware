# Connected lighting drivers

Each node's role and wiring are provisioned in a dedicated hardware configuration
partition. Lighting outputs and trigger inputs have no built-in pin assignments. Copy
`provisioning/example_hardware_config.hpp` to a file for each node and edit its
`HARDWARE_CONFIGURATION`. Set `config.role` to `NODE_MASTER` or `NODE_SLAVE`.
Keep driver IDs 1–6
stable because saved layouts reference each node's MAC, driver ID and source index.

## USB provisioning

Flash the bootloader, partition table and firmware over USB, then provision each
node's role and wiring with its configuration header. Do not use `erase_flash`
if pairing and saved configuration must be preserved. For each node, with the
correct header and serial port:

```sh
pio run -e esp32dev -t upload --upload-port /dev/ttyUSB0
LUMADRIVE_HARDWARE_CONFIG=/path/to/my_node.hpp pio run -e esp32dev -t provision-hardware --upload-port /dev/ttyUSB0
```

The second command validates the header, generates an image, and writes only the
`hardwarecfg` partition at `0x12000`. Repeat it to change role or wiring; the firmware does
not write this partition. Never include a configuration image in a firmware/OTA
package. Re-provisioning is not power-fail atomic: if interrupted, rerun the USB
command. The header can instead be specified with `custom_hardware_config` in
`platformio.ini`; `LUMADRIVE_HARDWARE_CONFIG` takes precedence for one run. A port
is required, either via `--upload-port` or the `upload_port` setting. The target
is independent of `upload` and never runs during a normal firmware build. To
generate an image without flashing:

```sh
bash provisioning/build_hardware_image.sh /path/to/my_node.hpp /tmp/my_node.bin
```

The configuration image is checksummed and validated on the host and device. Invalid
or missing records leave lighting and networking disabled and log the error; re-provision
over USB. A configuration with no drivers or inputs is allowed when its role is set.
Output pins must be valid ESP32 output GPIOs; flash, serial,
the configured discovery button and peripheral power enable pins are reserved. Duplicate IDs, overlapping pins, invalid RGB
bit mappings, and conflicting shared BCM timer periods are rejected. `uses_gpio()`
derives reserved pins from the loaded registry; the master uses each node's actual
inventory. The app cannot edit wiring.

Configure trigger inputs alongside drivers with `config.gpio_count` and
`config.gpios`, as shown in the example header. Set each pin's `pull` to
`PULL_NONE`, `PULL_UP`, or `PULL_DOWN`. The ESP32's GPIO34–39 are input-only
and have no internal pull resistors, so they require `PULL_NONE` and an
external bias where needed. Driver pins, duplicate inputs, flash/serial pins,
the configured discovery pin are rejected. GPIO4 is available; check the board's boot-strapping requirements
before choosing an input or pull. Inputs are configured at startup; interrupt
handlers are installed when the matrix uses them. Re-provision each node over
USB to change the list. Existing matrix entries referring to removed
inputs need to be changed or re-provisioned before they can run.

Set `.inverted = true` for an active-low input. Its physical falling edge is
reported to the matrix as a logical rising edge, and its physical rising edge
as a logical falling edge. Inversion does not change the selected pull resistor.
It defaults to `false`.

### Discovery button and displayed input numbers

`config.discovery_pin` selects the physical ESP32 input for the active-low
discover button, sampled at boot. It defaults to 16.
Use `NO_PIN` to disable the physical button; BLE discovery and automatic discovery
when no pairing is saved continue to work. A button pin cannot overlap drivers or
trigger inputs. Moving/disabling the button makes GPIO16 available for other uses.
An internal pull-up is enabled on GPIO0–33; GPIO34–39 require an external pull-up.

For a board connector marked `12V SIG 1` wired to ESP32 GPIO12:

```cpp
config.discovery_pin = 4;
config.gpio_count = 2;
config.gpios[0] = {.pin = 12, .pull = PULL_UP, .inverted = true, .display_number = 1};
config.gpios[1] = {.pin = 16, .pull = PULL_NONE, .display_number = 2};
```

The app shows `GPIO 1` / `GPIO 2` in trigger and GPIO condition selectors and
trigger summaries. `pin` is always the physical ESP32 GPIO: sampling, interrupts,
saved rules and network events keep using 12 / 16. A display number is presentation
metadata and does not renumber existing rules. It can be 0–65534; omission (or
`DEFAULT_DISPLAY_NUMBER`, 65535) displays the physical pin number. Resolved display
numbers must be unique within a node, including inputs without explicit mappings.

Provisioning images contain 20-byte driver records and 4-byte GPIO
records (`pin`, pull/inversion, little-endian uint16 display number),
followed by role, discovery pin, peripheral power enable pin and active-high flag
(0 or 1). CRC covers the entire image. Change these fields in the node's header
and re-provision over USB; normal firmware and OTA images do not contain hardware
configuration.

### Optional peripheral supply enable

For boards with separate always-on MCU 3.3 V, direct 12 V lighting supply and
switched 5 V peripheral supply, configure the enable of the **power switch or
regulator**, not the load itself:

```cpp
config.peripheral_power_pin = 27; // Physical ESP32 output GPIO; use your board's enable pin.
config.peripheral_power_active_high = true; // HIGH = supply on, LOW = off.
// For an active-low enable instead:
// config.peripheral_power_active_high = false; // LOW = on, HIGH = off.
// Boards without a switched supply:
// config.peripheral_power_pin = NO_PIN; // Also the default when omitted.
```

The optional pin cannot overlap discovery, lighting driver pins or trigger
inputs. Input-only GPIO34–39, flash and serial pins are rejected. `NO_PIN` causes
no enable-GPIO access or settling delay.
The enable does not control the MCU's 3.3 V or the direct 12 V circuit.

Startup preloads the inactive output level before configuring the enable GPIO,
then turns the peripheral supply on and waits at least 10 ms (rounded to RTOS
ticks) before initializing drivers. The same wait is applied after each actual
off-to-on transition, not every frame or repeated wake request.

Standby first blanks/stops all drivers, then disables the supply and holds the
enable GPIO at its inactive level for automatic light sleep. Wake acquires the
slave CPU lock, releases the GPIO hold, enables/settles the supply, resumes the
drivers and sends a dark frame before playback recovery. The 595 driver relatches
its off value before restarting BCM: its powered-off hardware latch cannot be
restored from retained RAM alone. SER/clock/latch finish low in standby so those
outputs do not drive a high level into an unpowered register. Deinitializing an
already suspended 595 does not clock it again.

GPIO/driver/hold failures return an error and keep slave light sleep blocked
until a successful retry. An unsuccessful wake never starts rendering; a supply
that was enabled before a later driver error remains enabled until retry or a
completed standby transition. The existing worker performs these transitions;
no new task, queue or pixel buffer is allocated. Power control is available to
both node roles; automatic heartbeat-loss standby is the existing slave policy.

The firmware cannot establish a GPIO level before ROM/startup executes. The
board must give the enable a defined inactive reset level and provide a safe
power-up/output-enable state for the 595, especially while 12 V is already
present. The software sequence does not establish a hardware guarantee against
power-up flashes, backfeed or rail ramp behaviour. Those need measurement on the
board. Deep sleep is not used by this standby implementation.

Host coverage: both enable polarities, no enable pin, pin conflicts,
repeated sleep/wake, GPIO/hold/driver error retries and 595 latch
loss/restoration are checked by `test_hardware_config` and
`test_shift_register_driver`.

Master/slave firmware exchanges display numbers in an `INPUT_LABELS`
frame after the inventory frame. Missing mappings fall back to physical GPIO
numbers. Metadata may take the next regular inventory refresh after
boot/reconnect; it has no effect on
trigger processing or GPIO identities.

One 595 driver configured with `led_count = 2` exposes two independent layout
sources, each length one, addressed by `(node_mac, driver, source_index)`.
There is no requirement that the two LEDs be adjacent in the car layout.
Configure both RGB bit mappings in `leds`; no COM output is used.

## TPIC6B595N

In the example wiring, SER IN connects to GPIO23, SRCK to GPIO18, and RCK to GPIO5. RGB pixel 0 uses
DRAIN0/1/2. DRAIN3–7 are spare and are always
shifted as zero. The LED common anodes connect directly to the positive LED supply
(+12 V for this board), not to shift-register outputs. Each cathode is switched by
its corresponding drain output. The chip provides low-side current sinks, so it
cannot directly drive common-cathode LEDs from their anodes.

`hc595_led_config` contains only RGB bit indices and `channels_active_low`.
Use `false` for TPIC6B595: a stored 1 enables the sink and lights the channel.
Use `true` only for output stages where a stored 0 lights a channel. COM polarity
does not determine data polarity. Initialization, clear, brightness zero, and
shutdown produce the correct off pattern. RGB mappings
must be unique bits 0–7, with one or two configured pixels and a nonzero base period.

All registered modules share one priority-3 GPTimer interrupt on the lighting core,
so six modules do not exhaust hardware timers. Their `bcm_base_period_us` values
must match; mismatches are rejected at initialization. The callback uses
IRAM-safe timer/GPIO calls so flash writes do not defer the pulse transitions.
The eight planes retain weights 1, 2, 4, …, 128; at the configured 10 µs base,
a cycle takes approximately 2.55 ms plus shifting/interrupt overhead (~400 Hz).
`set_pixel()`, `fill()`, and `clear()` edit a working buffer. `show()` publishes
all eight precomputed planes, which the interrupt adopts together at the next
cycle boundary. Intermediate rendering clears never reach the physical outputs.

The hardware must hold output enable `/G` low and `/SRCLR` high for normal use;
these pins are not controlled by firmware. The IC's logic supply is 4.5–5.5 V,
separate from the 12 V LED supply. Its specified high-level input threshold is
0.85 × VCC, so ESP32 3.3 V signals need suitable level shifting to meet that spec.
See the [TI datasheet, sections 5.3 and 7.3](https://www.ti.com/lit/ds/symlink/tpic6b595.pdf).

Run `bash test/test_shift_register_driver/run.sh` for serial-output regression
tests; add `DRIVER_SANITIZE=1` for address/undefined-behavior sanitizers. Physical
output voltage, current, and wiring still require checks on the actual board.

## WS2812 timing and radio coexistence

Initialization runs in a short task pinned to core 1 on the dual-core ESP32.
The RMT interrupt is allocated on that core, separate from the Wi-Fi and NimBLE
tasks on core 0. Matrix evaluation and playback also stay on core 1. Merely moving
rendering after allocating RMT on core 0 would leave its interrupt on the radio core.

The registry divides the ESP32's eight 64-symbol RMT blocks among configured
strips: 512 symbols for one, 256 each for two, 128 each for three/four, and 64 each
for five/six. Allocation occurs on core 1. No DMA support is assumed on ESP32.
Verify smooth output during BLE advertising and connections, as well as ESP-NOW
discovery; an idle-radio test alone does not exercise interrupt contention.

`ws2812_driver_config.led_count` is the initial/default length. The app may set a
different count, currently 1–2,048, through layout boundaries. Checked allocations
grow the RGB buffer and preserve existing pixels on failure.
The RMT channel and its core affinity stay in place. The simple encoder generates
the same 0.3/0.9 µs data timings and 280 µs reset as the previous strip component.
Shorter configurations send black through the retained buffer tail. Longer strips
take longer to transmit, so the effective render rate may fall below 100 Hz.
Inventory reports the initial length and maximum separately; a preview allocation
does not change the persisted configuration or factory layout.

## Runtime RAM budget

WS2812 drivers retain one RGB array (`3 × capacity + 1` bytes), plus the driver
and ESP-IDF/RMT objects. The final byte snapshots transmission brightness; the
simple encoder converts RGB to GRB and applies brightness while producing RMT
symbols in chunks. Thus 100/500/800 pixels need 301/1501/2401 bytes per strip,
instead of the previous 600/3000/4800. No complete array of RMT symbols is retained.
Capacity is the largest allocated length, not necessarily the current layout length.

Growing an existing strip from N to M pixels allocates the new `3 × M + 1` bytes
before freeing the old `3 × N + 1`; plan for that temporary peak. If RMT has not
confirmed completion, mutations and resizing first stop/drain the channel. A failed
recovery leaves the RGB array and brightness snapshot untouched. Small HC595 RGB
modules use their fixed small pixel/plane
storage and a shared timer; their cost does not scale like a long strip.

Pixel buffers are local to the node driving the strip. A strip on a new slave
does not allocate its RGB array on master; master still needs node/layout,
configuration and playback metadata. Every node has its own RAM limit. Check
free heap, largest block and the peak with old/new matrix runtimes coexisting;
the PlatformIO static-RAM percentage alone cannot establish capacity.

Peer records and command buffers are allocated only when needed. Empty network
command queues allocate nothing; they start at four commands and grow with checked
allocations up to 64. Slave playback no longer constructs 16 unused master peers.
Fully tiled rendering would additionally require changes to layer composition
and continuous RMT data feeding; the single RGB buffer keeps existing blending.

See [memory capacity checks](memory_capacity.md) for measurements on the installed
master, the 4500 total / 800 master target, and remaining hardware verification.
