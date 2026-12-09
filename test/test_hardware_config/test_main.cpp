#include "hardware_config/hardware_config.hpp"
#include <array>
#include <cassert>
#include <cstdio>
using namespace hardware_config;

configuration fixture() {
  configuration c{};
  c.count = 2;
  c.role = NODE_MASTER;
  c.drivers[0] = {.id = 1, .type = WS2812, .data_pin = 19, .default_pixels = 60};
  c.drivers[1] = {.id = 2,
                  .type = HC595,
                  .data_pin = 23,
                  .clock_pin = 18,
                  .latch_pin = 5,
                  .led_count = 2,
                  .bcm_base_period_us = 10,
                  .leds = {{{0, 1, 2, false}, {3, 4, 5, true}}}};
  return c;
}
int main() {
  auto c = fixture();
  std::array<uint8_t, MAX_IMAGE_SIZE> bytes{};
  const auto n = encode(c, bytes.data(), bytes.size());
  assert(n == HEADER_SIZE + 2 * RECORD_SIZE + 4);
  configuration result{};
  assert(decode(bytes.data(), n, result));
  assert(result.count == 2 && result.drivers[0].default_pixels == 60);
  assert(result.role == NODE_MASTER);
  assert(result.peripheral_power_pin == NO_PIN && result.peripheral_power_active_high);
  assert(result.drivers[1].led_count == 2 && result.drivers[1].leds[1].active_low);
  assert(result.drivers[1].leds[1].blue == 5);
  assert(!decode(bytes.data(), n - 1, result));
  bytes[HEADER_SIZE + 2] ^= 1;
  assert(!decode(bytes.data(), n, result));
  bytes[HEADER_SIZE + 2] ^= 1;
  bytes[4] = 3;
  assert(!decode(bytes.data(), n, result));
  c = fixture();
  c.gpio_count = 3;
  c.gpios[0] = {12, PULL_UP, true};
  c.gpios[1] = {13, PULL_DOWN};
  c.gpios[2] = {34, PULL_NONE};
  const auto inputs_size = encode(c, bytes.data(), bytes.size());
  assert(inputs_size == HEADER_SIZE + 2 * RECORD_SIZE + 3 * GPIO_RECORD_SIZE + 4);
  assert(decode(bytes.data(), inputs_size, result));
  assert(result.gpio_count == 3 && result.gpios[0].pull == PULL_UP &&
         result.gpios[1].pull == PULL_DOWN && result.gpios[2].pin == 34);
  assert(result.gpios[0].inverted && !result.gpios[1].inverted);
  bytes[inputs_size - 4] = NODE_UNCONFIGURED;
  put(bytes.data() + 12, image_checksum(bytes.data(), inputs_size), 4);
  assert(!decode(bytes.data(), inputs_size, result));
  bytes[inputs_size - 4] = NODE_SLAVE;
  put(bytes.data() + 12, image_checksum(bytes.data(), inputs_size), 4);
  assert(decode(bytes.data(), inputs_size, result) && result.role == NODE_SLAVE &&
         result.gpios[0].inverted);
  c.gpios[1].pin = 12;
  assert(!validate(c));
  c.gpios[1].pin = 19;
  assert(!validate(c));
  c.gpios[1].pin = 4;
  assert(validate(c));
  c.gpios[1].pin = 16;
  assert(!validate(c));
  c.gpios[1].pin = 6;
  assert(!validate(c));
  c.gpios[1].pin = 35;
  assert(!validate(c)); // Input-only pins have no internal pulls.
  c.gpios[1] = {13, 3};
  assert(!validate(c));
  c = fixture();
  c.drivers[1].id = 1;
  assert(!validate(c));
  c = fixture();
  c.drivers[1].latch_pin = 19;
  assert(!validate(c));
  c = fixture();
  c.drivers[0].data_pin = 16;
  assert(!validate(c));
  c = fixture();
  c.drivers[0].data_pin = 34;
  assert(!validate(c));
  c = fixture();
  c.drivers[0].default_pixels = 2049;
  assert(!validate(c));
  c = fixture();
  c.drivers[1].leds[1].blue = 0;
  assert(!validate(c));
  c = fixture();
  c.count = 3;
  c.drivers[2] = c.drivers[1];
  c.drivers[2].id = 3;
  c.drivers[2].data_pin = 25;
  c.drivers[2].clock_pin = 26;
  c.drivers[2].latch_pin = 27;
  c.drivers[2].bcm_base_period_us = 11;
  assert(!validate(c));
  c = {};
  assert(!encode(c, bytes.data(), bytes.size()));
  c.role = NODE_SLAVE;
  assert(encode(c, bytes.data(), bytes.size()) == HEADER_SIZE + 4);
  assert(decode(bytes.data(), HEADER_SIZE + 4, result) && result.count == 0 &&
         result.role == NODE_SLAVE);
  c.role = 3;
  assert(!validate(c));
  c = fixture();
  c.discovery_pin = 4;
  c.gpio_count = 3;
  c.gpios[0] = {12, PULL_UP, true, 1};
  c.gpios[1] = {16, PULL_DOWN, false, 2}; // Moving discover frees GPIO16.
  c.gpios[2] = {34, PULL_NONE};
  const auto mapped_size = encode(c, bytes.data(), bytes.size());
  assert(mapped_size && get(bytes.data() + 4, 2) == 6);
  assert(decode(bytes.data(), mapped_size, result) && result.discovery_pin == 4);
  assert(result.gpios[0].pin == 12 && result.gpios[0].display_number == 1 &&
         result.gpios[0].inverted);
  assert(result.gpios[1].pin == 16 && result.gpios[1].display_number == 2);
  assert(result.gpios[2].display_number == DEFAULT_DISPLAY_NUMBER);
  c.discovery_pin = 12;
  assert(!validate(c));
  c.discovery_pin = 19;
  assert(!validate(c));
  c.discovery_pin = 1;
  assert(!validate(c));
  c.discovery_pin = 40;
  assert(!validate(c));
  c.discovery_pin = NO_PIN;
  assert(validate(c));
  c.discovery_pin = 35;
  assert(validate(c));
  c.gpios[1].display_number = 1;
  assert(!validate(c));
  c.gpios[1].display_number = 34;
  assert(!validate(c)); // Also collide with an unmapped number.
  c.gpios[1].display_number = 0;
  assert(validate(c));
  c.gpios[1].display_number = 65534;
  assert(validate(c));
  c.discovery_pin = 4;
  c.peripheral_power_pin = 25;
  for (const bool active_high : {false, true}) {
    c.peripheral_power_active_high = active_high;
    const auto size = encode(c, bytes.data(), bytes.size());
    assert(size && decode(bytes.data(), size, result));
    assert(result.peripheral_power_pin == 25 && result.peripheral_power_active_high == active_high);
    bytes[size - 1] = 2;
    put(bytes.data() + 12, image_checksum(bytes.data(), size), 4);
    assert(!decode(bytes.data(), size, result)); // Reject unknown enable-polarity flags.
  }
  for (uint8_t pin : {uint8_t{4}, uint8_t{19}, uint8_t{23}, uint8_t{18}, uint8_t{5}, uint8_t{12},
                      uint8_t{16}, uint8_t{34}, uint8_t{6}, uint8_t{1}, uint8_t{40}}) {
    c.peripheral_power_pin = pin;
    assert(!validate(c)); // Discover, driver/input collisions, input-only and reserved pins.
  }
  c.peripheral_power_pin = NO_PIN;
  assert(validate(c));
  c.peripheral_power_pin = 25;
  const auto current_size = encode(c, bytes.data(), bytes.size());
  // v5 has the same driver/input records but only role/discovery in its trailer.
  const auto v5_size = current_size - 2;
  put(bytes.data() + 4, 5, 2);
  put(bytes.data() + 8, v5_size, 4);
  put(bytes.data() + 12, image_checksum(bytes.data(), v5_size), 4);
  assert(decode(bytes.data(), v5_size, result));
  assert(result.discovery_pin == c.discovery_pin && result.peripheral_power_pin == NO_PIN);
  assert(result.gpios[1].display_number == 65534);
  // Decode a v4 image with the old two-byte input records and one-byte trailer.
  c = fixture();
  c.gpio_count = 2;
  c.gpios[0] = {12, PULL_UP, true};
  c.gpios[1] = {34, PULL_NONE};
  assert(encode(c, bytes.data(), bytes.size()));
  const auto offset = HEADER_SIZE + c.count * RECORD_SIZE;
  const auto v4_size = offset + c.gpio_count * 2 + 1;
  bytes[offset + 2] = bytes[offset + GPIO_RECORD_SIZE];
  bytes[offset + 3] = bytes[offset + GPIO_RECORD_SIZE + 1];
  bytes[v4_size - 1] = c.role;
  put(bytes.data() + 4, 4, 2);
  put(bytes.data() + 8, v4_size, 4);
  put(bytes.data() + 12, image_checksum(bytes.data(), v4_size), 4);
  assert(decode(bytes.data(), v4_size, result) && result.discovery_pin == 16);
  assert(result.peripheral_power_pin == NO_PIN);
  assert(result.gpios[0].inverted && result.gpios[1].pin == 34);
  assert(result.gpios[0].display_number == DEFAULT_DISPLAY_NUMBER);
  bytes[offset] = 16;
  put(bytes.data() + 12, image_checksum(bytes.data(), v4_size), 4);
  assert(!decode(bytes.data(), v4_size, result)); // GPIO16 remains reserved for old records.
  std::puts("Hardware config: roles, corruption, pin and resource validation passed.");
}
