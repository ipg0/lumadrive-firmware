#pragma once

#include "hooks.hpp"
#include <array>
#include <limits>

#ifndef LUMADRIVE_DIAGNOSTIC_EVENTS
#define LUMADRIVE_DIAGNOSTIC_EVENTS 128
#endif
#ifndef LUMADRIVE_MAINTENANCE_ENABLED
#define LUMADRIVE_MAINTENANCE_ENABLED 1
#endif
#ifndef LUMADRIVE_MAINTENANCE_UPTIME_MS
#define LUMADRIVE_MAINTENANCE_UPTIME_MS 86400000ULL
#endif
#ifndef LUMADRIVE_MAINTENANCE_STANDBY_MS
#define LUMADRIVE_MAINTENANCE_STANDBY_MS 36000000ULL
#endif
namespace diagnostics {
constexpr size_t EVENT_CAPACITY = LUMADRIVE_DIAGNOSTIC_EVENTS;
static_assert(EVENT_CAPACITY >= 64 && EVENT_CAPACITY <= 256);
static_assert((EVENT_CAPACITY & (EVENT_CAPACITY - 1)) == 0, "Use 64, 128 or 256 journal entries");
struct event {
  uint64_t uptime_ms;
  uint32_t sequence;
  uint32_t arg0, arg1;
  uint16_t id;
  uint8_t subsystem, severity;
};
static_assert(sizeof(event) == 24);
struct task_status {
  uint64_t progress_ms = 0, deadline_ms = 0, count = 0;
  uint32_t stack_bytes = 0;
  bool stack_valid = false;
  uint64_t stack_sample_ms = 0;
  void* handle = nullptr;
  task_mode mode = ABSENT;
  bool recovery_pending = false;
};
struct driver_status {
  uint64_t started = 0, completed = 0, timeouts = 0, recovered = 0, failed = 0;
  uint64_t errors = 0;
  uint64_t last_ms = 0;
  uint32_t error = 0;
  bool present = false, in_flight = false;
};
struct state {
  struct peer_data {
    uint8_t mac[6]{};
    bool used = false;
    uint8_t valid = 0;
    uint64_t heartbeats = 0, heartbeat_ms = 0, acks = 0, ack_ms = 0;
    uint64_t boot_id = 0, session = 0, recoveries = 0;
    uint32_t playback = 0, transfer = 0, error = 0;
  };
  std::array<peer_data, 16> peers{};
  uint64_t boot_id = 0, values[MAX_METRIC]{};
  uint64_t valid = 0, changed_ms = 0, standby_since_ms = 0;
  uint64_t active_ms = 0, standby_ms = 0;
  uint64_t dropped_events = 0;
  uint32_t next_sequence = 0, event_count = 0;
  uint16_t operation_mask = 0;
  reset_cause requested_fault = UNKNOWN;
  uint16_t operation_refs[OPERATION_COUNT]{};
  power_state power = POWER_UNKNOWN;
  bool outputs_off = false, restart_committed = false, master = false;
  std::array<task_status, TASK_COUNT> tasks{};
  std::array<driver_status, 6> drivers{};
  std::array<event, EVENT_CAPACITY> events{};
  struct aggregation {
    uint64_t first_ms = 0, last_ms = 0, count = 0;
    uint32_t arg0 = 0, arg1 = 0;
    uint16_t id = 0;
  };
  std::array<aggregation, 8> errors{};
  uint8_t next_error = 0;
  uint8_t critical_heap_samples = 0;

