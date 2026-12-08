#include "ws2812_lighting_driver.hpp"
#include "../../diagnostics/hooks.hpp"
#include <cstdlib>
#include <cstring>
#include <new>
#include <esp_log.h>
#include <esp_timer.h>

ws2812_lighting_driver::~ws2812_lighting_driver() {
  // Never free a payload which a channel that failed to stop can still read.
  if (deinit() != ESP_OK)
    return;
  std::free(_pixels);
}

esp_err_t ws2812_lighting_driver::reserve_layout_pixels(uint32_t source, size_t count) {
  if (source || !count || count > MAX_PIXELS)
    return ESP_ERR_INVALID_ARG;
  if (count <= _capacity)
    return ESP_OK;
  if (_transmission_pending) {
    const auto error = recover_transmission();
    if (error != ESP_OK)
      return error;
  }
  static_assert(sizeof(color) == 3);
  auto* pixels = static_cast<color*>(std::calloc(1, count * sizeof(color) + 1));
  if (!pixels)
    return ESP_ERR_NO_MEM;
  for (size_t i = 0; i < count; ++i)
    new (pixels + i) color();
  if (_pixels)
    std::memcpy(pixels, _pixels, _capacity * sizeof(color));
  // show() waits for transmission completion; resizing runs on the same worker.
  std::free(_pixels);
  _pixels = pixels;
  _capacity = count;
  return ESP_OK;
}

esp_err_t ws2812_lighting_driver::init() {
  if (_ready || _channel)
    return ESP_ERR_INVALID_STATE;
  if (_diagnostic_id == UINT8_MAX)
    _diagnostic_id = next_diagnostic_id++;
  auto error = reserve_layout_pixels(0, _cfg.led_count);
  if (error != ESP_OK)
    return error;
  rmt_tx_channel_config_t config = {};
  config.clk_src = RMT_CLK_SRC_DEFAULT;
  config.gpio_num = _cfg.data_pin;
  config.resolution_hz = 10000000;
  config.mem_block_symbols = _cfg.rmt_mem_block_symbols;
  config.trans_queue_depth = 1;
  error = rmt_new_tx_channel(&config, &_channel);
  if (error != ESP_OK)
    return error;
  rmt_simple_encoder_config_t encoder = {};
  encoder.callback = encode_pixels;
  encoder.min_chunk_size = 1;
  error = rmt_new_simple_encoder(&encoder, &_encoder);
  if (error == ESP_OK) {
    error = rmt_enable(_channel);
    _channel_enabled = error == ESP_OK;
  }
  if (error != ESP_OK) {
    deinit();
    return error;
  }
  _ready = true;
  return ESP_OK;
}

esp_err_t ws2812_lighting_driver::deinit() {
  if (_channel) {
    if (_channel_enabled) {
      const auto error = rmt_disable(_channel);
      if (error != ESP_OK)
        return error;
      _channel_enabled = false;
    }
    const auto error = rmt_del_channel(_channel);
    if (error != ESP_OK)
      return error;
    _channel = nullptr;
  }
  if (_encoder) {
    rmt_del_encoder(_encoder);
    _encoder = nullptr;
  }
  _ready = false;
  _standby = false;
  _transmission_pending = false;
  return ESP_OK;
}

esp_err_t ws2812_lighting_driver::set_standby(bool standby) {
  if (!_ready)
    return ESP_ERR_INVALID_STATE;
  if (standby == _standby)
    return ESP_OK;
  if (standby) {
    auto err = clear();
    if (err == ESP_OK)
      err = show();
    if (err != ESP_OK)
      return err;
  }
  const auto err = standby ? rmt_disable(_channel) : rmt_enable(_channel);
  if (err == ESP_OK) {
    _standby = standby;
    _channel_enabled = !standby;
  }
  return err;
}

