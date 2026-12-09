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
bool initialized = false;
bool standby_complete = false;
} // namespace

esp_err_t init(bool master) {
  if (active_lock || suspended)
    return ESP_ERR_INVALID_STATE;
  initialized = false;
  // Keep the master's BLE and lighting timing unchanged. Slave discovery and
  // active playback also retain the full configured CPU clock via this lock.
  if (master) {
    initialized = true;
    return ESP_OK;
  }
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
  initialized = true;
  return ESP_OK;
}

bool standby_allowed() { return suspended && standby_complete && !active_lock_held; }

esp_err_t set_standby(bool standby) {
  if (!initialized)
    return ESP_ERR_INVALID_STATE;
  if ((standby && standby_allowed()) ||
      (!standby && !suspended && (!active_lock || active_lock_held)))
    return ESP_OK;
  diagnostics::power(diagnostics::TRANSITIONING, false);
  standby_complete = false;
  // Acquire before touching peripherals on wake. On a partial failure retain
  // the lock and retry; never allow CPU sleep with partially resumed outputs.
  if (active_lock && !active_lock_held) {
    const auto err = esp_pm_lock_acquire(active_lock);
    if (err != ESP_OK)
      return err;
    active_lock_held = true;
  }
  if (standby)
    suspended = true;
  if (!standby) {
    const auto err = connected_lighting_drivers::set_peripheral_power(true);
    if (err != ESP_OK)
      return err;
  }
  for (uint32_t id = 1; id <= connected_lighting_drivers::MAX_DRIVERS; ++id) {
    auto* driver = connected_lighting_drivers::find(id);
    if (driver && driver->_is_ready()) {
      auto err = driver->set_standby(standby);
      if (err == ESP_OK && !standby) {
        // A powered-up strip/register must receive a known dark frame even
        // while the fresh HELLO/definitions/snapshot are still in flight.
        err = driver->clear();
        if (err == ESP_OK)
          err = driver->show();
      }
      if (err != ESP_OK)
        return err;
    }
  }
  suspended = standby;
  if (standby) {
    auto err = connected_lighting_drivers::set_peripheral_power(false);
    if (err != ESP_OK)
      return err;
    if (active_lock)
      err = esp_pm_lock_release(active_lock);
    if (err != ESP_OK)
      return err;
    active_lock_held = false;
    standby_complete = true;
  }
  diagnostics::power(standby ? diagnostics::STANDBY : diagnostics::ACTIVE, standby && active_lock);
  ESP_LOGI("node_power", "%s",
           standby ? "Outputs paused; peripheral standby enabled" : "CPU awake; outputs resumed");
  return ESP_OK;
}
} // namespace node_power
