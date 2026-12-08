#pragma once
#include <cstdint>
enum esp_reset_reason_t {
  ESP_RST_UNKNOWN,
  ESP_RST_POWERON,
  ESP_RST_EXT,
  ESP_RST_SW,
  ESP_RST_PANIC,
  ESP_RST_INT_WDT,
  ESP_RST_TASK_WDT,
  ESP_RST_WDT,
  ESP_RST_DEEPSLEEP,
  ESP_RST_BROWNOUT
};
esp_reset_reason_t esp_reset_reason();
void esp_restart();
inline uint32_t diagnostic_free_heap = 100000;
inline uint32_t esp_get_free_heap_size() { return diagnostic_free_heap; }
inline uint32_t esp_get_minimum_free_heap_size() { return 50000; }
