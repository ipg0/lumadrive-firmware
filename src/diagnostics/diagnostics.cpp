#include "diagnostics.hpp"
#include "core.hpp"
#include "retained.hpp"
#include "mesh.pb.h"
#include "../global_config/global_config.hpp"
#include "../mesh_interop/mesh_interop.hpp"
#include <algorithm>
#include <cstring>
#include <esp_app_desc.h>
#include <esp_attr.h>
#include <esp_heap_caps.h>
#include <esp_partition.h>
#include <esp_random.h>
#include <esp_sleep.h>
#include <esp_system.h>
#include <esp_task_wdt.h>
#include <esp_timer.h>
#include <esp_wifi.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <nvs.h>
#include <nvs_flash.h>
#include <pb_decode.h>
#include <pb_encode.h>
#include <cstdio>
#include <cstdlib>
#include <driver/uart.h>

namespace diagnostics {
namespace {
state live;
portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
struct guard {
  guard() { portENTER_CRITICAL_SAFE(&mux); }
  ~guard() { portEXIT_CRITICAL_SAFE(&mux); }
};
RTC_NOINIT_ATTR retained_slot retained[2];
mesh_interop_DiagnosticPrevious previous{};
mesh_interop_DiagnosticPrevious pending_context{};
bool previous_valid = false;
uint32_t rtc_count = 1, restart_streak = 0, generation = 0;
uint32_t jitter_ms = 60000;
uint64_t last_checkpoint = 0;
write_budget budget;
uint32_t pending_incident = UNKNOWN; // low byte app reason; high word authoritative ESP reason.
uint64_t incident_boot = 0;
uint64_t incident_id = 0;
constexpr size_t RETAINED_METADATA_BYTES = 132;
static_assert(mesh_interop_DiagnosticPrevious_size + RETAINED_METADATA_BYTES <=
              RETAINED_SLOT_BYTES - 20);
uint32_t persistent_status = 1; // 0 ready, 1 partition absent, 2 error, 3 rate limited.
uint32_t incident_sequence = 0;
bool have_incident_sequence = false;
uint64_t last_budget_refill_ms = 0;
bool checkpoint_busy = false, storage_available = false;
bool checkpoint_dirty = false;
bool transport_ready = false;
bool initialized = false;
bool contact_known = false, contact_alive = false;
nvs_handle_t incident_nvs = 0;
esp_task_wdt_user_handle_t supervisor_watchdog = nullptr;
TaskHandle_t supervisor_handle = nullptr;
uint64_t now_ms() { return uint64_t(esp_timer_get_time()) / 1000; }
void count(metric id, uint64_t value, bool assign) {
  guard lock;
  live.count(id, value, assign);
}
bool fault_reset(esp_reset_reason_t reason) {
  return reason == ESP_RST_PANIC || reason == ESP_RST_INT_WDT || reason == ESP_RST_TASK_WDT ||
         reason == ESP_RST_WDT;
}
void event_hook(event_id id, uint32_t a, uint32_t b) {
  const auto now = now_ms();
  guard lock;
  live.record(now, id, a, b);
}
void task_hook(task_id id, task_mode mode, uint32_t timeout, bool completed) {
  if (id >= TASK_COUNT)
    return;
  const auto now = now_ms();
  guard lock;
  auto& t = live.tasks[id];
  if (!completed && mode == RUNNING && t.mode == RUNNING)
    return;
  if (completed) {
    t.handle = xTaskGetCurrentTaskHandle();
    if (t.recovery_pending)
      live.record(now, RECOVERY_SUCCEEDED, id, 0);
  }
  live.progress(id, mode, timeout, completed, now);
}
bool gate_hook(operation id, bool enter) {
  if (id >= OPERATION_COUNT)
    return false;
  guard lock;
  if (enter && live.restart_committed)
    return false;
  if (enter && id == DIAGNOSTIC_STORAGE && live.operation_mask)
    return false;
  if (enter && id == OTA && (live.operation_mask & (1U << DIAGNOSTIC_STORAGE)))
    return false;
  const auto mask = uint16_t(1U << id);
  auto& refs = live.operation_refs[id];
  if (enter) {
    if (refs == UINT16_MAX)
      return false;
    ++refs;
  } else if (refs)
    --refs;
  if (refs)
    live.operation_mask |= mask;
  else
    live.operation_mask &= ~mask;
  return true;
}
void power_hook(power_state power, bool off) {
  const auto now = now_ms();
  bool notify;
  {
    guard lock;
    notify = live.power != power && power != STANDBY;
    if (live.power != power)
      checkpoint_dirty = true;
    live.set_power(now, power, off);
  }
  if (notify && supervisor_handle)
    xTaskNotifyGive(supervisor_handle);
}
bool recovery_hook(task_id id) {
  guard lock;
  if (id >= TASK_COUNT || !live.tasks[id].recovery_pending)
    return false;
  live.tasks[id].recovery_pending = false;
  live.record(now_ms(), RECOVERY_SUCCEEDED, id, 0);
  return true;
}
void fault_hook(reset_cause reason) {
  {
    guard lock;
    live.requested_fault = reason;
  }
  if (supervisor_handle)
    xTaskNotifyGive(supervisor_handle);
}
void peer_hook(const uint8_t* mac, peer_field field, uint64_t value) {
  if (!live.master || field > PEER_RECOVERY)
    return;
  const auto now = now_ms();
  guard lock;
  state::peer_data* found = nullptr;
  state::peer_data* empty = nullptr;
  for (auto& p : live.peers) {
    if (p.used && !memcmp(p.mac, mac, 6)) {
      found = &p;
      break;
    }
    if (!p.used)
      empty = &p;
  }
  if (!found) {
    if (!empty) {
      ++live.dropped_events;
      return;
    }
    found = empty;
    found->used = true;
    memcpy(found->mac, mac, 6);
  }
  auto& p = *found;
  p.valid |= uint8_t(1U << field);
  switch (field) {
  case PEER_HEARTBEAT:
    if (p.heartbeats != UINT64_MAX)
      ++p.heartbeats;
    p.heartbeat_ms = now;
    break;
  case PEER_ACK:
    if (p.acks != UINT64_MAX)
      ++p.acks;
    p.ack_ms = now;
    break;
  case PEER_PLAYBACK:
    p.playback = value;
    break;
  case PEER_TRANSFER:
    p.transfer = uint32_t(value);
    p.error = uint32_t(value >> 32);
    break;
  case PEER_BOOT:
    p.boot_id = value;
    break;
  case PEER_SESSION:
    p.session = value;
    break;
  case PEER_RECOVERY:
    if (p.recoveries != UINT64_MAX)
      ++p.recoveries;
    break;
  }
}
void driver_hook(uint8_t id, uint8_t op, uint32_t error) {
  if (id >= live.drivers.size())
    return;
  const auto now = now_ms();
  guard lock;
  auto& d = live.drivers[id];
  d.present = true;
  d.last_ms = now;
  if (op == 6)
    d.in_flight = true;
  if (op == 1) {
    ++d.started;
    d.in_flight = true;
  }
  if (op == 2) {
    ++d.completed;
    d.in_flight = false;
  }
  if (op == 3) {
    ++d.errors;
    if (error == ESP_ERR_TIMEOUT)
      ++d.timeouts;
    d.error = error;
    live.record(now, error == ESP_ERR_TIMEOUT ? RMT_TIMEOUT : RMT_TRANSMIT_ERROR, id, error);
  }
  if (op == 4) {
    ++d.recovered;
    d.in_flight = false;
  }
  if (op == 5) {
    ++d.failed;
    d.error = error;
    live.record(now, RMT_RECOVERY_FAILED, id, error);
  }
}
void alloc_failed(size_t size, uint32_t caps, const char*) {
  guard lock;
  live.count(ALLOCATION_FAILURES, 1, false);
  live.count(ALLOCATION_SIZE, size, true);
  live.count(ALLOCATION_CAPS, caps, true);
  live.record(now_ms(), ALLOCATION_FAILED, uint32_t(size), caps);
}
void sample_resources(bool confirm_heap = false) {
  const auto free = esp_get_free_heap_size(), minimum = esp_get_minimum_free_heap_size();
  const auto largest = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  {
    guard lock;
    if (confirm_heap)
      live.sample_heap(free, minimum, largest);
    else {
      live.count(HEAP_FREE, free, true);
      live.count(HEAP_MIN, minimum, true);
      live.count(HEAP_LARGEST_INTERNAL, largest, true);
      if (!(live.valid & (uint64_t(1) << HEAP_MIN_LARGEST_INTERNAL)) ||
          largest < live.values[HEAP_MIN_LARGEST_INTERNAL])
        live.count(HEAP_MIN_LARGEST_INTERNAL, largest, true);
      if (free >= 4096)
        live.critical_heap_samples = 0;
    }
    live.count(HEAP_SAMPLE_AGE_MS, now_ms(), true);
  }
  for (uint32_t i = 0; i < TASK_COUNT; ++i) {
    TaskHandle_t handle;
    {
      guard lock;
      handle = static_cast<TaskHandle_t>(live.tasks[i].handle);
    }
    if (handle) {
      const auto bytes = uxTaskGetStackHighWaterMark(handle);
      guard lock;
      live.tasks[i].stack_bytes = bytes;
      live.tasks[i].stack_valid = true;
    }
  }
}
template <typename T>
bool encode(const pb_msgdesc_t* fields, const T& value, uint8_t* out, size_t capacity,
            size_t& size) {
  auto stream = pb_ostream_from_buffer(out, capacity);
  const bool ok = pb_encode(&stream, fields, &value);
  size = ok ? stream.bytes_written : 0;
  return ok;
}
template <typename T>
bool decode(const pb_msgdesc_t* fields, T& value, const uint8_t* in, size_t size) {
  auto stream = pb_istream_from_buffer(in, size);
  return pb_decode(&stream, fields, &value);
}
mesh_interop_DiagnosticEvent wire_event(const event& e) {
  return {e.uptime_ms, e.sequence, e.id, e.subsystem, e.severity, e.arg0, e.arg1};
}
// Do not hold the spinlock during protobuf encoding, heap inspection or I/O.
void fill_snapshot(mesh_interop_DiagnosticSnapshot& out, bool summary) {
  out = mesh_interop_DiagnosticSnapshot_init_zero;
  const auto now = now_ms();
  out.schema_version = 1;
  out.uptime_ms = now;
  const auto* app = esp_app_get_description();
  strlcpy(out.firmware_version, app->version, sizeof(out.firmware_version));
  // app_elf_sha256 is binary, use printable hexadecimal.
  for (size_t i = 0; i < 8; ++i)
    snprintf(out.build_id + i * 2, 3, "%02x", app->app_elf_sha256[i]);
  out.reset_reason = esp_reset_reason();
  {
    guard lock;
    out.boot_id = live.boot_id;
    out.master = live.master;
    out.power_state = live.power;
    out.dropped_events = live.dropped_events;
    out.next_event_sequence = live.next_sequence;
    out.first_event_sequence = live.next_sequence - live.event_count;
    for (uint16_t i = 1; i < MAX_METRIC; ++i) {
      if (i == HEALTH_FLAGS || !(live.valid & (uint64_t(1) << i)))
        continue;
      if (summary && i != HEAP_FREE && i != HEAP_MIN && i != HEAP_LARGEST_INTERNAL &&
          i != ALLOCATION_FAILURES && i != PERSISTENT_STATUS && i != SAFE_MODE)
        continue;
      auto value = live.values[i];
      if (i == LAST_RX_MS || i == LAST_SYNC_MS || i == LAST_HEARTBEAT_MS || i == HEAP_SAMPLE_AGE_MS)
        value = now >= value ? now - value : 0;
      out.metrics[out.metrics_count++] = {i, value};
    }
    if (out.metrics_count < 63)
      out.metrics[out.metrics_count++] = {HEALTH_FLAGS, live.health_flags(now)};
    if (!summary) {
      auto put = [&](uint32_t id, uint64_t value) {
        if (out.metrics_count < 63)
          out.metrics[out.metrics_count++] = {id, value};
      };
      put(ACTIVE_TIME_MS,
          live.active_ms +
              (live.power == ACTIVE && now >= live.changed_ms ? now - live.changed_ms : 0));
      put(STANDBY_TIME_MS,
          live.standby_ms +
              (live.power == STANDBY && now >= live.changed_ms ? now - live.changed_ms : 0));
      if (live.power == STANDBY)
        put(STANDBY_DURATION_MS, now >= live.standby_since_ms ? now - live.standby_since_ms : 0);
      for (uint32_t i = 0; i < TASK_COUNT; ++i) {
        const auto& t = live.tasks[i];
        if (t.mode == ABSENT)
          continue;
        auto& dst = out.tasks[out.tasks_count++];
        dst = {i,
               uint32_t(t.mode),
               now >= t.progress_ms ? now - t.progress_ms : 0,
               t.deadline_ms > now ? t.deadline_ms - now : 0,
               t.count,
               t.stack_valid,
               t.stack_bytes};
      }
      for (uint32_t i = 0; i < live.drivers.size(); ++i) {
        const auto& d = live.drivers[i];
        if (!d.present)
          continue;
        out.drivers[out.drivers_count++] = {i,
                                            d.started,
                                            d.completed,
                                            d.timeouts,
                                            d.recovered,
                                            d.failed,
                                            now >= d.last_ms ? now - d.last_ms : 0,
                                            d.in_flight,
                                            d.error,
                                            true,
                                            d.errors};
      }
      for (const auto& a : live.errors)
        if (a.id)
          out.aggregates[out.aggregates_count++] = {a.id,    a.first_ms, a.last_ms,
                                                    a.count, a.arg0,     a.arg1};
    }
  }
  if (previous_valid) {
    out.has_previous = true;
    if (!summary)
      out.previous = previous;
    else {
      out.previous.boot_id = previous.boot_id;
      out.previous.uptime_ms = previous.uptime_ms;
      out.previous.application_reason = previous.application_reason;
    }
  }
  if (summary)
    out.build_id[0] = 0;
}
void fill_context(mesh_interop_DiagnosticPrevious& out, reset_cause reason) {
  out = mesh_interop_DiagnosticPrevious_init_zero;
  const auto now = now_ms();
  guard lock;
  out.boot_id = live.boot_id;
  out.uptime_ms = now;
  out.application_reason = reason;
  out.rtc_boot_count = rtc_count;
  out.restart_streak = restart_streak;
  out.power_state = static_cast<decltype(out.power_state)>(live.power);
  out.heap_free = live.values[HEAP_FREE];
  out.heap_largest = live.values[HEAP_LARGEST_INTERNAL];
  out.heap_min = live.values[HEAP_MIN];
  out.matrix_state = static_cast<decltype(out.matrix_state)>(
      live.values[MATRIX_STAGE] <= 4 ? live.values[MATRIX_STAGE] : 0);
  out.radio_state = static_cast<decltype(out.radio_state)>(
      live.values[RADIO_STATE] <= 3 ? live.values[RADIO_STATE] : 0);
  out.matrix_progress_age_ms =
      now >= live.tasks[MATRIX].progress_ms ? now - live.tasks[MATRIX].progress_ms : 0;
  out.mesh_progress_age_ms =
      now >= live.tasks[MESH_RX].progress_ms ? now - live.tasks[MESH_RX].progress_ms : 0;
  out.heap_valid_mask = ((live.valid >> HEAP_FREE) & 1) | (((live.valid >> HEAP_MIN) & 1) << 1) |
                        (((live.valid >> HEAP_LARGEST_INTERNAL) & 1) << 2);
  for (uint32_t i = 0; i < TASK_COUNT; ++i)
    if (live.tasks[i].mode != ABSENT)
      out.task_valid_mask |= 1U << i;
  out.checkpoint_interval_ms = 60000;
  const auto* app = esp_app_get_description();
  strlcpy(out.firmware_version, app->version, sizeof(out.firmware_version));
  for (size_t i = 0; i < 8; ++i)
    snprintf(out.build_id + i * 2, 3, "%02x", app->app_elf_sha256[i]);
  const auto n = std::min<uint32_t>(live.event_count, 8);
  for (uint32_t i = 0; i < n; ++i)
    out.events[out.events_count++] =
        wire_event(live.events[(live.next_sequence - 1 - n + i) % EVENT_CAPACITY]);
}
void checkpoint(reset_cause reason = UNKNOWN) {
  uint32_t attempts, cooldown, pending;
  uint64_t boot, pending_id;
  mesh_interop_DiagnosticPrevious incident_context;
  {
    guard lock;
    if (checkpoint_busy)
      return;
    checkpoint_busy = true;
    attempts = budget.attempts;
    cooldown = budget.not_before_ms > now_ms() ? 3600000 : 600000;
    pending = pending_incident;
    boot = incident_boot;
    pending_id = incident_id;
    incident_context = pending_context;
  }
  struct release_writer {
    ~release_writer() {
      guard lock;
      checkpoint_busy = false;
    }
  } release;
  uint8_t payload[RETAINED_SLOT_BYTES - 20]{};
  mesh_interop_DiagnosticPrevious context;
  fill_context(context, reason);
  // Limiter state is conservative across reset: an outstanding cooldown restarts in full.
  write_u32(payload, attempts);
  write_u32(payload + 4, cooldown);
  write_u32(payload + 8, pending);
  write_u64(payload + 12, boot);
  // The pending incident must keep its own identity and measurements across later reboots.
  write_u64(payload + 20, incident_context.uptime_ms);
  write_u32(payload + 28, incident_context.heap_free);
  write_u32(payload + 32, incident_context.heap_largest);
  write_u32(payload + 36, incident_context.heap_min);
  write_u32(payload + 40, uint32_t(incident_context.power_state) |
                              (incident_context.heap_valid_mask << 8) |
                              (incident_context.task_valid_mask << 16) |
                              (uint32_t(incident_context.matrix_state) << 24) |
                              (uint32_t(incident_context.radio_state) << 28));
  write_u64(payload + 44, incident_context.matrix_progress_age_ms);
  write_u64(payload + 52, incident_context.mesh_progress_age_ms);
  memcpy(payload + 60, incident_context.firmware_version, 32);
  memcpy(payload + 92, incident_context.build_id, 32);
  write_u64(payload + 124, pending_id);
  size_t size = 0;
  if (!encode(mesh_interop_DiagnosticPrevious_fields, context, payload + RETAINED_METADATA_BYTES,
              sizeof(payload) - RETAINED_METADATA_BYTES, size))
    return;
  ++generation;
  retained_write(retained[generation & 1], generation, payload, size + RETAINED_METADATA_BYTES);
  {
    guard lock;
    last_checkpoint = now_ms();
  }
}
void load_retained() {
  const auto reason = esp_reset_reason();
  auto discard = [] {
    write_u32(retained[0].bytes, 0);
    write_u32(retained[1].bytes, 0);
    previous_valid = false;
    generation = 0;
  };
  // No claim of RTC retention after power-on, EN or brownout.
  if (reason == ESP_RST_POWERON || reason == ESP_RST_BROWNOUT || reason == ESP_RST_EXT) {
    discard();
    return;
  }
  const int index = retained_latest(retained);
  if (index < 0)
    return;
  const auto* bytes = retained[index].bytes;
  const size_t size = read_u32(bytes + 8);
  if (size < RETAINED_METADATA_BYTES ||
      !decode(mesh_interop_DiagnosticPrevious_fields, previous,
              bytes + 20 + RETAINED_METADATA_BYTES, size - RETAINED_METADATA_BYTES)) {
    discard();
    return;
  }
  previous_valid = true;
  generation = read_u32(bytes + 12);
  rtc_count = previous.rtc_boot_count + 1;
  budget.attempts = std::min<uint32_t>(read_u32(bytes + 20), 8);
  budget.not_before_ms = std::max<uint32_t>(read_u32(bytes + 24), 600000);
  pending_incident = read_u32(bytes + 28);
  incident_boot = read_u64(bytes + 32);
  const auto* payload = bytes + 20;
  pending_context = mesh_interop_DiagnosticPrevious_init_zero;
  pending_context.boot_id = incident_boot;
  pending_context.application_reason = pending_incident & 0xff;
  pending_context.uptime_ms = read_u64(payload + 20);
  pending_context.heap_free = read_u32(payload + 28);
  pending_context.heap_largest = read_u32(payload + 32);
  pending_context.heap_min = read_u32(payload + 36);
  const auto packed = read_u32(payload + 40);
  pending_context.power_state =
      static_cast<decltype(pending_context.power_state)>((packed & 0xff) <= 3 ? packed & 0xff : 0);
  pending_context.matrix_state = static_cast<decltype(pending_context.matrix_state)>(
      ((packed >> 24) & 15) <= 4 ? (packed >> 24) & 15 : 0);
  pending_context.radio_state =
      static_cast<decltype(pending_context.radio_state)>((packed >> 28) & 3);
  pending_context.heap_valid_mask = (read_u32(payload + 40) >> 8) & 7;
  pending_context.task_valid_mask = (read_u32(payload + 40) >> 16) & 7;
  pending_context.matrix_progress_age_ms = read_u64(payload + 44);
  pending_context.mesh_progress_age_ms = read_u64(payload + 52);
  memcpy(pending_context.firmware_version, payload + 60, 32);
  memcpy(pending_context.build_id, payload + 92, 32);
  pending_context.firmware_version[31] = 0;
  pending_context.build_id[31] = 0;
  incident_id = read_u64(payload + 124);
  if (pending_incident != UNKNOWN && incident_boot == previous.boot_id) {
    pending_incident =
        (uint32_t(reason) << 16) | (reason == ESP_RST_SW ? pending_incident & 0xff : 0);
    pending_context.application_reason = pending_incident & 0xff;
  }
  const bool fault = (previous.application_reason >= MATRIX_STALLED &&
                      previous.application_reason <= CRITICAL_HEAP) ||
                     fault_reset(reason);
  restart_streak = fault && previous.uptime_ms < 600000 ? previous.restart_streak + 1 : 0;
  if (fault && pending_incident == UNKNOWN) {
    pending_incident = (uint32_t(reason) << 16) |
                       (reason == ESP_RST_SW && previous.application_reason >= MATRIX_STALLED &&
                                previous.application_reason <= CRITICAL_HEAP
                            ? previous.application_reason
                            : 0);
    incident_boot = previous.boot_id;
    incident_id = incident_boot;
    pending_context = previous;
    pending_context.application_reason = pending_incident & 0xff;
  }
  if (reason != ESP_RST_SW)
    previous.application_reason = UNKNOWN;
}
// diag_nvs is optional and is never substituted with the configuration partition.
void init_storage() {
  if (!esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_NVS,
                                "diag_nvs"))
    return;
  if (nvs_flash_init_partition("diag_nvs") != ESP_OK) {
    persistent_status = 2;
    return;
  }
  const auto opened = nvs_open_from_partition("diag_nvs", "incidents", NVS_READONLY, &incident_nvs);
  if (opened != ESP_OK && opened != ESP_ERR_NVS_NOT_FOUND) {
    persistent_status = 2;
    return;
  }
  storage_available = true;
  persistent_status = 0;
  if (!incident_nvs)
    return;
  uint8_t bytes[768];
  for (unsigned i = 0; i < 16; ++i) {
    char key[16];
    snprintf(key, sizeof(key), "incident_%02u", i);
    size_t size = sizeof(bytes);
    if (nvs_get_blob(incident_nvs, key, bytes, &size) != ESP_OK || size < 28 ||
        read_u32(bytes) != 0x3249444c || read_u32(bytes + 4) != size ||
        crc32(bytes + 12, size - 12) != read_u32(bytes + 8))
      continue;
    const auto seq = read_u32(bytes + 12);
    if (!have_incident_sequence || sequence_after(seq, incident_sequence))
      incident_sequence = seq;
    have_incident_sequence = true;
    {
      guard lock;
      if (read_u64(bytes + 16) == incident_id)
        pending_incident = UNKNOWN;
    }
  }
}
void persist_pending() {
  if (!storage_available || persistent_status == 2 || now_ms() < 600000)
    return;
  {
    guard lock;
    if (pending_incident == UNKNOWN || live.operation_mask || live.values[HEAP_FREE] < 16384)
      return;
  }
  if (!gate_hook(DIAGNOSTIC_STORAGE, true))
    return;
  operation_lease storage_lease(DIAGNOSTIC_STORAGE);
  mesh_interop_DiagnosticPrevious context;
  uint32_t pending;
  uint64_t boot, pending_id;
  {
    guard lock;
    if (!budget.claim(now_ms())) {
      persistent_status = 3;
      return;
    }
    context = pending_context;
    pending = pending_incident;
    boot = incident_boot;
    pending_id = incident_id;
  }
  // Charge before touching flash, including failed writes/commits; retained across software resets.
  checkpoint();
  uint8_t bytes[768]{};
  if (previous_valid && previous.boot_id == boot) {
    context.events_count = previous.events_count;
    memcpy(context.events, previous.events, sizeof(context.events));
  }
  context.application_reason = pending & 0xff;
  context.boot_id = boot;
  size_t size = 0;
  if (!encode(mesh_interop_DiagnosticPrevious_fields, context, bytes + 28, sizeof(bytes) - 28,
              size))
    return;
  size += 28;
  const uint32_t sequence = incident_sequence + 1;
  write_u32(bytes, 0x3249444c);
  write_u32(bytes + 4, size);
  write_u32(bytes + 12, sequence);
  write_u64(bytes + 16, pending_id);
  write_u32(bytes + 24, pending >> 16);
  write_u32(bytes + 8, crc32(bytes + 12, size - 12));
  char key[16];
  snprintf(key, sizeof(key), "incident_%02u", unsigned(sequence % 16));
  if (incident_nvs) {
    nvs_close(incident_nvs);
    incident_nvs = 0;
  }
  if (nvs_open_from_partition("diag_nvs", "incidents", NVS_READWRITE, &incident_nvs) != ESP_OK ||
      nvs_set_blob(incident_nvs, key, bytes, size) != ESP_OK || nvs_commit(incident_nvs) != ESP_OK)
    persistent_status = 2;
  else {
    incident_sequence = sequence;
    {
      guard lock;
      if (incident_id == pending_id)
        pending_incident = UNKNOWN;
    }
    persistent_status = 0;
  }
  checkpoint();
}
void supervisor(void*) {
  esp_task_wdt_add_user("diagnostic_supervisor", &supervisor_watchdog);
  for (;;) {
    if (!supervisor_watchdog)
      esp_task_wdt_add_user("diagnostic_supervisor", &supervisor_watchdog);
    const auto now = now_ms();
    reset_cause fault = UNKNOWN;
    bool maintenance = false, standby = false, save_checkpoint = false;
    {
      guard lock;
      standby = live.power == STANDBY;
      if (!live.master && (live.valid & (uint64_t(1) << LAST_HEARTBEAT_MS))) {
        const auto last = live.values[LAST_HEARTBEAT_MS];
        const bool alive = now >= last && now - last < 5000;
        if (!contact_known || alive != contact_alive) {
          live.record(now, alive ? MASTER_FOUND : MASTER_LOST, 0, 0);
          checkpoint_dirty = true;
          contact_alive = alive;
          contact_known = true;
        }
      }
      fault = live.check_progress(now);
      maintenance = live.maintenance_ready(now, jitter_ms);
      if (maintenance || fault != UNKNOWN)
        live.restart_committed = true;
      save_checkpoint = !standby && now - last_checkpoint >= 60000;
    }
    if (fault != UNKNOWN)
      restart(fault);
    if (maintenance)
      restart(MAINTENANCE);
    if (save_checkpoint)
      checkpoint();
    if (standby && supervisor_watchdog) {
      esp_task_wdt_delete_user(supervisor_watchdog);
      supervisor_watchdog = nullptr;
    } else if (!standby && !supervisor_watchdog)
      esp_task_wdt_add_user("diagnostic_supervisor", &supervisor_watchdog);
    if (supervisor_watchdog)
      esp_task_wdt_reset_user(supervisor_watchdog);
    // Same rare interval as the existing standby task; no new 1 s standby wakeups.
    ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(standby ? 60000 : 1000));
  }
}
// Transport implementation below. All wire objects are bounded and worker-owned.
void transport_init();
void pulse_hook();
} // namespace

