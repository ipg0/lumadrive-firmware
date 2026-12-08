#pragma once
#include <esp_err.h>
#include <cstdint>
struct wifi_init_config_t {};
#define WIFI_INIT_CONFIG_DEFAULT()                                                                 \
  wifi_init_config_t {}
constexpr int WIFI_STORAGE_RAM = 0, WIFI_MODE_STA = 1, WIFI_SECOND_CHAN_NONE = 0;
constexpr uint16_t ESP_WIFI_CONNECTIONLESS_INTERVAL_DEFAULT_MODE = 0;
inline esp_err_t esp_wifi_init(const wifi_init_config_t*) { return ESP_OK; }
inline esp_err_t esp_wifi_set_storage(int) { return ESP_OK; }
inline esp_err_t esp_wifi_set_mode(int) { return ESP_OK; }
inline esp_err_t esp_wifi_start() { return ESP_OK; }
inline esp_err_t esp_wifi_set_channel(int, int) { return ESP_OK; }
inline esp_err_t esp_wifi_connectionless_module_set_wake_interval(uint16_t) { return ESP_OK; }
