#include "mesh_interop/mesh_interop.hpp"
#include "mesh_interop/mesh_interop_frame/mesh_interop_frame.hpp"
#include "global_config/global_config.hpp"
#include "diagnostics/hooks.hpp"
#include <nvs.h>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <array>
#include <vector>
#include <cstdlib>

namespace {
int64_t now = 1000000;
esp_timer_create_args_t timer{};
unsigned timers_created = 0;
std::vector<std::array<uint8_t, 6>> peers;
const uint8_t slave_mac[6] = {2, 2, 3, 4, 5, 6};
const uint8_t offline_mac[6] = {4, 2, 3, 4, 5, 6};
unsigned heartbeat_count = 0;
uint8_t configured_discovery_pin = 16;
unsigned readonly_opens = 0;
bool simulate_windows = false, window_received = false;
bool reject_wake_window = false;
diagnostics::reset_cause fault_reason = diagnostics::UNKNOWN;
int window_phase_ms = 0;
void tick(int64_t at) {
  now = at;
  timer.callback(timer.arg);
}
} // namespace
namespace connected_lighting_drivers {
uint8_t discovery_pin() { return configured_discovery_pin; }
} // namespace connected_lighting_drivers
int64_t esp_timer_get_time() { return now; }
uint32_t esp_random() { return 100; }
global_config::global_config() : _master_node(true) {}
namespace matrix_service {
void wake() {}
} // namespace matrix_service
esp_err_t esp_timer_create(const esp_timer_create_args_t* args, esp_timer_handle_t* handle) {
  timer = *args;
  ++timers_created;
  *handle = &timer;
  return ESP_OK;
}
esp_err_t esp_timer_start_periodic(esp_timer_handle_t, uint64_t interval) {
  assert(interval == 20000);
  return ESP_OK;
}
esp_err_t esp_now_init() { return ESP_OK; }
esp_err_t esp_now_register_recv_cb(void (*)(const esp_now_recv_info_t*, const uint8_t*, int)) {
  return ESP_OK;
}
bool esp_now_is_peer_exist(const uint8_t* address) {
  for (const auto& peer : peers)
    if (!memcmp(peer.data(), address, 6))
      return true;
  return false;
}
esp_err_t esp_now_add_peer(const esp_now_peer_info_t* peer) {
  std::array<uint8_t, 6> address;
  memcpy(address.data(), peer->peer_addr, 6);
  peers.push_back(address);
  return ESP_OK;
}
esp_err_t esp_now_del_peer(const uint8_t*) { return ESP_OK; }
esp_err_t esp_now_set_wake_window(uint16_t) { return reject_wake_window ? ESP_FAIL : ESP_OK; }
esp_err_t esp_now_send(const uint8_t* destination, const uint8_t* bytes, size_t size) {
  assert(size >= sizeof(mesh_interop_frame_base::serialized_frame_t));
  const auto* frame = reinterpret_cast<const mesh_interop_frame_base::serialized_frame_t*>(bytes);
  if (frame->frame_type == uint8_t(mesh_interop_frame_type::HEARTBEAT)) {
    ++heartbeat_count;
    if (simulate_windows && !memcmp(destination, offline_mac, 6)) {
      const auto phase = (now / 1000 - window_phase_ms + 200) % 200;
      window_received |= phase < 40;
    }
  }
  return ESP_OK;
}
esp_err_t nvs_open(const char*, int mode, nvs_handle_t* handle) {
  if (mode == NVS_READONLY)
    ++readonly_opens;
  *handle = 1;
  return mode == NVS_READONLY ? ESP_ERR_NVS_NOT_FOUND : ESP_OK;
}
esp_err_t nvs_get_blob(nvs_handle_t, const char*, void*, size_t*) { return ESP_ERR_NVS_NOT_FOUND; }
esp_err_t nvs_set_blob(nvs_handle_t, const char*, const void*, size_t) { return ESP_OK; }
esp_err_t nvs_erase_key(nvs_handle_t, const char*) { return ESP_OK; }
esp_err_t nvs_commit(nvs_handle_t) { return ESP_OK; }
void nvs_close(nvs_handle_t) {}

int main(int argc, char** argv) {
  if (argc > 1)
    configured_discovery_pin = std::strtoul(argv[1], nullptr, 10);
  const bool pressed = argc > 2;
  fake_gpio_levels.fill(1);
  fake_gpio_levels[GPIO_NUM_16] = 0; // A relocated or disabled button must ignore GPIO16.
  if (configured_discovery_pin != UINT8_MAX)
    fake_gpio_levels[configured_discovery_pin] = pressed ? 0 : 1;
  auto& mesh = mesh_interop::instance();
  assert(readonly_opens == (pressed ? 0u : 1u));
  if (configured_discovery_pin == UINT8_MAX) {
    for (const auto& config : fake_gpio_configs)
      assert(!config.pin_bit_mask);
  } else {
    assert(fake_gpio_configs[configured_discovery_pin].pin_bit_mask ==
           (1ULL << configured_discovery_pin));
    assert(fake_gpio_configs[configured_discovery_pin].pull_up_en ==
           (configured_discovery_pin < 34));
  }
  assert(timers_created == 1 && mesh.is_discovery_mode());
  assert(mesh.register_slave_node(slave_mac) == ESP_OK);
  assert(mesh.finish_discovery() == ESP_OK);
  now += 20000000;
  assert(mesh.start_discovery() == ESP_OK);
  const auto discovery_start = now;
  tick(discovery_start + 40000000); // The old discovery deadline must not finish this cycle.
  assert(mesh.is_discovery_mode());
  tick(discovery_start + 60000000);
  assert(!mesh.is_discovery_mode());
  for (int i = 0; i < 100; ++i) {
    assert(mesh.start_discovery() == ESP_OK);
    assert(mesh.finish_discovery() == ESP_OK);
  }
  assert(timers_created == 1); // No per-discovery timer allocation.
  assert(mesh.start_discovery() == ESP_OK);
  assert(mesh.register_slave_node(slave_mac) == ESP_OK);
  assert(mesh.register_slave_node(offline_mac) == ESP_OK);
  assert(mesh.finish_discovery() == ESP_OK);
  simulate_windows = true;
  for (window_phase_ms = 0; window_phase_ms < 200; ++window_phase_ms) {
    window_received = false;
    heartbeat_count = 0;
    // Cover a complete repeated recovery burst at each possible receiver phase.
    const auto burst = now + 10000000;
    for (int64_t at = burst; at < burst + 1000000; at += 20000) {
      now = at;
      assert(mesh.sync_slave_node(slave_mac) == ESP_OK); // Healthy peer does not need a burst.
      tick(at);
    }
    assert(window_received);
    assert(heartbeat_count >= 50 && heartbeat_count < 60);
  }
  diagnostics::callbacks.fault = [](diagnostics::reset_cause reason) { fault_reason = reason; };
  reject_wake_window = true;
  assert(mesh.set_standby_radio(true) == ESP_FAIL);
  assert(mesh.set_standby_radio(true) == ESP_FAIL);
  assert(fault_reason == diagnostics::UNKNOWN);
  assert(mesh.set_standby_radio(true) == ESP_FAIL);
  assert(fault_reason == diagnostics::RADIO_FAILED);
  reject_wake_window = false;
  assert(mesh.set_standby_radio(true) == ESP_OK);
  std::puts("Mesh: discovery lifecycle without timer leaks and recovery bursts across all RX "
            "phases passed.");
}
