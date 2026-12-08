#include "standby_reboot.hpp"
#include "../diagnostics/diagnostics.hpp"

namespace standby_reboot {
esp_err_t init(bool master) { return diagnostics::init(master); }

void set_standby(bool standby) {
  diagnostics::power(standby ? diagnostics::TRANSITIONING : diagnostics::ACTIVE);
}
} // namespace standby_reboot
