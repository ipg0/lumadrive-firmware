#pragma once
#include <esp_err.h>

namespace standby_reboot {
// Creates a separate maintenance task on slaves only.
esp_err_t init(bool master);
// Publish logical standby before touching peripherals; repeated calls retain its start time.
void set_standby(bool standby);
} // namespace standby_reboot
