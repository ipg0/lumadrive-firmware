#pragma once
#include <cstddef>
#include <cstdint>
#include <esp_err.h>
constexpr uint32_t MALLOC_CAP_INTERNAL = 1, MALLOC_CAP_8BIT = 2;
inline size_t heap_caps_get_largest_free_block(uint32_t) { return 40000; }
inline esp_err_t heap_caps_register_failed_alloc_callback(void (*)(size_t, uint32_t, const char*)) {
  return ESP_OK;
}