esp_err_t init(bool master) {
  {
    guard lock;
    if (initialized)
      return ESP_ERR_INVALID_STATE;
    initialized = true;
  }
  live.master = master;
  live.boot_id = (uint64_t(esp_random()) << 32) | esp_random();
  if (!live.boot_id)
    live.boot_id = 1;
  live.next_sequence = 1;
  jitter_ms = 60000 + esp_random() % 240001;
  load_retained();
  if (!previous_valid && fault_reset(esp_reset_reason())) {
    pending_incident = uint32_t(esp_reset_reason()) << 16;
    incident_boot = 0; // Previous identity is unknown; never invent a boot_id.
    incident_id = live.boot_id;
  }
  live.count(SAFE_MODE, restart_streak >= 3, true);
  for (auto id : {ALLOCATION_FAILURES, RX_PACKETS, TX_PACKETS, TX_API_FAILURES,
                  TX_DELIVERY_FAILURES, RX_DROPS, RX_HIGH_WATER, HEARTBEATS, MATRIX_ITERATIONS,
                  MESH_RX_PROGRESS, RECOVERY_ATTEMPTS, DIAGNOSTIC_QUEUE_DROPS})
    live.count(id, 0, true);
  if (!master)
    for (auto id : {HEARTBEAT_REPLIES, HEARTBEAT_REJECTS, SESSION_CHANGES, DEFINITIONS_REJECTED,
                    SNAPSHOTS_REJECTED})
      live.count(id, 0, true);
  live.set_power(now_ms(), ACTIVE, false);
  live.record(now_ms(), BOOT, esp_reset_reason(), rtc_count);
  callbacks = {count,      event_hook,    task_hook, driver_hook, gate_hook, power_hook,
               pulse_hook, recovery_hook, safe_mode, fault_hook,  peer_hook};
  heap_caps_register_failed_alloc_callback(alloc_failed);
  sample_resources();
  checkpoint(); // Consume a requested reason immediately; previous stays in RAM.
  if (xTaskCreate(supervisor, "diag_supervisor", 4096, nullptr, 3, &supervisor_handle) != pdPASS)
    return ESP_ERR_NO_MEM;
  return ESP_OK;
}
esp_err_t init_transport() {
  if (!initialized)
    return ESP_ERR_INVALID_STATE;
  transport_init();
  return transport_ready ? ESP_OK : ESP_ERR_NO_MEM;
}
bool safe_mode() {
  guard lock;
  return live.values[SAFE_MODE];
}
void restart(reset_cause reason) {
  {
    guard lock;
    if (reason == MAINTENANCE) {
      live.restart_committed = false;
      if (!live.maintenance_ready(now_ms(), jitter_ms))
        return;
    }
    live.restart_committed = true;
    live.record(now_ms(), RESTART_REQUESTED, reason, 0);
  }
  if (reason >= MATRIX_STALLED && reason <= CRITICAL_HEAP) {
    mesh_interop_DiagnosticPrevious context;
    fill_context(context, reason);
    guard lock;
    pending_context = context;
    pending_incident = (uint32_t(ESP_RST_SW) << 16) | reason;
    incident_boot = live.boot_id;
    incident_id = incident_boot;
  }
  checkpoint(reason);
  esp_restart();
}

