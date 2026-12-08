#pragma once

// Opt-in hardware checks, called only by the matrix worker. Heartbeats enter the
// real parser and handler locally; this does not test over-the-air reception.
#include "../connected_lighting_drivers/connected_lighting_drivers.hpp"
#include "../master_clock_manager/master_clock_manager.hpp"
#include "../mesh_interop/mesh_interop.hpp"
#include "../mesh_interop/mesh_interop_frame/mesh_interop_frame.hpp"
#include "matrix_wire.hpp"
#include "../node_power/node_power.hpp"
#include <array>
#include <atomic>
#include <cstdlib>
#include <esp_event.h>
#include <esp_log.h>
#include <esp_wifi.h>
#include <esp_pm.h>

namespace standby_hardware_test {
inline std::atomic<unsigned> wake_events{0};
inline std::atomic<uint32_t> slept_us{0};
esp_err_t sleep_exit(int64_t duration, void*);
inline constexpr uint8_t CONTROLLER_MAC[6] = {0x02, 0x4c, 0x55, 0x4d, 0x41, 0x01};
inline constexpr uint8_t OTHER_MAC[6] = {0x02, 0x4c, 0x55, 0x4d, 0x41, 0x02};

inline void check(bool passed, const char* message) {
  if (!passed) {
    ESP_LOGE("standby_test", "FAIL: %s", message);
    abort();
  }
  ESP_LOGI("standby_test", "PASS: %s", message);
}

inline void heartbeat(const uint8_t* source, uint64_t now) {
  using frame = mesh_interop_frame_base;
  std::array<uint8_t, sizeof(frame::serialized_frame_t) + 16> bytes{};
  frame::serialized_frame_t header{};
  header.magic = mesh_interop::MESH_INTEROP_FRAME_MAGIC;
  header.frame_type = static_cast<uint8_t>(mesh_interop_frame_type::HEARTBEAT);
  header.payload_size = 16;
  memcpy(bytes.data(), &header, sizeof(header));
  std::vector<uint8_t> payload;
  matrix::wire::put(payload, now, 8);
  matrix::wire::put(payload, 0x5354414e444259ULL, 8);
  memcpy(bytes.data() + sizeof(header), payload.data(), payload.size());
  auto* received = frame::parse(bytes.data(), bytes.size(), source);
  check(received != nullptr, "synthetic heartbeat parsed");
  received->received_at_us = now;
  // The return code covers queueing a reply, not delivery to a physical peer.
  check(received->handle() == ESP_OK, "heartbeat handler completed");
  delete received;
}

template <typename worker_type> void step(worker_type& worker, uint64_t now) {
  static unsigned phase = 0, cycles = 0, wake_start = 0;
  static uint32_t sleep_start = 0;
  static uint64_t since = 0;
  static bool checked_before_deadline = false;
  auto& mesh = mesh_interop::instance();
  auto& clock = master_clock_manager::instance();
  if (phase == 8)
    return;
  if (phase == 0) {
    check(!worker.master, "provisioned slave role");
    esp_pm_config_t pm_config{};
    check(esp_pm_get_configuration(&pm_config) == ESP_OK && pm_config.light_sleep_enable,
          "automatic CPU light sleep configured");
    esp_pm_sleep_cbs_register_config_t callbacks{};
    callbacks.exit_cb = sleep_exit;
    ESP_ERROR_CHECK(esp_pm_light_sleep_register_cbs(&callbacks));
    wifi_ps_type_t power_save;
    check(esp_wifi_get_ps(&power_save) == ESP_OK && power_save != WIFI_PS_NONE,
          "Wi-Fi modem power saving enabled");
    ESP_LOGI("standby_test", "Wi-Fi PS=%d; disconnected PM=%d; CPU PM=%d", int(power_save),
             int(WIFI_STA_DISCONNECTED_PM_ENABLED),
#ifdef CONFIG_PM_ENABLE
             1
#else
             0
#endif
    );
    ESP_ERROR_CHECK(esp_event_handler_register(
        WIFI_EVENT, WIFI_EVENT_CONNECTIONLESS_MODULE_WAKE_INTERVAL_START,
        [](void*, esp_event_base_t, int32_t, void*) { ++wake_events; }, nullptr));
    if (!mesh.is_discovery_mode())
      ESP_ERROR_CHECK(mesh.start_discovery());
    since = now;
    phase = 1;
  } else if (phase == 1 && now - since >= 6000000) {
    check(worker.discovering && !worker.standby, "unpaired discovery stays awake beyond timeout");
    ESP_ERROR_CHECK(mesh.subscribe_to_master_node(CONTROLLER_MAC));
    since = now;
    phase = 2;
  } else if (phase == 2) {
    if (!checked_before_deadline && now - since >= 4800000) {
      check(!worker.standby, "paired slave stays active before five-second deadline");
      checked_before_deadline = true;
    }
    if (worker.standby) {
      check(checked_before_deadline && now - since >= 5000000 && now - since < 5200000,
            "paired slave enters standby at five seconds");
      check(!worker.local && !worker.pending_player && !worker.preview_player && !worker.revision &&
                !worker.identify_driver,
            "standby discards playback and identification");
      // Check the actual driver APIs as well as the worker's logical state.
      ESP_ERROR_CHECK(mesh.set_standby_radio(true));
      wake_start = wake_events.load();
      sleep_start = slept_us.load();
      since = now;
      phase = 3;
    } else if (now - since >= 5500000) {
      check(false, "standby deadline missed");
    }
  } else if (phase == 3 && now - since >= 1200000) {
    const unsigned count = wake_events.load() - wake_start;
    ESP_LOGI("standby_test", "Standby wake interval events in 1.2 seconds: %u", count);
    check(count >= 4 && count <= 8, "radio emits wake events at roughly 200 ms intervals");
    const uint32_t sleeping = slept_us.load() - sleep_start;
    ESP_LOGI("standby_test", "CPU light sleep in standby sample: %lu us", (unsigned long)sleeping);
    if (sleeping < 300000)
      esp_pm_dump_locks(stdout);
    check(sleeping >= 300000 && node_power::standby_allowed(),
          "CPU actually sleeps while standby radio windows continue");
    if (++cycles == 3) {
      ESP_ERROR_CHECK(mesh.start_discovery());
      since = now;
      phase = 6;
      return;
    }
    const auto previous_sync = clock.last_sync_at();
    heartbeat(OTHER_MAC, now);
    check(clock.last_sync_at() == previous_sync, "foreign controller heartbeat ignored");
    heartbeat(CONTROLLER_MAC, now);
    check(clock.last_sync_at() == int64_t(now), "configured controller heartbeat accepted");
    since = now;
    phase = 4;
  } else if (phase == 4) {
    check(!worker.standby && !worker.local && !worker.revision,
          "heartbeat wakes slave while awaiting fresh playback");
    check(!node_power::standby_allowed(), "active playback inhibits CPU sleep");
    ESP_ERROR_CHECK(mesh.set_standby_radio(false));
    checked_before_deadline = false;
    phase = 2;
  } else if (phase == 6) {
    check(worker.discovering && !worker.standby, "discovery wakes a standby slave");
    phase = 7;
  } else if (phase == 7 && now - since >= 6000000) {
    check(worker.discovering && !worker.standby,
          "discovery remains awake after previous sync expires");
    ESP_LOGI("standby_test",
             "ALL CHECKS PASSED: 3 standby cycles, 2 heartbeat recoveries, discovery wake");
    phase = 8;
  }
}
} // namespace standby_hardware_test
