#pragma once
#include <esp_err.h>

namespace node_power {
esp_err_t init(bool master);
// Called only by the matrix worker, after blanking playback. Stops outputs
// before cutting the optional peripheral rail; restores power before rendering.
esp_err_t set_standby(bool standby);
bool standby_allowed();
} // namespace node_power
