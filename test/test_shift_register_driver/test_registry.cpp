#include <cassert>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>
#include <array>
#include "node_power/node_power.hpp"
#include <esp_pm.h>
#include "../../src/connected_lighting_drivers/connected_lighting_drivers.cpp"

namespace {
struct strip {
  size_t symbols;
  bool enabled = false;
  bool pending = false;
  const uint8_t* payload = nullptr;
};
unsigned cpu_locks = 0, rmt_enabled = 0;
bool reject_resume = false, reject_suspend = false;
bool reject_completion = false, reject_transmit = false;
size_t rmt_used = 0;
std::vector<size_t> allocations;
std::vector<uint8_t> last_pixels;
std::vector<uint8_t> last_payload;
std::array<gpio_config_t, 40> gpio_configs{};
std::array<uint8_t, hardware_config::MAX_IMAGE_SIZE> partition_bytes{};
esp_partition_t partition{partition_bytes.size()};
bool partition_present = true;
} // namespace
const esp_partition_t* esp_partition_find_first(esp_partition_type_t, esp_partition_subtype_t,
                                                const char* name) {
  assert(!strcmp(name, "hardwarecfg"));
  return partition_present ? &partition : nullptr;
}
esp_err_t esp_partition_read(const esp_partition_t*, size_t offset, void* data, size_t size) {
  if (offset + size > partition_bytes.size())
    return ESP_ERR_INVALID_SIZE;
  memcpy(data, partition_bytes.data() + offset, size);
  return ESP_OK;
}
esp_err_t rmt_new_tx_channel(const rmt_tx_channel_config_t* cfg, rmt_channel_handle_t* handle) {
  assert(cfg->mem_block_symbols && cfg->mem_block_symbols % 64 == 0);
  if (rmt_used + cfg->mem_block_symbols > 512)
    return ESP_ERR_NO_MEM;
  rmt_used += cfg->mem_block_symbols;
  allocations.push_back(cfg->mem_block_symbols);
  *handle = new strip{cfg->mem_block_symbols};
  return ESP_OK;
}
esp_err_t rmt_del_channel(rmt_channel_handle_t handle) {
  auto* s = static_cast<strip*>(handle);
  rmt_used -= s->symbols;
  delete s;
  return ESP_OK;
}
esp_err_t rmt_enable(rmt_channel_handle_t channel) {
  if (reject_resume)
    return ESP_ERR_NO_MEM;
  auto* s = static_cast<strip*>(channel);
  assert(!s->enabled);
  s->enabled = true;
  ++rmt_enabled;
  return ESP_OK;
}
esp_err_t rmt_disable(rmt_channel_handle_t channel) {
  auto* s = static_cast<strip*>(channel);
  if (s->pending)
    assert(!memcmp(s->payload, last_payload.data(), last_payload.size()));
  if (reject_suspend)
    return ESP_ERR_NO_MEM;
  assert(s->enabled);
  s->enabled = false;
  --rmt_enabled;
  return ESP_OK;
}
esp_err_t esp_pm_lock_create(esp_pm_lock_type_t, int, const char*, esp_pm_lock_handle_t* lock) {
  *lock = &cpu_locks;
  return ESP_OK;
}
esp_err_t esp_pm_lock_acquire(esp_pm_lock_handle_t) {
  assert(cpu_locks == 0);
  ++cpu_locks;
  return ESP_OK;
}
esp_err_t esp_pm_lock_release(esp_pm_lock_handle_t) {
  assert(cpu_locks == 1);
  --cpu_locks;
  return ESP_OK;
}
esp_err_t esp_pm_lock_delete(esp_pm_lock_handle_t) { return ESP_OK; }
esp_err_t esp_pm_configure(const void* config) {
  const auto& c = *static_cast<const esp_pm_config_t*>(config);
  assert(cpu_locks == 1 && c.light_sleep_enable && c.max_freq_mhz == 160 && c.min_freq_mhz == 40);
  return ESP_OK;
}
esp_err_t rmt_tx_wait_all_done(rmt_channel_handle_t channel, int timeout) {
  assert(timeout >= 0 && timeout <= 160);
  auto* s = static_cast<strip*>(channel);
  if (s->pending && reject_completion && timeout > 0)
    return ESP_ERR_TIMEOUT;
  s->pending = false;
  return ESP_OK;
}
esp_err_t rmt_new_simple_encoder(const rmt_simple_encoder_config_t* config,
                                 rmt_encoder_handle_t* handle) {
  *handle = new rmt_simple_encoder_config_t(*config);
  return ESP_OK;
}
esp_err_t rmt_del_encoder(rmt_encoder_handle_t handle) {
  delete static_cast<rmt_simple_encoder_config_t*>(handle);
  return ESP_OK;
}
esp_err_t rmt_transmit(rmt_channel_handle_t channel, rmt_encoder_handle_t handle, const void* data,
                       size_t size, const rmt_transmit_config_t* config) {
  assert(config->flags.queue_nonblocking);
  if (reject_transmit)
    return ESP_ERR_INVALID_STATE;
  const auto* bytes = static_cast<const uint8_t*>(data);
  // Disabled channels may not transmit or silently reacquire the PM lock.
  assert(static_cast<strip*>(channel)->enabled);
  assert(!static_cast<strip*>(channel)->pending);
  static_cast<strip*>(channel)->pending = true;
  static_cast<strip*>(channel)->payload = bytes;
  last_payload.assign(bytes, bytes + size);
  assert(size > 1 && (size - 1) % 3 == 0);
  const auto pixel_bytes = size - 1;
  last_pixels.resize(pixel_bytes);
  for (size_t i = 0; i < pixel_bytes; i += 3) {
    last_pixels[i] = uint16_t(bytes[i + 1]) * bytes[pixel_bytes] / 255;
    last_pixels[i + 1] = uint16_t(bytes[i]) * bytes[pixel_bytes] / 255;
    last_pixels[i + 2] = uint16_t(bytes[i + 2]) * bytes[pixel_bytes] / 255;
  }
  const auto& encoder = *static_cast<rmt_simple_encoder_config_t*>(handle);
  // Exercise byte boundaries and a reset symbol deferred to the next chunk.
  for (size_t chunk : {1, 7, 64, 512}) {
    std::vector<rmt_symbol_word_t> symbols(chunk);
    size_t written = 0;
    bool done = false;
    while (!done) {
      const auto count =
          encoder.callback(data, size, written, chunk, symbols.data(), &done, encoder.arg);
      assert(count && count <= chunk);
      for (size_t i = 0; i < count; ++i) {
        const auto bit = written + i;
        if (bit < pixel_bytes * 8) {
          const bool one = last_pixels[bit / 8] & (0x80u >> (bit % 8));
          assert(symbols[i].level0 == 1 && symbols[i].level1 == 0);
          assert(symbols[i].duration0 == (one ? 9 : 3) && symbols[i].duration1 == (one ? 3 : 9));
        } else {
          assert(bit == pixel_bytes * 8 && !symbols[i].level0 && !symbols[i].level1);
          assert(symbols[i].duration0 + symbols[i].duration1 == 2800 && done);
        }
      }
      written += count;
    }
    assert(written == pixel_bytes * 8 + 1);
  }
  return ESP_OK;
}
esp_err_t gpio_config(const gpio_config_t* config) {
  for (size_t i = 0; i < gpio_configs.size(); ++i)
    if (config->pin_bit_mask & (uint64_t(1) << i))
      gpio_configs[i] = *config;
  return ESP_OK;
}
esp_err_t gpio_set_level(gpio_num_t, uint32_t) { return ESP_OK; }
esp_err_t gptimer_new_timer(const gptimer_config_t*, gptimer_handle_t* handle) {
  *handle = reinterpret_cast<void*>(1);
  return ESP_OK;
}
esp_err_t gptimer_register_event_callbacks(gptimer_handle_t, const gptimer_event_callbacks_t*,
                                           void*) {
  return ESP_OK;
}
esp_err_t gptimer_set_alarm_action(gptimer_handle_t, const gptimer_alarm_config_t*) {
  return ESP_OK;
}
esp_err_t gptimer_get_raw_count(gptimer_handle_t, uint64_t* count) {
  *count = 0;
  return ESP_OK;
}
esp_err_t gptimer_enable(gptimer_handle_t) { return ESP_OK; }
esp_err_t gptimer_start(gptimer_handle_t) { return ESP_OK; }
esp_err_t gptimer_stop(gptimer_handle_t) { return ESP_OK; }
esp_err_t gptimer_disable(gptimer_handle_t) { return ESP_OK; }
esp_err_t gptimer_del_timer(gptimer_handle_t) { return ESP_OK; }

