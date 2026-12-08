#pragma once

#include "hooks.hpp"
#include <esp_err.h>

namespace diagnostics {
// Failure is optional: lighting/OTA remain available without this service.
esp_err_t init(bool master);
// Start optional queues/workers after the essential BLE and playback allocations.
esp_err_t init_transport();
bool receive(const uint8_t* mac, const uint8_t* data, size_t size);
bool submit(uint16_t connection, const uint8_t* data, size_t size);
size_t response(uint16_t connection, uint8_t* data, size_t capacity);
void disconnect(uint16_t connection);
void restart(reset_cause reason);
bool safe_mode();
} // namespace diagnostics