namespace {
constexpr size_t BODY_BYTES = 3072, FRAGMENT_BYTES = 192;
static_assert(mesh_interop_DiagnosticSnapshot_size <= BODY_BYTES);
static_assert(mesh_interop_DiagnosticResponse_size + 5 <= 250);
constexpr uint8_t WIRE_VERSION = 1, QUERY = 1, REPLY = 2, SUMMARY = 3;
struct packet {
  uint8_t mac[6], bytes[250];
  uint16_t size, connection;
  uint32_t generation;
  bool ble;
};
QueueHandle_t incoming = nullptr, replies = nullptr;
uint32_t connection_generation = 1;
uint16_t active_connection = UINT16_MAX;
uint8_t ble_reply[250]{};
size_t ble_reply_size = 0;
struct cache_entry {
  uint8_t mac[6]{};
  uint64_t received_ms = 0, full_received_ms = 0, previous_received_ms = 0;
  uint16_t summary_size = 0, full_size = 0, previous_size = 0;
  uint64_t boot_id = 0;
  uint8_t summary[245]{}, previous_summary[245]{};
  uint8_t* full = nullptr; // Optional, allocated once on the first explicit full request.
};
cache_entry* cache = nullptr; // IO worker only; grows when the paired-node count grows.
size_t cache_capacity = 0;
uint8_t body[BODY_BYTES];
size_t body_size = 0;
uint32_t body_request_id = 0;
uint64_t body_created_ms = 0, body_cache_age = 0;
bool body_cached = false;
mesh_interop_DiagnosticSnapshot wire_snapshot;
mesh_interop_DiagnosticEvents wire_events;
uint64_t last_pulse_ms = 0;

void observe_boot(cache_entry& entry, uint64_t boot_id) {
  if (entry.boot_id && entry.boot_id != boot_id) {
    if (entry.summary_size) {
      memcpy(entry.previous_summary, entry.summary, entry.summary_size);
      entry.previous_size = entry.summary_size;
      entry.previous_received_ms = entry.received_ms;
    }
    entry.summary_size = entry.full_size = 0;
  }
  entry.boot_id = boot_id;
}

bool authorized(const uint8_t* mac) {
  return live.master ? mesh_interop::instance().slave_node_exists(mac)
                     : mesh_interop::instance().master_node_matches(mac);
}
cache_entry* peer_cache(const uint8_t* mac, bool create) {
  if (create) {
    const auto mesh = mesh_interop::instance().get_state();
    const size_t wanted = std::min<size_t>(mesh.nodes_count, 16);
    if (wanted > cache_capacity &&
        esp_get_free_heap_size() >= wanted * sizeof(cache_entry) + 16384) {
      auto* next = static_cast<cache_entry*>(calloc(wanted, sizeof(cache_entry)));
      if (next) {
        for (size_t i = 0; i < cache_capacity; ++i)
          next[i] = cache[i];
        free(cache);
        cache = next;
        cache_capacity = wanted;
      }
    }
  }
  cache_entry* empty = nullptr;
  for (size_t i = 0; i < cache_capacity; ++i) {
    if (!memcmp(cache[i].mac, mac, 6))
      return &cache[i];
    if (!cache[i].boot_id)
      empty = &cache[i];
  }
  if (create && empty) {
    memcpy(empty->mac, mac, 6);
    return empty;
  }
  if (create) {
    const auto mesh = mesh_interop::instance().get_state();
    for (size_t i = 0; i < cache_capacity; ++i) {
      bool known = false;
      for (size_t j = 0; j < mesh.nodes_count; ++j)
        known |= !memcmp(cache[i].mac, mesh.nodes[j].mac, 6);
      if (!known) {
        free(cache[i].full);
        cache[i] = cache_entry{};
        memcpy(cache[i].mac, mac, 6);
        return &cache[i];
      }
    }
  }
  return nullptr;
}
void send_wire(const uint8_t* mac, uint8_t type, const uint8_t* bytes, size_t size) {
  if (size > 245)
    return;
  uint8_t frame[250] = {'L', 'D', 'I', WIRE_VERSION, type};
  memcpy(frame + 5, bytes, size);
  add(TX_PACKETS);
  if (esp_now_send(mac, frame, size + 5) != ESP_OK)
    add(TX_API_FAILURES);
}
void publish_response(const packet& p, const mesh_interop_DiagnosticResponse& response) {
  uint8_t bytes[245];
  size_t size = 0;
  if (!encode(mesh_interop_DiagnosticResponse_fields, response, bytes, sizeof(bytes), size))
    return;
  if (!p.ble) {
    send_wire(p.mac, REPLY, bytes, size);
    return;
  }
  guard lock;
  if (p.generation != connection_generation || p.connection != active_connection)
    return;
  memcpy(ble_reply, bytes, size);
  ble_reply_size = size;
}
void collect_events(uint32_t cursor) {
  wire_events = mesh_interop_DiagnosticEvents_init_zero;
  guard lock;
  wire_events.boot_id = live.boot_id;
  wire_events.dropped = live.dropped_events;
  const uint32_t first = live.next_sequence - live.event_count;
  // Cursor is a bounded rank, so event sequence zero remains valid across wraparound.
  for (unsigned i = 0; i < 8 && cursor < live.event_count; ++i, ++cursor) {
    const uint32_t sequence = first + cursor;
    const auto& e = live.events[(sequence - 1) % EVENT_CAPACITY];
    if (e.sequence != sequence)
      break;
    wire_events.events[wire_events.events_count++] = wire_event(e);
  }
  wire_events.next_cursor = cursor;
  wire_events.complete = cursor >= live.event_count;
}
mesh_interop_DiagnosticResponse_Status local_body(const mesh_interop_DiagnosticRequest& query) {
  body_cached = false;
  body_cache_age = 0;
  body_size = 0;
  if (query.operation == mesh_interop_DiagnosticRequest_Operation_SUMMARY ||
      query.operation == mesh_interop_DiagnosticRequest_Operation_FULL) {
    if (query.operation == mesh_interop_DiagnosticRequest_Operation_FULL) {
      sample_resources();
    }
    set(PERSISTENT_STATUS, persistent_status);
    set(PERSISTENT_ATTEMPTS, budget.attempts);
    fill_snapshot(wire_snapshot,
                  query.operation == mesh_interop_DiagnosticRequest_Operation_SUMMARY);
    if (!encode(mesh_interop_DiagnosticSnapshot_fields, wire_snapshot, body, sizeof(body),
                body_size))
      return mesh_interop_DiagnosticResponse_Status_STORAGE_ERROR;
  } else if (query.operation == mesh_interop_DiagnosticRequest_Operation_EVENTS) {
    collect_events(query.cursor);
    encode(mesh_interop_DiagnosticEvents_fields, wire_events, body, sizeof(body), body_size);
  } else if (query.operation == mesh_interop_DiagnosticRequest_Operation_HISTORY) {
    // One stable, bounded incident per page. Decode the explicit envelope, never a C++ ABI.
    mesh_interop_DiagnosticHistory history = mesh_interop_DiagnosticHistory_init_zero;
    history.persistent_status = persistent_status;
    history.complete = true;
    if (incident_nvs && query.cursor < 16) {
      uint8_t bytes[768];
      for (uint32_t i = query.cursor; i < 16; ++i) {
        char key[16];
        snprintf(key, sizeof(key), "incident_%02u", unsigned(i));
        size_t size = sizeof(bytes);
        if (nvs_get_blob(incident_nvs, key, bytes, &size) != ESP_OK || size < 28 ||
            read_u32(bytes) != 0x3249444c || read_u32(bytes + 4) != size ||
            crc32(bytes + 12, size - 12) != read_u32(bytes + 8))
          continue;
        auto& dst = history.incidents[history.incidents_count++];
        dst.schema_version = 1;
        dst.has_previous = true;
        if (!decode(mesh_interop_DiagnosticPrevious_fields, dst.previous, bytes + 28, size - 28)) {
          history.incidents_count = 0;
          continue;
        }
        dst.boot_id = dst.previous.boot_id;
        dst.uptime_ms = dst.previous.uptime_ms;
        dst.reset_reason = read_u32(bytes + 24);
        dst.incident_sequence = read_u32(bytes + 12);
        dst.has_incident_id = true;
        dst.incident_id = read_u64(bytes + 16);
        dst.has_previous = dst.boot_id != 0;
        strlcpy(dst.firmware_version, dst.previous.firmware_version, sizeof(dst.firmware_version));
        strlcpy(dst.build_id, dst.previous.build_id, sizeof(dst.build_id));
        history.next_cursor = i + 1;
        history.complete = i == 15;
        break;
      }
    }
    encode(mesh_interop_DiagnosticHistory_fields, history, body, sizeof(body), body_size);
  } else if (query.operation == mesh_interop_DiagnosticRequest_Operation_PEERS) {
    if (!live.master)
      return mesh_interop_DiagnosticResponse_Status_UNSUPPORTED;
    mesh_interop_DiagnosticPeers page = mesh_interop_DiagnosticPeers_init_zero;
    page.complete = true;
    const auto now = now_ms();
    {
      guard lock;
      for (uint32_t i = query.cursor; i < live.peers.size(); ++i) {
        const auto& p = live.peers[i];
        if (!p.used)
          continue;
        auto& dst = page.peers[page.peers_count++];
        memcpy(dst.node_mac, p.mac, 6);
        dst.has_heartbeat_received = dst.has_heartbeat_age_ms = p.valid & (1U << PEER_HEARTBEAT);
        dst.heartbeat_received = p.heartbeats;
        dst.heartbeat_age_ms = now >= p.heartbeat_ms ? now - p.heartbeat_ms : 0;
        dst.has_ack_count = dst.has_ack_age_ms = p.valid & (1U << PEER_ACK);
        dst.ack_count = p.acks;
        dst.ack_age_ms = now >= p.ack_ms ? now - p.ack_ms : 0;
        dst.has_playback_state = p.valid & (1U << PEER_PLAYBACK);
        dst.playback_state = p.playback;
        dst.has_transfer_state = dst.has_transfer_error = p.valid & (1U << PEER_TRANSFER);
        dst.transfer_state = p.transfer;
        dst.transfer_error = p.error;
        dst.has_boot_id = p.valid & (1U << PEER_BOOT);
        dst.boot_id = p.boot_id;
        dst.has_session = p.valid & (1U << PEER_SESSION);
        dst.session = p.session;
        dst.has_recovery_count = p.valid & (1U << PEER_RECOVERY);
        dst.recovery_count = p.recoveries;
        page.next_cursor = i + 1;
        page.complete = i == live.peers.size() - 1;
        break;
      }
    }
    encode(mesh_interop_DiagnosticPeers_fields, page, body, sizeof(body), body_size);
  } else if (query.operation == mesh_interop_DiagnosticRequest_Operation_CLEAR_HISTORY) {
    // Only the authenticated BLE endpoint can issue this command directly or via paired master.
    if (!storage_available)
      return mesh_interop_DiagnosticResponse_Status_UNSUPPORTED;
    if (!incident_nvs) {
      body_request_id = query.request_id;
      body_created_ms = now_ms();
      return mesh_interop_DiagnosticResponse_Status_OK;
    }
    if (!gate_hook(DIAGNOSTIC_STORAGE, true))
      return mesh_interop_DiagnosticResponse_Status_BUSY;
    operation_lease storage_lease(DIAGNOSTIC_STORAGE);
    nvs_close(incident_nvs);
    incident_nvs = 0;
    if (nvs_open_from_partition("diag_nvs", "incidents", NVS_READWRITE, &incident_nvs) != ESP_OK)
      return mesh_interop_DiagnosticResponse_Status_STORAGE_ERROR;
    if (nvs_erase_all(incident_nvs) != ESP_OK || nvs_commit(incident_nvs) != ESP_OK)
      return mesh_interop_DiagnosticResponse_Status_STORAGE_ERROR;
    incident_sequence = 0;
    {
      guard lock;
      pending_incident = UNKNOWN;
    }
    checkpoint();
  } else
    return mesh_interop_DiagnosticResponse_Status_INVALID;
  body_request_id = query.request_id;
  body_created_ms = now_ms();
  return mesh_interop_DiagnosticResponse_Status_OK;
}
bool fetch_remote(const uint8_t* mac, mesh_interop_DiagnosticRequest query) {
  packet rx;
  while (xQueueReceive(replies, &rx, 0) == pdTRUE) {
  }
  const auto deadline = now_ms() + 8000;
  size_t offset = 0;
  const auto original = query.operation;
  while (now_ms() < deadline && offset < sizeof(body)) {
    uint8_t request[24];
    size_t size;
    if (!encode(mesh_interop_DiagnosticRequest_fields, query, request, sizeof(request), size))
      return false;
    bool received = false;
    for (unsigned attempt = 0; attempt < 2 && !received; ++attempt) {
      send_wire(mac, QUERY, request, size);
      const auto wait_until = now_ms() + 350;
      while (now_ms() < wait_until && xQueueReceive(replies, &rx, pdMS_TO_TICKS(40)) == pdTRUE) {
        mesh_interop_DiagnosticResponse reply = mesh_interop_DiagnosticResponse_init_zero;
        if (memcmp(mac, rx.mac, 6) ||
            !decode(mesh_interop_DiagnosticResponse_fields, reply, rx.bytes, rx.size) ||
            reply.request_id != query.request_id || reply.offset != offset)
          continue;
        if (reply.status != mesh_interop_DiagnosticResponse_Status_OK ||
            reply.total > sizeof(body) || offset + reply.data.size > reply.total ||
            (!reply.data.size && !reply.complete))
          return false;
        memcpy(body + offset, reply.data.bytes, reply.data.size);
        offset += reply.data.size;
        body_size = reply.total;
        received = true;
        if (reply.complete && offset == reply.total) {
          body_request_id = query.request_id;
          body_created_ms = now_ms();
          body_cached = false;
          body_cache_age = 0;
          if (original == mesh_interop_DiagnosticRequest_Operation_FULL ||
              original == mesh_interop_DiagnosticRequest_Operation_SUMMARY) {
            wire_snapshot = mesh_interop_DiagnosticSnapshot_init_zero;
            if (decode(mesh_interop_DiagnosticSnapshot_fields, wire_snapshot, body, body_size) &&
                wire_snapshot.schema_version == 1) {
              peer_hook(mac, PEER_BOOT, wire_snapshot.boot_id);
              for (size_t j = 0; j < wire_snapshot.metrics_count; ++j)
                if (wire_snapshot.metrics[j].id == MASTER_SESSION)
                  peer_hook(mac, PEER_SESSION, wire_snapshot.metrics[j].value);
            } else
              return false;
          }
          if (auto* entry = peer_cache(mac, true)) {
            if (original == mesh_interop_DiagnosticRequest_Operation_FULL ||
                original == mesh_interop_DiagnosticRequest_Operation_SUMMARY)
              observe_boot(*entry, wire_snapshot.boot_id);
            if (original == mesh_interop_DiagnosticRequest_Operation_SUMMARY &&
                body_size <= sizeof(entry->summary)) {
              memcpy(entry->summary, body, body_size);
              entry->summary_size = body_size;
              entry->received_ms = now_ms();
            }
            if (original == mesh_interop_DiagnosticRequest_Operation_FULL &&
                body_size <= BODY_BYTES) {
              if (!entry->full && esp_get_free_heap_size() >= BODY_BYTES + 32768)
                entry->full = static_cast<uint8_t*>(malloc(BODY_BYTES));
              if (!entry->full)
                return true;
              memcpy(entry->full, body, body_size);
              entry->full_size = body_size;
              entry->full_received_ms = now_ms();
            }
          }
          return true;
        }
        break;
      }
    }
    if (!received)
      return false;
    query.operation = mesh_interop_DiagnosticRequest_Operation_CHUNK;
    query.cursor = offset;
  }
  return false;
}
void process(packet& p) {
  if (p.ble) {
    guard lock;
    if (p.generation != connection_generation || p.connection != active_connection)
      return;
  }
  if (!p.ble && !authorized(p.mac))
    return;
  mesh_interop_DiagnosticRequest query = mesh_interop_DiagnosticRequest_init_zero;
  if (!decode(mesh_interop_DiagnosticRequest_fields, query, p.bytes, p.size) || !query.request_id ||
      query.request_id > 16383)
    return;
  mesh_interop_DiagnosticResponse result = mesh_interop_DiagnosticResponse_init_zero;
  result.request_id = query.request_id;
  bool ota_busy;
  {
    guard lock;
    ota_busy = live.operation_mask & (1U << OTA);
  }
  if (ota_busy) {
    result.status = mesh_interop_DiagnosticResponse_Status_BUSY;
    publish_response(p, result);
    return;
  }
  if (query.operation != mesh_interop_DiagnosticRequest_Operation_CHUNK) {
    const bool local = !memcmp(query.node_mac, global_config::instance().get_mesh_mac(), 6);
    if (local)
      result.status = local_body(query);
    else if (!p.ble || !live.master || !authorized(query.node_mac))
      result.status = mesh_interop_DiagnosticResponse_Status_INVALID;
    else {
      auto* entry = peer_cache(query.node_mac, false);
      const bool previous_request =
          query.operation == mesh_interop_DiagnosticRequest_Operation_PREVIOUS_SUMMARY;
      bool cached = entry && (previous_request ? entry->previous_size
                              : query.operation == mesh_interop_DiagnosticRequest_Operation_SUMMARY
                                  ? entry->summary_size
                                  : 0);
      if (cached) {
        body_size = previous_request ? entry->previous_size : entry->summary_size;
        memcpy(body, previous_request ? entry->previous_summary : entry->summary, body_size);
        body_cache_age =
            now_ms() - (previous_request ? entry->previous_received_ms : entry->received_ms);
      } else if (previous_request) {
        result.status = mesh_interop_DiagnosticResponse_Status_UNSUPPORTED;
      } else if (!fetch_remote(query.node_mac, query)) {
        if (entry && entry->full_size &&
            (query.operation == mesh_interop_DiagnosticRequest_Operation_FULL ||
             query.operation == mesh_interop_DiagnosticRequest_Operation_SUMMARY)) {
          cached = true;
          body_size = entry->full_size;
          memcpy(body, entry->full, body_size);
          body_cache_age = now_ms() - entry->full_received_ms;
        } else
          result.status = mesh_interop_DiagnosticResponse_Status_OFFLINE;
      }
      body_cached = cached;
      body_request_id = query.request_id;
      body_created_ms = now_ms();
    }
  } else if (query.request_id != body_request_id || now_ms() - body_created_ms > 15000)
    result.status = mesh_interop_DiagnosticResponse_Status_EXPIRED;
  if (result.status == mesh_interop_DiagnosticResponse_Status_OK) {
    const size_t offset =
        query.operation == mesh_interop_DiagnosticRequest_Operation_CHUNK ? query.cursor : 0;
    if (offset > body_size)
      result.status = mesh_interop_DiagnosticResponse_Status_INVALID;
    else {
      result.offset = offset;
      result.total = body_size;
      result.data.size = std::min<size_t>(FRAGMENT_BYTES, body_size - offset);
      memcpy(result.data.bytes, body + offset, result.data.size);
      result.complete = offset + result.data.size == body_size;
      result.cached = body_cached;
      result.cache_age_ms =
          body_cache_age + (now_ms() >= body_created_ms ? now_ms() - body_created_ms : 0);
    }
  }
  publish_response(p, result);
}
void sample_and_publish() {
  {
    guard lock;
    if (live.operation_mask & (1U << OTA))
      return;
  }
  const auto now = now_ms();
  sample_resources(true);
  set(PERSISTENT_STATUS, persistent_status);
  set(PERSISTENT_ATTEMPTS, budget.attempts);
  const auto causes = esp_sleep_get_wakeup_causes();
  if (causes)
    set(WAKEUP_CAUSE, causes);
  uint8_t channel;
  wifi_second_chan_t second;
  if (esp_wifi_get_channel(&channel, &second) == ESP_OK)
    set(WIFI_CHANNEL, channel);
  if (live.master) {
    const auto mesh = mesh_interop::instance().get_state();
    if (!mesh.is_discovery_mode) {
      guard lock;
      for (auto& p : live.peers) {
        bool known = false;
        for (size_t i = 0; i < mesh.nodes_count; ++i)
          known |= !memcmp(p.mac, mesh.nodes[i].mac, 6);
        if (p.used && !known)
          p = state::peer_data{};
      }
    }
  }
  if (now - last_budget_refill_ms >= 86400000ULL) {
    {
      guard lock;
      budget.stable_day(now);
    }
    last_budget_refill_ms = now;
  }
  if (now >= 600000 && safe_mode())
    set(SAFE_MODE, 0);
  persist_pending();
  set(PERSISTENT_STATUS, persistent_status);
  set(PERSISTENT_ATTEMPTS, budget.attempts);
  if (!live.master) {
    const auto mesh = mesh_interop::instance().get_state();
    if (!mesh.is_discovery_mode && mesh.nodes_count) {
      fill_snapshot(wire_snapshot, true);
      uint8_t bytes[245];
      size_t size;
      if (encode(mesh_interop_DiagnosticSnapshot_fields, wire_snapshot, bytes, sizeof(bytes), size))
        send_wire(mesh.nodes[0].mac, SUMMARY, bytes, size);
    }
  }
}
void worker(void*) {
  init_storage();
  set(PERSISTENT_STATUS, persistent_status);
  set(PERSISTENT_ATTEMPTS, budget.attempts);
  packet p;
  for (;;) {
    if (xQueueReceive(incoming, &p, portMAX_DELAY) != pdTRUE)
      continue;
    if (!p.size) {
      if (p.connection == 4) {
        sample_resources();
        checkpoint();
      } else
        sample_and_publish();
      continue;
    }
    if (!p.ble && p.connection == SUMMARY) {
      if (!live.master || !authorized(p.mac))
        continue;
      auto* entry = peer_cache(p.mac, true);
      if (entry && p.size <= sizeof(entry->summary)) {
        wire_snapshot = mesh_interop_DiagnosticSnapshot_init_zero;
        if (!decode(mesh_interop_DiagnosticSnapshot_fields, wire_snapshot, p.bytes, p.size) ||
            wire_snapshot.schema_version != 1)
          continue;
        observe_boot(*entry, wire_snapshot.boot_id);
        peer_hook(p.mac, PEER_BOOT, wire_snapshot.boot_id);
        for (size_t j = 0; j < wire_snapshot.metrics_count; ++j)
          if (wire_snapshot.metrics[j].id == MASTER_SESSION)
            peer_hook(p.mac, PEER_SESSION, wire_snapshot.metrics[j].value);
        memcpy(entry->summary, p.bytes, p.size);
        entry->summary_size = p.size;
        entry->received_ms = now_ms();
      }
    } else
      process(p);
  }
}
void uart_worker(void*) {
  // UART console: 'd' dumps a numeric snapshot and the recent event tail. No radio dependency.
  for (;;) {
    uint8_t c;
    if (uart_read_bytes(UART_NUM_0, &c, 1, portMAX_DELAY) != 1)
      continue;
    if (c != 'd')
      continue;
    sample_resources(); // A console request must not report only the pre-radio boot sample.
    uint64_t boot, valid, values[MAX_METRIC];
    power_state power;
    {
      guard lock;
      boot = live.boot_id;
      valid = live.valid;
      power = live.power;
      memcpy(values, live.values, sizeof(values));
    }
    printf("DIAG schema=1 boot=%llu uptime_ms=%llu power=%u reset=%u previous=%u\n",
           (unsigned long long)boot, (unsigned long long)now_ms(), power, esp_reset_reason(),
           previous_valid);
    for (unsigned i = 1; i < MAX_METRIC; ++i)
      if (valid & (uint64_t(1) << i))
        printf("metric %u=%llu\n", i, (unsigned long long)values[i]);
    uint32_t end, begin;
    {
      guard lock;
      end = live.next_sequence;
      begin = end - std::min<uint32_t>(live.event_count, 16);
    }
    for (auto seq = begin; seq != end; ++seq) {
      event e;
      {
        guard lock;
        e = live.events[(seq - 1) % EVENT_CAPACITY];
      }
      if (e.sequence == seq)
        printf("event %u %llu %u %u %u\n", unsigned(seq), (unsigned long long)e.uptime_ms, e.id,
               unsigned(e.arg0), unsigned(e.arg1));
    }
  }
  vTaskDelete(nullptr);
}
void pulse_hook() {
  const auto now = now_ms();
  bool save = false;
  {
    guard lock;
    save = checkpoint_dirty;
    if (!save && (live.power == STANDBY || now - last_pulse_ms < 60000))
      return;
    if (save)
      checkpoint_dirty = false;
    else
      last_pulse_ms = now;
  }
  if (incoming) {
    packet p{};
    p.connection = save ? 4 : 0;
    if (xQueueSend(incoming, &p, 0) != pdTRUE && save) {
      guard lock;
      checkpoint_dirty = true;
    }
  }
}
void transport_init() {
  if (transport_ready)
    return;
  incoming = xQueueCreate(4, sizeof(packet));
  replies = xQueueCreate(2, sizeof(packet));
  auto cleanup = [] {
    if (incoming)
      vQueueDelete(incoming);
    if (replies)
      vQueueDelete(replies);
    incoming = replies = nullptr;
    free(cache);
    cache = nullptr;
    cache_capacity = 0;
  };
  if (!incoming || !replies) {
    cleanup();
    return;
  }
  if (xTaskCreate(worker, "diagnostic_io", 8192, nullptr, 1, nullptr) != pdPASS) {
    cleanup();
    return;
  }
  transport_ready = true;
  if (uart_is_driver_installed(UART_NUM_0) ||
      uart_driver_install(UART_NUM_0, 256, 0, 0, nullptr, 0) == ESP_OK)
    xTaskCreate(uart_worker, "diagnostic_uart", 3072, nullptr, 1, nullptr);
}
} // namespace