int main() {
  using namespace hardware_config;
  configuration config{};
  config.count = 2;
  config.role = NODE_MASTER;
  config.drivers[0] = {.id = 1, .type = WS2812, .data_pin = 19, .default_pixels = 60};
  config.drivers[1] = {.id = 2,
                       .type = HC595,
                       .data_pin = 23,
                       .clock_pin = 18,
                       .latch_pin = 5,
                       .led_count = 1,
                       .bcm_base_period_us = 10,
                       .leds = {{{0, 1, 2, false}, {}}}};
  config.gpio_count = 2;
  config.discovery_pin = 4;
  config.gpios[0] = {12, PULL_UP, false, 1};
  config.gpios[1] = {13, PULL_DOWN};
  assert(encode(config, partition_bytes.data(), partition_bytes.size()));
  assert(init_registered_drivers() == ESP_OK);
  assert(connected_lighting_drivers::node_role() == NODE_MASTER);
  assert(connected_lighting_drivers::discovery_pin() == 4);
  assert(connected_lighting_drivers::gpio_display_number(12) == 1);
  assert(connected_lighting_drivers::gpio_display_number(13) == DEFAULT_DISPLAY_NUMBER);
  assert(allocations.back() == 512);
  auto* led_strip_driver = connected_lighting_drivers::find(1);
  assert(led_strip_driver && connected_lighting_drivers::find(2));
  assert(connected_lighting_drivers::uses_gpio(19) && connected_lighting_drivers::uses_gpio(23));
  assert(!connected_lighting_drivers::uses_gpio(12));
  uint8_t pull = 0;
  assert(connected_lighting_drivers::gpio_input(12, pull) && pull == PULL_UP);
  assert(gpio_configs[12].mode == GPIO_MODE_INPUT &&
         gpio_configs[12].pull_up_en == GPIO_PULLUP_ENABLE);
  assert(gpio_configs[13].pull_down_en == GPIO_PULLDOWN_ENABLE &&
         gpio_configs[13].intr_type == GPIO_INTR_DISABLE);
  led_strip_driver->set_pixel(0, alpha_color(color(10, 20, 30)));
  const auto initial_allocations = allocations.size();
  assert(led_strip_driver->reserve_layout_pixels(0, 120) == ESP_OK);
  assert(led_strip_driver->get_pixel_count() == 120 && allocations.size() == initial_allocations);
  led_strip_driver->show();
  assert(last_pixels.size() == 360);
  assert(last_pixels[0] == 20 && last_pixels[1] == 10 && last_pixels[2] == 30 &&
         last_pixels.back() == 0);
  for (uint8_t brightness : {uint8_t{0}, uint8_t{127}, uint8_t{255}}) {
    assert(led_strip_driver->set_global_brightness(brightness) == ESP_OK);
    assert(led_strip_driver->show() == ESP_OK);
    assert(last_pixels[0] == 20u * brightness / 255 && last_pixels[1] == 10u * brightness / 255 &&
           last_pixels[2] == 30u * brightness / 255);
  }
  assert(led_strip_driver->reserve_layout_pixels(0, ws2812_lighting_driver::MAX_PIXELS + 1) ==
         ESP_ERR_INVALID_ARG);
  assert(led_strip_driver->reserve_layout_pixels(1, 10) == ESP_ERR_INVALID_ARG);
  assert(led_strip_driver->get_pixel_count() == 120);
  reject_completion = true;
  assert(led_strip_driver->show() == ESP_ERR_TIMEOUT);
  reject_completion = false;
  assert(led_strip_driver->show() == ESP_OK && rmt_enabled == 1);
  assert(allocations.size() == initial_allocations); // Recovery retains channel and encoder.
  reject_completion = true;
  reject_suspend = true;
  assert(led_strip_driver->show() == ESP_ERR_TIMEOUT);
  assert(led_strip_driver->set_pixel(0, alpha_color(color(100, 110, 120))) == ESP_ERR_NO_MEM);
  assert(led_strip_driver->fill(alpha_color(color(200, 210, 220))) == ESP_ERR_NO_MEM);
  assert(led_strip_driver->clear() == ESP_ERR_NO_MEM);
  assert(led_strip_driver->set_global_brightness(100) == ESP_OK);
  assert(led_strip_driver->show() == ESP_ERR_NO_MEM); // RGB and brightness snapshot stay immutable.
  assert(led_strip_driver->reserve_layout_pixels(0, 121) == ESP_ERR_NO_MEM);
  assert(led_strip_driver->get_pixel_count() == 120);
  reject_completion = reject_suspend = false;
  assert(led_strip_driver->set_pixel(0, alpha_color(color(100, 110, 120))) == ESP_OK);
  assert(led_strip_driver->show() == ESP_OK);
  assert(last_pixels[0] == 110u * 100 / 255 && last_pixels[1] == 100u * 100 / 255);
  reject_transmit = true;
  assert(led_strip_driver->show() == ESP_ERR_INVALID_STATE);
  reject_transmit = false;
  assert(led_strip_driver->show() == ESP_OK);
  for (size_t count : {size_t{800}, ws2812_lighting_driver::MAX_PIXELS}) {
    assert(led_strip_driver->reserve_layout_pixels(0, count) == ESP_OK);
    assert(led_strip_driver->set_pixel(count - 1, alpha_color(color(255, 127, 63))) == ESP_OK);
    assert(led_strip_driver->show() == ESP_OK);
    assert(last_payload.size() == count * 3 + 1 && last_pixels.size() == count * 3);
    assert(last_pixels[count * 3 - 3] == 127u * 100 / 255 && last_pixels[count * 3 - 2] == 100 &&
           last_pixels.back() == 63u * 100 / 255);
    assert(last_pixels[0] == 110u * 100 / 255); // Existing pixels survive growth.
  }
  assert(node_power::init(true) == ESP_OK && cpu_locks == 0); // Masters keep existing policy.
  assert(node_power::init(false) == ESP_OK && cpu_locks == 1);
  reject_suspend = true;
  assert(node_power::set_standby(true) == ESP_ERR_NO_MEM && cpu_locks == 1);
  reject_suspend = false;
  assert(node_power::set_standby(true) == ESP_OK && node_power::standby_allowed());
  assert(cpu_locks == 0 && rmt_enabled == 0 && allocations.size() == initial_allocations);
  assert(led_strip_driver->show() == ESP_ERR_INVALID_STATE);
  for (auto pixel : last_pixels)
    assert(pixel == 0);
  assert(node_power::set_standby(true) == ESP_OK && cpu_locks == 0);
  reject_resume = true;
  assert(node_power::set_standby(false) == ESP_ERR_NO_MEM && cpu_locks == 1);
  assert(!node_power::standby_allowed());
  reject_resume = false;
  assert(node_power::set_standby(false) == ESP_OK && cpu_locks == 1 && rmt_enabled == 1);
  assert(node_power::set_standby(false) == ESP_OK && cpu_locks == 1);
  assert(allocations.size() == initial_allocations && led_strip_driver->show() == ESP_OK);
  for (auto& driver : drivers)
    if (driver) {
      driver->deinit();
      driver.reset();
    }
  const int pins[] = {19, 21, 22, 25, 26, 27};
  config = {};
  config.count = 6;
  config.role = NODE_SLAVE;
  for (size_t i = 0; i < config.count; ++i)
    config.drivers[i] = {
        .id = uint8_t(i + 1), .type = WS2812, .data_pin = uint8_t(pins[i]), .default_pixels = 60};
  assert(encode(config, partition_bytes.data(), partition_bytes.size()));
  const auto start = allocations.size();
  assert(init_registered_drivers() == ESP_OK);
  assert(connected_lighting_drivers::node_role() == NODE_SLAVE);
  assert(rmt_used == 384 && allocations.size() == start + 6);
  for (size_t i = start; i < allocations.size(); ++i)
    assert(allocations[i] == 64);
  for (auto& driver : drivers)
    if (driver) {
      driver->deinit();
      driver.reset();
    }
  config.drivers[1] = config.drivers[5];
  config.count = 2;
  assert(encode(config, partition_bytes.data(), partition_bytes.size()));
  assert(init_registered_drivers() == ESP_OK);
  assert(connected_lighting_drivers::find(1) && connected_lighting_drivers::find(6));
  assert(!connected_lighting_drivers::find(2) && rmt_used == 512);
  for (auto& driver : drivers)
    if (driver) {
      driver->deinit();
      driver.reset();
    }
  assert(rmt_used == 0);
  partition_bytes[16] ^= 1;
  assert(init_registered_drivers() == ESP_ERR_INVALID_ARG && !connected_lighting_drivers::find(1));
  partition_present = false;
  assert(init_registered_drivers() == ESP_ERR_NOT_FOUND && !connected_lighting_drivers::find(1));
  std::puts(
      "Provisioned registry: image validation, six strips, RMT budget and sparse slots passed.");
}