  void count(metric id, uint64_t value, bool assign) {
    if (!id || id >= MAX_METRIC)
      return;
    auto& out = values[id];
    if (assign && (id == MATRIX_MAX_ITERATION_US || id == RX_HIGH_WATER ||
                   id == PRIORITY_HIGH_WATER || id == COMMAND_HIGH_WATER || id == GPIO_HIGH_WATER))
      value = value > out ? value : out;
    out = assign ? value : value > UINT64_MAX - out ? UINT64_MAX : out + value;
    valid |= uint64_t(1) << id;
  }
  void record(uint64_t now, event_id id, uint32_t a, uint32_t b) {
    // Keep both arguments intact. Aggregates expose first/last time and count separately.
    if (id >= HEARTBEAT_REJECTED && id != RESTART_REQUESTED) {
      for (auto& e : errors) {
        if (e.id == id && e.arg0 == a && e.arg1 == b && now >= e.last_ms &&
            now - e.last_ms < 60000) {
          e.last_ms = now;
          if (e.count != UINT64_MAX)
            ++e.count;
          return;
        }
      }
      errors[next_error++ % errors.size()] = {now, now, 1, a, b, uint16_t(id)};
    }
    if (event_count == EVENT_CAPACITY)
      ++dropped_events;
    else
      ++event_count;
    const uint32_t seq = next_sequence++;
    events[(seq - 1) % EVENT_CAPACITY] = {
        now, seq, a, b, uint16_t(id), 0, uint8_t(id >= RMT_TIMEOUT ? 2 : 1)};
  }
  void set_power(uint64_t now, power_state next, bool off) {
    outputs_off = off;
    if (power == next)
      return;
    if (now >= changed_ms) {
      if (power == ACTIVE)
        active_ms += now - changed_ms;
      if (power == STANDBY)
        standby_ms += now - changed_ms;
    }
    if (next == STANDBY) {
      standby_since_ms = now;
      count(STANDBY_COUNT, 1, false);
      record(now, STANDBY_ENTER, 0, 0);
    } else if (power == STANDBY) {
      count(WAKE_COUNT, 1, false);
      record(now, STANDBY_EXIT, 0, 0);
    }
    changed_ms = now;
    power = next;
  }
  bool maintenance_ready(uint64_t now, uint32_t jitter_ms) const {
    return LUMADRIVE_MAINTENANCE_ENABLED && !master && power == STANDBY && outputs_off &&
           !operation_mask && !restart_committed &&
           now >= LUMADRIVE_MAINTENANCE_UPTIME_MS + jitter_ms && now >= standby_since_ms &&
           now - standby_since_ms >= LUMADRIVE_MAINTENANCE_STANDBY_MS + jitter_ms;
  }
  void progress(task_id id, task_mode mode, uint32_t timeout, bool completed, uint64_t now) {
    auto& task = tasks[id];
    task.mode = mode;
    task.deadline_ms = timeout ? now + timeout : 0;
    if (completed) {
      task.progress_ms = now;
      ++task.count;
      task.recovery_pending = false;
    }
  }
  reset_cause check_progress(uint64_t now) {
    auto fault = requested_fault;
    for (uint32_t i = 0; i < TASK_COUNT; ++i) {
      auto& t = tasks[i];
      if (!t.deadline_ms || now <= t.deadline_ms)
        continue;
      if (!t.recovery_pending) {
        t.recovery_pending = true;
        t.mode = RECOVERING;
        t.deadline_ms = now + 5000;
        record(now, TASK_STALLED, i, 0);
        count(RECOVERY_ATTEMPTS, 1, false);
      } else
        fault = i == MATRIX ? MATRIX_STALLED : i == MESH_RX ? MESH_RX_STALLED : RMT_FAILED;
    }
    return fault;
  }
  uint32_t health_flags(uint64_t now) const {
    uint32_t flags = 0;
    if (values[SAFE_MODE])
      flags |= HEALTH_SAFE_OUTPUTS;
    for (const auto& t : tasks)
      if (t.mode == RECOVERING || (t.deadline_ms && now > t.deadline_ms))
        flags |= HEALTH_RECOVERY;
    if ((valid & (uint64_t(1) << HEAP_FREE)) && values[HEAP_FREE] < 4096)
      flags |= HEALTH_LOW_HEAP;
    if ((valid & (uint64_t(1) << RADIO_STATE)) && values[RADIO_STATE] == 3)
      flags |= HEALTH_RADIO_ERROR;
    if (tasks[MATRIX].mode == ABSENT || tasks[MESH_RX].mode == ABSENT)
      flags |= HEALTH_UNKNOWN;
    return flags;
  }
  void sample_heap(uint64_t free, uint64_t minimum, uint64_t largest) {
    count(HEAP_FREE, free, true);
    count(HEAP_MIN, minimum, true);
    count(HEAP_LARGEST_INTERNAL, largest, true);
    if (!(valid & (uint64_t(1) << HEAP_MIN_LARGEST_INTERNAL)) ||
        largest < values[HEAP_MIN_LARGEST_INTERNAL])
      count(HEAP_MIN_LARGEST_INTERNAL, largest, true);
    if (free >= 4096)
      critical_heap_samples = 0;
    else if (critical_heap_samples < 3 && ++critical_heap_samples == 3)
      requested_fault = CRITICAL_HEAP;
  }
};
// Stable little-endian record envelopes shared by RTC and incident storage.
uint32_t crc32(const uint8_t* bytes, size_t size);
void write_u32(uint8_t* out, uint32_t value);
void write_u64(uint8_t* out, uint64_t value);
uint32_t read_u32(const uint8_t* in);
uint64_t read_u64(const uint8_t* in);
bool sequence_after(uint32_t a, uint32_t b);
} // namespace diagnostics
