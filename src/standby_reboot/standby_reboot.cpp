#include "standby_reboot.hpp"
#include <cstdint>
#include <mutex>
#include <esp_log.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

namespace standby_reboot {
namespace {
constexpr uint64_t MIN_UPTIME_US = 24ULL * 60 * 60 * 1000000;
constexpr uint64_t STANDBY_US = 10ULL * 60 * 60 * 1000000;
std::mutex state_mutex;
bool initialized = false, in_standby = false;
uint64_t standby_since = 0;

void maintenance_task(void*) {
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(60000));
    // This mutex only protects a few assignments. No matrix/radio/driver locks are needed.
    std::lock_guard<std::mutex> lock(state_mutex);
    const auto now = uint64_t(esp_timer_get_time());
    if (in_standby && now > MIN_UPTIME_US && now >= standby_since &&
        now - standby_since >= STANDBY_US) {
      ESP_LOGW("standby_reboot", "Restarting slave after ten hours in standby; uptime %llu us",
               static_cast<unsigned long long>(now));
      esp_restart();
    }
  }
}
} // namespace

esp_err_t init(bool master) {
  if (master)
    return ESP_OK;
  std::lock_guard<std::mutex> lock(state_mutex);
  if (initialized)
    return ESP_ERR_INVALID_STATE;
  if (xTaskCreate(maintenance_task, "standby_reboot", 3072, nullptr, 3, nullptr) != pdPASS)
    return ESP_ERR_NO_MEM;
  initialized = true;
  return ESP_OK;
}

void set_standby(bool standby) {
  std::lock_guard<std::mutex> lock(state_mutex);
  if (standby && !in_standby)
    standby_since = uint64_t(esp_timer_get_time());
  in_standby = standby;
}
} // namespace standby_reboot
