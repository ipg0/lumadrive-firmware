#include "diagnostics/core.hpp"
#include "diagnostics/retained.hpp"
#include <cassert>
#include <cstdio>

using namespace diagnostics;
int main() {
  state monitor;
  assert(monitor.health_flags(0) & HEALTH_UNKNOWN);
  monitor.progress(MATRIX, WAITING, 0, true, 0);
  monitor.progress(MESH_RX, WAITING, 0, true, 0);
  monitor.sample_heap(50000, 50000, 20000);
  assert(monitor.health_flags(0) == 0);
  monitor.progress(MATRIX, RUNNING, 1000, false, 0);
  assert(monitor.health_flags(1001) & HEALTH_RECOVERY);
  state s;
  s.set_power(0, STANDBY, false);
  assert(!s.maintenance_ready(86400000, 60000)); // Intent alone is insufficient.
  s.set_power(0, STANDBY, true);
  assert(!s.maintenance_ready(86400000, 60000));
  assert(s.maintenance_ready(86460000, 60000)); // Jitter applies after both thresholds.
  for (uint64_t days : {7, 25, 50, 365, 1000}) {
    const uint64_t now = days * 86400000ULL;
    s.set_power(now, ACTIVE, false);
    s.set_power(now, STANDBY, true);
    assert(!s.maintenance_ready(now + 36000000, 60000));
    assert(s.maintenance_ready(now + 36060000, 60000));
    s.operation_mask = 1U << OTA;
    assert(!s.maintenance_ready(now + 40000000, 60000));
    s.operation_mask = 0;
    s.set_power(now + 40000000, ACTIVE, false);
    assert(!s.maintenance_ready(now + 80000000, 60000));
  }
  s.master = true;
  s.set_power(0, STANDBY, true);
  assert(!s.maintenance_ready(1000000000, 0));
  s.count(RX_PACKETS, UINT64_MAX, true);
  s.count(RX_PACKETS, 1, false);
  assert(s.values[RX_PACKETS] == UINT64_MAX);
  s.progress(MESH_RX, WAITING, 0, true, 1);
  assert(!s.tasks[MESH_RX].deadline_ms);
  s.progress(MATRIX, RUNNING, 30000, false, 86400000000ULL);
  assert(s.tasks[MATRIX].deadline_ms == 86400030000ULL);
  assert(s.check_progress(86400030001ULL) == UNKNOWN);
  assert(s.tasks[MATRIX].mode == RECOVERING);
  s.count(HEARTBEATS, 100, false); // Live heartbeat cannot feed the matrix deadline.
  assert(s.check_progress(86400035002ULL) == MATRIX_STALLED);
  s.progress(MATRIX, WAITING, 0, true, 86400035003ULL);
  assert(s.check_progress(86400099999ULL) == UNKNOWN);
  s.progress(MESH_RX, RUNNING, 10000, false, 86400100000ULL);
  assert(s.check_progress(86400110001ULL) == UNKNOWN);
  assert(s.check_progress(86400115002ULL) == MESH_RX_STALLED);
  state heap;
  heap.sample_heap(3000, 3000, 1000);
  heap.sample_heap(3000, 3000, 1000);
  assert(heap.requested_fault == UNKNOWN);
  heap.sample_heap(3000, 3000, 1000);
  assert(heap.requested_fault == CRITICAL_HEAP);
  s.event_count = 0;
  s.next_sequence = 1;
  s.dropped_events = 0;
  for (unsigned i = 0; i < 500; ++i)
    s.record(i * 60000ULL, BOOT, i, 0);
  assert(s.event_count == EVENT_CAPACITY && s.dropped_events == 500 - EVENT_CAPACITY);
  s.record(100000000, RMT_TIMEOUT, 2, 99);
  s.record(100000001, RMT_TIMEOUT, 2, 99);
  bool aggregated = false;
  for (const auto& e : s.errors)
    if (e.id == RMT_TIMEOUT && e.arg0 == 2 && e.arg1 == 99 && e.count == 2)
      aggregated = true;
  assert(aggregated);
  assert(sequence_after(0, UINT32_MAX) && !sequence_after(UINT32_MAX, 0));
  retained_slot slots[2]{};
  const uint8_t payload[] = {1, 2, 3, 4};
  retained_write(slots[0], UINT32_MAX, payload, sizeof(payload));
  retained_write(slots[1], 0, payload, sizeof(payload));
  assert(retained_latest(slots) == 1);
  for (unsigned i = 0; i < 24; ++i) {
    const auto copy = slots[1];
    slots[1].bytes[i] ^= 0x80;
    assert(!retained_valid(slots[1]));
    slots[1] = copy;
  }
  slots[1].bytes[0] = 0; // Torn commit falls back to the other valid slot.
  assert(retained_latest(slots) == 0);
  write_budget budget;
  assert(!budget.claim(599999));
  for (unsigned i = 0; i < 8; ++i) {
    const uint64_t now = 600000ULL + uint64_t(i) * 3600000;
    assert(budget.claim(now));
    assert(!budget.claim(now + 3599999));
  }
  assert(!budget.claim(86400000));
  budget.stable_day(86400000);
  assert(budget.claim(86400000));
  printf("Diagnostics core: long uptime, maintenance guards, saturation, waiting, aggregation, RTC "
         "CRC/torn/wrap, write budget passed; RAM state=%zu RTC=%zu bytes\n",
         sizeof(state), sizeof(slots));
}
