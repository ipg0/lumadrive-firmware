#include "node_power.hpp"
#include "../diagnostics/hooks.hpp"
#include "../connected_lighting_drivers/connected_lighting_drivers.hpp"
#include <esp_log.h>
#include <esp_pm.h>
#include <sdkconfig.h>

namespace node_power {
namespace {
esp_pm_lock_handle_t active_lock = nullptr;
bool active_lock_held = false;
bool suspended = false;
} // namespace

esp_err_t init(bool master) {
  // Keep the master's BLE and lighting timing unchanged. Slave discovery and
  // active playback also retain the full configured CPU clock via this lock.
  if (master)
    return ESP_OK;
  auto err = esp_pm_lock_create(ESP_PM_CPU_FREQ_MAX, 0, "slave_active", &active_lock);
  if (err != ESP_OK)
    return err;
  err = esp_pm_lock_acquire(active_lock);
  if (err == ESP_OK) {
    active_lock_held = true;
    const esp_pm_config_t config = {CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ, 40, true};
    err = esp_pm_configure(&config);
  }
  if (err != ESP_OK) {
    if (active_lock_held)
      esp_pm_lock_release(active_lock);
    esp_pm_lock_delete(active_lock);
    active_lock = nullptr;
    active_lock_held = false;
    return err;
  }
  ESP_LOGI("node_power", "Slave automatic light sleep enabled during standby; CPU %d/40 MHz",
           CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ);
  return ESP_OK;
}

bool standby_allowed() { return suspended && !active_lock_held; }

esp_err_t set_standby(bool standby) {
  if (!active_lock)
    return ESP_ERR_INVALID_STATE;
  if ((standby && standby_allowed()) || (!standby && !suspended && active_lock_held))
    return ESP_OK;
  diagnostics::power(diagnostics::TRANSITIONING, false);
  // Acquire before touching peripherals on wake. On a partial failure retain
  // the lock and retry; never allow CPU sleep with partially resumed outputs.
  if (!active_lock_held) {
    const auto err = esp_pm_lock_acquire(active_lock);
    if (err != ESP_OK)
      return err;
    active_lock_held = true;
  }
  if (standby)
    suspended = true;
  for (uint32_t id = 1; id <= connected_lighting_drivers::MAX_DRIVERS; ++id) {
    auto* driver = connected_lighting_drivers::find(id);
    if (driver && driver->_is_ready()) {
      const auto err = driver->set_standby(standby);
      if (err != ESP_OK)
        return err;
    }
  }
  suspended = standby;
  if (standby) {
    const auto err = esp_pm_lock_release(active_lock);
    if (err != ESP_OK)
      return err;
    active_lock_held = false;
  }
  diagnostics::power(standby ? diagnostics::STANDBY : diagnostics::ACTIVE, standby);
  ESP_LOGI("node_power", "%s",
           standby ? "Outputs paused; CPU light sleep allowed" : "CPU awake; outputs resumed");
  return ESP_OK;
}
} // namespace node_power
