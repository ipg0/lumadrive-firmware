#include "standby_reboot/standby_reboot.hpp"
#include <freertos/task.h>
#include <cassert>
#include <cstdio>

namespace {
constexpr int64_t HOUR = 60LL * 60 * 1000000;
int64_t now = 0;
bool reject_task = false;
void (*worker)(void*) = nullptr;
struct iteration_done {};
struct restarted {};
unsigned waits = 0;

bool poll() {
  waits = 0;
  try {
    worker(nullptr);
  } catch (iteration_done&) {
    return false;
  } catch (restarted&) {
    return true;
  }
  assert(false);
  return false;
}
} // namespace
int64_t esp_timer_get_time() { return now; }
void esp_restart() { throw restarted{}; }
void vTaskDelay(TickType_t ticks) {
  assert(ticks == pdMS_TO_TICKS(60000));
  if (++waits > 1)
    throw iteration_done{};
}
int xTaskCreate(void (*callback)(void*), const char*, uint32_t, void*, unsigned, void*) {
  if (reject_task)
    return 0;
  worker = callback;
  return pdPASS;
}
int main() {
  assert(standby_reboot::init(true) == ESP_OK && !worker);
  reject_task = true;
  assert(standby_reboot::init(false) == ESP_ERR_NO_MEM);
  reject_task = false;
  assert(standby_reboot::init(false) == ESP_OK && worker);
  assert(standby_reboot::init(false) == ESP_ERR_INVALID_STATE);
  standby_reboot::set_standby(true); // A start time of zero is valid.
  now = 10 * HOUR;
  assert(!poll());
  now = 24 * HOUR;
  assert(!poll()); // Uptime must be greater than 24 hours.
  ++now;
  assert(poll());
  standby_reboot::set_standby(false);
  now = 100 * HOUR;
  assert(!poll());
  standby_reboot::set_standby(true);
  now += 9 * HOUR;
  standby_reboot::set_standby(true); // Repeated reports retain the start time.
  assert(!poll());
  now += HOUR - 1;
  assert(!poll());
  ++now;
  assert(poll()); // No matrix worker or radio task has run during this interval.
  standby_reboot::set_standby(false);
  standby_reboot::set_standby(true);
  now += 9 * HOUR;
  standby_reboot::set_standby(false);
  standby_reboot::set_standby(true);
  now += HOUR;
  assert(!poll()); // Standby periods do not accumulate across wakeups.
  now += 9 * HOUR;
  assert(poll());
  std::puts("Standby reboot: slave-only task, uptime/idle boundaries, wake reset and independent "
            "progress passed.");
}
