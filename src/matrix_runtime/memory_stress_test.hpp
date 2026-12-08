#pragma once

// This test runs only in the opt-in memory_test environment. It does not write
// NVS or replace the active runtime. The caller runs it after radio startup.
#ifdef MATRIX_MEMORY_STRESS_TEST
#include "matrix_core.hpp"
#include "signal_buffer.hpp"
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <cstdlib>
#include <cstring>
#include <algorithm>

namespace matrix {
inline void memory_test_report(const char* stage) {
  ESP_LOGI("memory_test", "%s: free=%u largest=%u minimum_free=%u", stage,
           unsigned(heap_caps_get_free_size(MALLOC_CAP_8BIT)),
           unsigned(heap_caps_get_largest_free_block(MALLOC_CAP_8BIT)),
           unsigned(heap_caps_get_minimum_free_size(MALLOC_CAP_8BIT)));
}

// Test the installed topology at the requested expansion target. Single-pixel
// mappings remain single-pixel outputs; the existing strips share the rest.
// No hardware configuration, active service state, or persisted record changes.
inline bool capacity_layout(runtime_config& config, const uint8_t* node_mac) {
  size_t singles[2]{}, strips[2]{};
  for (const auto& mapping : config.layout) {
    const auto group = memcmp(mapping.node_mac, node_mac, 6) ? 1 : 0;
    const auto count = std::max(mapping.from, mapping.to) - std::min(mapping.from, mapping.to);
    if (count == 1)
      ++singles[group];
    else
      ++strips[group];
  }
  const size_t targets[2] = {800, 3700};
  size_t remaining[2]{}, remaining_strips[2] = {strips[0], strips[1]};
  for (size_t group = 0; group < 2; ++group) {
    if (!strips[group] || singles[group] >= targets[group])
      return false;
    remaining[group] = targets[group] - singles[group];
  }
  uint32_t offset = 0;
  for (auto& mapping : config.layout) {
    const auto group = memcmp(mapping.node_mac, node_mac, 6) ? 1 : 0;
    const bool reversed = mapping.from > mapping.to;
    size_t count = std::max(mapping.from, mapping.to) - std::min(mapping.from, mapping.to);
    if (count != 1) {
      count = remaining[group] / remaining_strips[group]--;
      remaining[group] -= count;
    }
    mapping.from = reversed ? offset + count : offset;
    mapping.to = reversed ? offset : offset + count;
    offset += count;
  }
  return offset == 4500 && config.reencode();
}

inline bool run_memory_stress_test(const runtime_config* active, const uint8_t* node_mac,
                                   driver_resolver resolver,
                                   bool (*decode_config)(const uint8_t*, size_t, runtime_config&)) {
  memory_test_report("baseline");
  if (!active || active->encoded().empty()) {
    ESP_LOGE("memory_test", "FAIL: no active encoded configuration to test");
    return false;
  }

  // Keep histories for two full revisions while staging the largest allowed
  // encoded record, as can happen during a configuration transition.
  signal_buffer history;
  for (uint64_t revision = 1; revision <= 2; ++revision) {
    for (uint32_t id = 1; id <= 32; ++id) {
      if (!history.update(revision, id, 1, 0.5f)) {
        ESP_LOGE("memory_test", "FAIL: signal history allocation, revision=%u id=%u",
                 unsigned(revision), unsigned(id));
        return false;
      }
    }
  }
  memory_test_report("64 signal histories");
  auto record = std::unique_ptr<uint8_t, decltype(&std::free)>(
      static_cast<uint8_t*>(std::malloc(MAX_BYTES + 24)), &std::free);
  if (!record) {
    ESP_LOGE("memory_test", "FAIL: maximum-sized saved record allocation");
    return false;
  }
  memory_test_report("saved record staged");
  auto decoded = make_heap_object<runtime_config>();
  bool restore_ok = false;
  if (!decoded) {
    ESP_LOGE("memory_test", "FAIL: decoded matrix allocation");
    memory_test_report("matrix allocation failed");
  } else {
    const auto& bytes = active->encoded();
    memcpy(record.get(), bytes.data(), bytes.size());
    restore_ok = decode_config(record.get(), bytes.size(), *decoded) && decoded->reencode();
    if (!restore_ok)
      ESP_LOGE("memory_test", "FAIL: matrix protobuf decode");
    else
      memory_test_report("matrix decoded");
  }
  record.reset();

  if (!restore_ok)
    return false;
#ifdef MATRIX_CAPACITY_STRESS_TEST
  if (!capacity_layout(*decoded, node_mac)) {
    ESP_LOGE("memory_test", "FAIL: 4500/800 capacity configuration");
    return false;
  }
#endif

  // The actual active configuration remains live. Prepare replacement players
  // independently, without touching the service's pending or active players.
  auto ledger = make_heap_object<player>();
  auto local = make_heap_object<player>(resolver);
  if (!ledger || !local || !ledger->prepare(*decoded, nullptr, 1, 2) ||
      !local->prepare(*decoded, node_mac, 1, 2)) {
    ESP_LOGE("memory_test", "FAIL: replacement player preparation");
    memory_test_report("replacement failed");
    return false;
  }
#ifdef MATRIX_CAPACITY_STRESS_TEST
  memory_test_report("4500 global / 800 local replacement prepared");
  for (const auto& entry : decoded->entries) {
    animation_command command{};
    command.master_session = 1;
    command.revision = 2;
    command.entry_id = entry.id;
    command.effective_at_us = 1;
    if (!local->enqueue(command)) {
      ESP_LOGE("memory_test", "FAIL: capacity animation command");
      return false;
    }
  }
  const auto started = esp_timer_get_time();
  for (uint64_t frame = 0; frame < 20; ++frame) {
    if (local->tick(1000000 + frame * 30000) != ESP_OK) {
      ESP_LOGE("memory_test", "FAIL: capacity rendering");
      return false;
    }
  }
  ESP_LOGI("memory_test", "PASS: 4500 global / 800 local; 20 frames in %llu us",
           static_cast<unsigned long long>(esp_timer_get_time() - started));
  memory_test_report("capacity rendered");
#else
  memory_test_report("replacement prepared");
  ESP_LOGI("memory_test", "PASS: saved-record allocation and current-configuration replacement");
#endif
  return true;
}
} // namespace matrix
#endif
