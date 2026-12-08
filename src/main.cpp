#include "ble_interop/ble_interop.hpp"
#include "connected_lighting_drivers/connected_lighting_drivers.hpp"
#include "global_config/global_config.hpp"
#include "master_clock_manager/master_clock_manager.hpp"
#include "mesh_interop/mesh_interop.hpp"
#include "mesh_interop/packet_router.hpp"
#include "matrix_runtime/matrix_service.hpp"
#include "hardware_config/hardware_config.hpp"
#include "ota_update/ota_update.hpp"
#include "ota_update/mesh_ota.hpp"
#include "node_power/node_power.hpp"
#include "standby_reboot/standby_reboot.hpp"
#include "diagnostics/diagnostics.hpp"
#include <esp_err.h>
#include <esp_log.h>
#include <esp_heap_caps.h>
#include <freertos/task.h>

extern "C" {
void app_main() {
  // Clear retained LED frames before initializing storage, networking or mesh.
  const auto lighting_status = connected_lighting_drivers::init();
  if (lighting_status != ESP_OK)
    ESP_LOGE("main", "Hardware configuration or lighting initialization failed: %s",
             esp_err_to_name(lighting_status));
  if (connected_lighting_drivers::node_role() == hardware_config::NODE_UNCONFIGURED) {
    ESP_LOGE("main", "Hardware role missing; provision this node over USB");
    return;
  }
  global_config::instance();
  ESP_ERROR_CHECK(node_power::init(global_config::instance().is_master_node()));
  const auto diagnostic_status = standby_reboot::init(global_config::instance().is_master_node());
  if (diagnostic_status != ESP_OK)
    ESP_LOGW("main", "Optional diagnostics unavailable: %s", esp_err_to_name(diagnostic_status));
  master_clock_manager::instance();
  ESP_ERROR_CHECK(ota_update::init());
  ESP_ERROR_CHECK(mesh_ota::init());
  ESP_ERROR_CHECK(mesh_packet_router().add(mesh_ota::receive) ? ESP_OK : ESP_ERR_NO_MEM);
  ESP_ERROR_CHECK(mesh_packet_router().add(matrix_service::receive) ? ESP_OK : ESP_ERR_NO_MEM);
  mesh_packet_router().add(diagnostics::receive);
  mesh_interop::instance();
  // NimBLE's fixed pools must exist before the matrix worker can restore a
  // saved configuration. Its task runs on core 1 and otherwise races BLE init.
  ble_interop::instance();
  ESP_ERROR_CHECK(matrix_service::init());
  // The worker's restore can temporarily hold two players and decoded config.
  // Keep optional task stacks out of that peak; the independent supervisor is
  // already running and enforces the matrix startup deadline if restore stalls.
  while (!matrix_service::startup_complete())
    vTaskDelay(pdMS_TO_TICKS(10));
  const auto transport_status = diagnostics::init_transport();
  if (transport_status != ESP_OK)
    ESP_LOGW("main", "Optional diagnostic transport unavailable: %s",
             esp_err_to_name(transport_status));
  ESP_LOGI("main", "Startup complete; free heap: %u, largest internal block: %u",
           unsigned(esp_get_free_heap_size()),
           unsigned(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)));
}
}
