#include "master_clock_manager.hpp"
#include "../diagnostics/hooks.hpp"
#include "../global_config/global_config.hpp"
#include <esp_log.h>
#include <esp_random.h>
#include <limits>

namespace {
// Bound untrusted wire values, while allowing years of unequal node uptime.
constexpr int64_t MAX_CLOCK_US = 100LL * 365 * 24 * 60 * 60 * 1000000;
constexpr int64_t SYNC_JITTER_US = 250000;
constexpr int64_t RESYNC_AFTER_US = 5000000;

bool matching_steps(int64_t master_delta, int64_t local_delta) {
  const auto difference =
      master_delta >= local_delta ? master_delta - local_delta : local_delta - master_delta;
  return difference <= SYNC_JITTER_US + local_delta / 1000;
}
} // namespace

master_clock_manager::master_clock_manager()
    : _master_clock_offset_us(0), _last_sync_absolute_time_us(0),
      _session((uint64_t(esp_random()) << 32) | esp_random()), _synchronized(false) {
  if (!_session)
    _session = 1;
  if (global_config::instance().is_master_node())
    diagnostics::set(diagnostics::MASTER_SESSION, _session);
}

uint64_t master_clock_manager::session() {
  std::lock_guard<std::mutex> lock(_clock_mutex);
  return _session;
}

int64_t master_clock_manager::last_sync_at() {
  std::lock_guard<std::mutex> lock(_clock_mutex);
  return _last_sync_absolute_time_us;
}

void master_clock_manager::synchronize(int64_t timestamp_us, int64_t received_at_us,
                                       uint64_t session) {
  std::lock_guard<std::mutex> lock(this->_clock_mutex);

  if (global_config::instance().is_master_node()) {
    ESP_LOGE("master_clock_manager", "Attempt to synchronize master clock on a master node");
    return;
  }

  const int64_t current_time_us = received_at_us ? received_at_us : esp_timer_get_time();
  auto reject = [](uint32_t reason) {
    diagnostics::add(diagnostics::HEARTBEAT_REJECTS);
    diagnostics::set(diagnostics::SYNC_REJECT_REASON, reason);
    diagnostics::record(diagnostics::HEARTBEAT_REJECTED, reason);
  };
  if (!session || timestamp_us <= 0 || timestamp_us > MAX_CLOCK_US || current_time_us < 0 ||
      current_time_us > MAX_CLOCK_US) {
    reject(1);
    return;
  }
  if (session != _session) {
    for (auto retired : _retired_sessions)
      if (retired == session) {
        reject(2);
        return;
      }
    _retired_sessions[_retired_index++ % 4] = _session;
  }
  if (session == _session && timestamp_us <= _last_master_timestamp) {
    ESP_LOGW("master_clock_manager",
             "Received a timestamp that is earlier than the last sync time, "
             "ignoring");
    reject(3);
    return;
  }

  if (_synchronized && session == _session) {
    if (current_time_us < _last_sync_absolute_time_us)
      return;
    const auto local_delta = current_time_us - _last_sync_absolute_time_us;
    const auto master_delta = timestamp_us - _last_master_timestamp;
    // Include 1000 ppm drift for long gaps, without accepting a forged forward jump.
    const auto difference =
        master_delta >= local_delta ? master_delta - local_delta : local_delta - master_delta;
    if (!matching_steps(master_delta, local_delta)) {
      // A late first packet can bias the initial offset. After a contact timeout,
      // allow a bounded correction confirmed by two independently advancing samples.
      const bool confirmed = _candidate_master_timestamp &&
                             timestamp_us > _candidate_master_timestamp &&
                             current_time_us > _candidate_received_at &&
                             matching_steps(timestamp_us - _candidate_master_timestamp,
                                            current_time_us - _candidate_received_at);
      if (local_delta < RESYNC_AFTER_US || difference > RESYNC_AFTER_US || !confirmed) {
        _candidate_master_timestamp = timestamp_us;
        _candidate_received_at = current_time_us;
        reject(4);
        return;
      }
    }
  }

  this->_master_clock_offset_us = timestamp_us - current_time_us;
  this->_synchronized = true;
  this->_last_sync_absolute_time_us = current_time_us;
  _last_master_timestamp = timestamp_us;
  _candidate_master_timestamp = _candidate_received_at = 0;
  if (_session != session) {
    diagnostics::add(diagnostics::SESSION_CHANGES);
    diagnostics::record(diagnostics::SESSION_CHANGED, uint32_t(session), uint32_t(session >> 32));
  }
  _session = session;
  diagnostics::set(diagnostics::MASTER_SESSION, session);
  diagnostics::set(diagnostics::LAST_SYNC_MS, uint64_t(current_time_us) / 1000);
}

int64_t master_clock_manager::get_master_time() { return get_master_time_at(esp_timer_get_time()); }

int64_t master_clock_manager::get_master_time_at(int64_t local_timestamp_us) {
  std::lock_guard<std::mutex> lock(this->_clock_mutex);

  if (global_config::instance().is_master_node() || !this->_synchronized) {
    // master node's own time is the clock
    // if not _synchronized, return local time
    return local_timestamp_us;
  }

  if ((_master_clock_offset_us > 0 &&
       local_timestamp_us > std::numeric_limits<int64_t>::max() - _master_clock_offset_us) ||
      (_master_clock_offset_us < 0 &&
       local_timestamp_us < std::numeric_limits<int64_t>::min() - _master_clock_offset_us))
    return 0;
  int64_t master_time_us = local_timestamp_us + this->_master_clock_offset_us;
  return master_time_us;
}

bool master_clock_manager::is_synchronized() {
  std::lock_guard<std::mutex> lock(this->_clock_mutex);

  if (global_config::instance().is_master_node()) {
    return true; // master node is always _synchronized
  }

  return this->_synchronized;
}