esp_err_t ws2812_lighting_driver::set_pixel(uint16_t index, alpha_color value) {
  if (index >= _capacity)
    return ESP_ERR_INVALID_ARG;
  if (_transmission_pending) {
    const auto error = recover_transmission();
    if (error != ESP_OK)
      return error;
  }
  _pixels[index] = value.alpha == 255 ? value.base_color : value.blend_with(_pixels[index]);
  return ESP_OK;
}
esp_err_t ws2812_lighting_driver::fill(alpha_color value) {
  for (size_t i = 0; i < _capacity; ++i) {
    const auto error = set_pixel(i, value);
    if (error != ESP_OK)
      return error;
  }
  return ESP_OK;
}
esp_err_t ws2812_lighting_driver::show() {
  if (!_ready || _standby)
    return ESP_ERR_INVALID_STATE;
  if (_transmission_pending || !_channel_enabled) {
    const auto error = recover_transmission();
    if (error != ESP_OK)
      return error;
  }
  auto* bytes = reinterpret_cast<uint8_t*>(_pixels);
  const auto pixel_bytes = _capacity * sizeof(color);
  bytes[pixel_bytes] = _brightness;
  rmt_transmit_config_t config = {};
  config.flags.queue_nonblocking = true;
  _transmission_pending = true;
  diagnostics::driver(_diagnostic_id, 6);
  diagnostics::progress(diagnostics::RMT, diagnostics::RUNNING, 1000);
  auto error = rmt_transmit(_channel, _encoder, _pixels, pixel_bytes + 1, &config);
  if (error == ESP_OK) {
    diagnostics::driver(_diagnostic_id, 1);
    // 28.8 us/pixel plus reset; allow 100 ms for scheduler and flash latency.
    error = rmt_tx_wait_all_done(_channel, int((_capacity * 29 + 999) / 1000 + 100));
  }
  if (error == ESP_OK) {
    _transmission_pending = false;
    diagnostics::driver(_diagnostic_id, 2);
  } else {
    diagnostics::driver(_diagnostic_id, 3, error);
    const auto now = uint64_t(esp_timer_get_time());
    if (now >= _next_error_log_us) {
      _next_error_log_us = now + 60000000;
      ESP_LOGW("ws2812", "RMT transmission failed: %s; resetting channel", esp_err_to_name(error));
    }
    const auto recovery_error = recover_transmission();
    diagnostics::driver(_diagnostic_id, recovery_error == ESP_OK ? 4 : 5, recovery_error);
  }
  if (!_transmission_pending)
    diagnostics::progress(diagnostics::RMT, diagnostics::WAITING, 0, true);
  return error;
}

esp_err_t ws2812_lighting_driver::recover_transmission() {
  if (_transmission_pending) {
    if (_channel_enabled) {
      const auto error = rmt_disable(_channel);
      if (error != ESP_OK)
        return error;
      _channel_enabled = false;
    }
    // disable stops the transmitter and returns its transaction to the completion queue.
    const auto error = rmt_tx_wait_all_done(_channel, 0);
    if (error != ESP_OK)
      return error;
    _transmission_pending = false;
  }
  if (!_channel_enabled && !_standby) {
    const auto error = rmt_enable(_channel);
    if (error != ESP_OK)
      return error;
    _channel_enabled = true;
  }
  return ESP_OK;
}

size_t ws2812_lighting_driver::encode_pixels(const void* data, size_t size, size_t written,
                                             size_t available, rmt_symbol_word_t* symbols,
                                             bool* done, void*) {
  const auto* bytes = static_cast<const uint8_t*>(data);
  // The final byte belongs to the allocation, not to the physical strip. It
  // snapshots brightness without making the ISR depend on driver lifetime.
  const auto pixel_bytes = size - 1;
  const auto brightness = bytes[pixel_bytes];
  size_t count = 0;
  while (count < available && written < pixel_bytes * 8) {
    const auto byte_index = written / 8;
    const auto component = byte_index % 3;
    const auto rgb_index = byte_index - component + (component == 0 ? 1 : component == 1 ? 0 : 2);
    const uint8_t value = uint16_t(bytes[rgb_index]) * brightness / 255;
    // Convert once per byte, including when a callback ends partway through it.
    do {
      const bool bit = value & (0x80u >> (written % 8));
      auto& symbol = symbols[count++];
      symbol.level0 = 1;
      symbol.duration0 = bit ? 9 : 3;
      symbol.level1 = 0;
      symbol.duration1 = bit ? 3 : 9;
      ++written;
    } while (count < available && written % 8);
  }
  if (count < available && written == pixel_bytes * 8) {
    auto& reset = symbols[count++];
    reset.level0 = reset.level1 = 0;
    reset.duration0 = reset.duration1 = 1400; // 280 us latch/reset, including WS2812B-V5.
    *done = true;
  }
  return count;
}