bool receive(const uint8_t* mac, const uint8_t* data, size_t size) {
  if (size < 5 || memcmp(data, "LDI", 3))
    return false;
  if (data[3] != WIRE_VERSION || !incoming || size > 250)
    return true;
  packet p{};
  memcpy(p.mac, mac, 6);
  p.size = size - 5;
  memcpy(p.bytes, data + 5, p.size);
  p.connection = data[4];
  const auto queue = data[4] == REPLY ? replies : incoming;
  if ((data[4] == QUERY || data[4] == REPLY || data[4] == SUMMARY) &&
      xQueueSend(queue, &p, 0) != pdTRUE) {
    add(DIAGNOSTIC_QUEUE_DROPS);
    record(DIAGNOSTICS_DROPPED, data[4]);
  }
  return true;
}
bool submit(uint16_t connection, const uint8_t* data, size_t size) {
  if (!incoming || !size || size > 20)
    return false;
  packet p{};
  p.ble = true;
  p.connection = connection;
  p.size = size;
  memcpy(p.bytes, data, size);
  mesh_interop_DiagnosticRequest query = mesh_interop_DiagnosticRequest_init_zero;
  if (!decode(mesh_interop_DiagnosticRequest_fields, query, data, size))
    return false;
  mesh_interop_DiagnosticResponse pending = mesh_interop_DiagnosticResponse_init_zero;
  pending.request_id = query.request_id;
  pending.status = mesh_interop_DiagnosticResponse_Status_PENDING;
  uint8_t bytes[24];
  size_t encoded = 0;
  encode(mesh_interop_DiagnosticResponse_fields, pending, bytes, sizeof(bytes), encoded);
  {
    guard lock;
    if (active_connection != connection) {
      active_connection = connection;
      ++connection_generation;
    }
    p.generation = connection_generation;
    memcpy(ble_reply, bytes, encoded);
    ble_reply_size = encoded;
  }
  return xQueueSend(incoming, &p, 0) == pdTRUE;
}
size_t response(uint16_t connection, uint8_t* out, size_t capacity) {
  guard lock;
  if (active_connection != connection || ble_reply_size > capacity)
    return 0;
  memcpy(out, ble_reply, ble_reply_size);
  return ble_reply_size;
}
void disconnect(uint16_t connection) {
  guard lock;
  if (active_connection == connection) {
    ++connection_generation;
    active_connection = UINT16_MAX;
    ble_reply_size = 0;
  }
}
} // namespace diagnostics
