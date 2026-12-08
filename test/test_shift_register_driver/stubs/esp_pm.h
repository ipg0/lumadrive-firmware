#pragma once
#include <esp_err.h>
using esp_pm_lock_handle_t = void*;
enum esp_pm_lock_type_t { ESP_PM_CPU_FREQ_MAX };
struct esp_pm_config_t {
  int max_freq_mhz, min_freq_mhz;
  bool light_sleep_enable;
};
esp_err_t esp_pm_configure(const void*);
esp_err_t esp_pm_lock_create(esp_pm_lock_type_t, int, const char*, esp_pm_lock_handle_t*);
esp_err_t esp_pm_lock_acquire(esp_pm_lock_handle_t);
esp_err_t esp_pm_lock_release(esp_pm_lock_handle_t);
esp_err_t esp_pm_lock_delete(esp_pm_lock_handle_t);
