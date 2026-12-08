#pragma once

#include <cstddef>
#include <cstdint>

// Optional, allocation-free instrumentation. Installed once before networking starts.
// Host adapters and builds without diagnostics keep the null sink.
namespace diagnostics {
enum metric : uint16_t {
  HEAP_FREE = 1,
  HEAP_MIN,
  HEAP_LARGEST_INTERNAL,
  HEAP_MIN_LARGEST_INTERNAL,
  ALLOCATION_FAILURES,
  ALLOCATION_SIZE,
  ALLOCATION_CAPS,
  RX_PACKETS,
  TX_PACKETS,
  TX_API_FAILURES,
  TX_DELIVERY_FAILURES,
  RX_DROPS,
  RX_HIGH_WATER,
  HEARTBEATS,
  HEARTBEAT_REPLIES,
  HEARTBEAT_REJECTS,
  LAST_RX_MS,
  LAST_SYNC_MS,
  LAST_HEARTBEAT_MS,
  SYNC_REJECT_REASON,
  MASTER_SESSION,
  SESSION_CHANGES,
  WIFI_CHANNEL,
  RADIO_STATE,
  RADIO_RECONNECTS,
  RADIO_REINITS,
  MATRIX_ITERATIONS,
  MATRIX_MAX_ITERATION_US,
  MATRIX_STAGE,
  MESH_RX_PROGRESS,
  DEFINITIONS_REJECTED,
  SNAPSHOTS_REJECTED,
  PRIORITY_HIGH_WATER,
  COMMAND_HIGH_WATER,
  GPIO_HIGH_WATER,
  TRANSFER_STAGE,
  TRANSFER_ERROR,
  COMMAND_SEQUENCE,
  GPIO_SEQUENCE,
  WAKE_COUNT,
  STANDBY_COUNT,
  ACTIVE_TIME_MS,
  STANDBY_TIME_MS,
  STANDBY_DURATION_MS,
  WAKEUP_CAUSE,
  PERSISTENT_STATUS,
  PERSISTENT_ATTEMPTS,
  RECOVERY_ATTEMPTS,
  SAFE_MODE,
  // Ages are encoded on the wire, while LAST_* fields in RAM contain local times.
  RSSI_DBM,
  HEAP_SAMPLE_AGE_MS,
  DIAGNOSTIC_QUEUE_DROPS,
  HEALTH_FLAGS,
  MAX_METRIC = 64
};
enum event_id : uint16_t {
  BOOT = 1,
  STANDBY_ENTER,
  STANDBY_EXIT,
  MASTER_LOST,
  MASTER_FOUND,
  SESSION_CHANGED,
  HEARTBEAT_REJECTED,
  RMT_TIMEOUT,
  RMT_RECOVERY_FAILED,
  ALLOCATION_FAILED,
  DEFINITIONS_INVALID,
  SNAPSHOT_INVALID,
  QUEUE_OVERFLOW,
  TASK_STALLED,
  RADIO_REINIT,
  OTA_STARTED,
  OTA_COMPLETED,
  OTA_FAILED,
  RESTART_REQUESTED,
  RECOVERY_SUCCEEDED,
  RECOVERY_FAILED,
  DIAGNOSTICS_DROPPED,
  RMT_TRANSMIT_ERROR
};
enum task_id : uint8_t { MATRIX, MESH_RX, RMT, TASK_COUNT };
enum task_mode : uint8_t { ABSENT, RUNNING, WAITING, RECOVERING };
enum reset_cause : uint8_t {
  UNKNOWN,
  MANUAL,
  MAINTENANCE,
  OTA_COMPLETE,
  MATRIX_STALLED,
  MESH_RX_STALLED,
  RMT_FAILED,
  RADIO_FAILED,
  CRITICAL_HEAP,
  CONFIG_CHANGED
};
enum power_state : uint8_t { POWER_UNKNOWN, ACTIVE, STANDBY, TRANSITIONING };
enum health_flag : uint32_t {
  HEALTH_SAFE_OUTPUTS = 1,
  HEALTH_RECOVERY = 2,
  HEALTH_LOW_HEAP = 4,
  HEALTH_RADIO_ERROR = 8,
  HEALTH_UNKNOWN = 0x80000000U
};
enum peer_field : uint8_t {
  PEER_HEARTBEAT,
  PEER_ACK,
  PEER_PLAYBACK,
  PEER_TRANSFER,
  PEER_BOOT,
  PEER_SESSION,
  PEER_RECOVERY
};
enum operation : uint8_t {
  OTA,
  DISCOVERY,
  CONFIGURATION,
  TRANSFER,
  DIAGNOSTIC_STORAGE,
  OPERATION_COUNT
};
struct sink {
  void (*count)(metric, uint64_t, bool);
  void (*event)(event_id, uint32_t, uint32_t);
  void (*task)(task_id, task_mode, uint32_t, bool);
  void (*driver)(uint8_t, uint8_t, uint32_t);
  bool (*operation_gate)(operation, bool);
  void (*power)(power_state, bool);
  void (*pulse)();
  bool (*recovery)(task_id);
  bool (*safe)();
  void (*fault)(reset_cause);
  void (*peer)(const uint8_t*, peer_field, uint64_t);
};
inline sink callbacks{};
inline void add(metric id, uint64_t value = 1) {
  if (callbacks.count)
    callbacks.count(id, value, false);
}
inline void set(metric id, uint64_t value) {
  if (callbacks.count)
    callbacks.count(id, value, true);
}
inline void record(event_id id, uint32_t a = 0, uint32_t b = 0) {
  if (callbacks.event)
    callbacks.event(id, a, b);
}
inline void progress(task_id id, task_mode mode, uint32_t timeout_ms, bool completed = false) {
  if (callbacks.task)
    callbacks.task(id, mode, timeout_ms, completed);
}
// driver op: 0=registered, 1=enqueued, 2=completed, 3=error, 4=recovered, 5=recovery failed,
// 6=attempt.
inline void driver(uint8_t id, uint8_t op, uint32_t error = 0) {
  if (callbacks.driver)
    callbacks.driver(id, op, error);
}
inline bool operation_gate(operation id, bool enter) {
  return !callbacks.operation_gate || callbacks.operation_gate(id, enter);
}
inline void power(power_state state, bool outputs_off = false) {
  if (callbacks.power)
    callbacks.power(state, outputs_off);
}
inline void pulse() {
  if (callbacks.pulse)
    callbacks.pulse();
}
inline bool recovery_requested(task_id id) { return callbacks.recovery && callbacks.recovery(id); }
inline bool outputs_suppressed() { return callbacks.safe && callbacks.safe(); }
inline void fault(reset_cause reason) {
  if (callbacks.fault)
    callbacks.fault(reason);
}
inline void peer(const uint8_t* mac, peer_field field, uint64_t value = 0) {
  if (callbacks.peer)
    callbacks.peer(mac, field, value);
}
struct operation_lease {
  operation id;
  explicit operation_lease(operation id) : id(id) {}
  ~operation_lease() { operation_gate(id, false); }
};
} // namespace diagnostics
