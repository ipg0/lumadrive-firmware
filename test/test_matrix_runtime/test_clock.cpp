#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
#include "master_clock_manager/master_clock_manager.hpp"
#include "global_config/global_config.hpp"
#pragma GCC diagnostic pop
#include <cassert>
#include <cstdio>

int64_t now = 500;
int64_t esp_timer_get_time() { return now; }
uint32_t esp_random() { return 100; }
global_config::global_config() : _master_node(false) {}
// Exercise the clock through its existing heartbeat friend interface.
template <> class mesh_interop_frame<mesh_interop_frame_type::HEARTBEAT> {
public:
  static void receive(int64_t timestamp, int64_t arrival, uint64_t session) {
    master_clock_manager::instance().synchronize(timestamp, arrival, session);
  }
};
int main() {
  auto& clock = master_clock_manager::instance();
  using heartbeat = mesh_interop_frame<mesh_interop_frame_type::HEARTBEAT>;
  assert(!clock.is_synchronized());
  assert(clock.get_master_time() == 500);
  heartbeat::receive(1000000, 500, 10);
  now = 600;
  assert(clock.get_master_time() == 1000100);
  assert(clock.get_master_time_at(550) == 1000050); // Queued ISR capture retains its time.
  assert(clock.is_synchronized() && clock.session() == 10);
  heartbeat::receive(990000, 600, 10); // Older master time, despite newer local arrival.
  assert(clock.get_master_time() == 1000100);
  heartbeat::receive(1000, 600, 20); // Master reboot begins a new time domain.
  assert(clock.session() == 20 && clock.get_master_time() == 1000);
  heartbeat::receive(2000000, 700, 10); // Delayed packet from the retired boot.
  assert(clock.session() == 20 && clock.get_master_time() == 1000);
  now = 800;
  heartbeat::receive(2000, 750, 20);
  assert(clock.get_master_time() == 2050); // Queueing latency does not bias the offset.
  assert(clock.get_master_time_at(775) == 2025);
  now = 900;
  heartbeat::receive(14LL * 24 * 60 * 60 * 1000000, now, 20);
  assert(clock.last_sync_at() == 750 && clock.session() == 20);
  heartbeat::receive(INT64_MAX, now, 30);
  heartbeat::receive(3000, -1, 30);
  assert(clock.last_sync_at() == 750 && clock.session() == 20);
  assert(clock.get_master_time_at(INT64_MAX) == 0); // Checked addition, no signed overflow.
  heartbeat::receive(2150, now, 20);
  assert(clock.last_sync_at() == now); // Rejected jump did not poison the stream.
  now = 7LL * 24 * 60 * 60 * 1000000;
  heartbeat::receive(1000000, now, 40);
  assert(clock.get_master_time() == 1000000 && clock.session() == 40);
  assert(clock.get_master_time_at(INT64_MIN) == 0); // Checked negative offset.
  now += 10LL * 60 * 60 * 1000000;
  heartbeat::receive(1000000 + 10LL * 60 * 60 * 1000000, now, 40);
  assert(clock.last_sync_at() == now); // Long gaps and unequal uptime remain valid.
  heartbeat::receive(1000000, now, 50);
  now += 1000000;
  heartbeat::receive(2500000, now, 50); // A 500 ms initial latency correction is an outlier.
  assert(clock.last_sync_at() == now - 1000000);
  now += 5000000;
  heartbeat::receive(7500000, now, 50);
  assert(clock.last_sync_at() == now && clock.get_master_time() == 7500000);
  std::puts(
      "Clock: initialization, timestamp ordering, boot fencing, and receive-time sync passed.");
}
