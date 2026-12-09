#pragma once

#include "../lighting_driver/lighting_driver.hpp"

namespace connected_lighting_drivers {

esp_err_t init();
esp_err_t status();

// Provisioned registry slots 1..6 are independent of hardware type.
constexpr uint32_t MAX_DRIVERS = 6;
rgb_lighting_driver* find(uint32_t id);
bool uses_gpio(uint32_t pin);
// Returns the provisioned pull setting for a GPIO input, if present.
bool gpio_input(uint32_t pin, uint8_t& pull, bool* inverted = nullptr);
uint8_t discovery_pin();
uint16_t gpio_display_number(uint32_t pin);
uint8_t node_role();
// Boot enables the optional rail before driver initialization. Standby/wake
// calls this only after stopping outputs / before resuming them, respectively.
esp_err_t set_peripheral_power(bool enabled);

} // namespace connected_lighting_drivers
