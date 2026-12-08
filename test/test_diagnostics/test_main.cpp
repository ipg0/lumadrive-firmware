#include <cassert>
#include <map>
#include <string>
#include <thread>
#include <vector>
#include "../../src/diagnostics/diagnostics.cpp"

namespace {
int64_t clock_us = 0;
bool partition_present = false, fail_init = false, fail_set = false, fail_commit = false;
esp_reset_reason_t simulated_reset = ESP_RST_SW;
bool invalid_remote_snapshot = false;
unsigned writes = 0, commits = 0, erases = 0, writable_opens = 0;
uint8_t paired_nodes = 0;
std::map<std::string, std::vector<uint8_t>> flash;
} // namespace
int64_t esp_timer_get_time() { return clock_us; }
uint32_t esp_random() { return 12345; }
esp_reset_reason_t esp_reset_reason() { return simulated_reset; }
void esp_restart() { std::abort(); }
const esp_partition_t* esp_partition_find_first(int, int, const char* label) {
  assert(std::string(label) == "diag_nvs");
  static esp_partition_t part;
  return partition_present ? &part : nullptr;
}
esp_err_t nvs_flash_init_partition(const char* label) {
  assert(std::string(label) == "diag_nvs");
  return fail_init ? ESP_FAIL : ESP_OK;
}
esp_err_t nvs_open_from_partition(const char* label, const char* space, int mode,
                                  nvs_handle_t* handle) {
  assert(std::string(label) == "diag_nvs" && std::string(space) == "incidents");
  if (mode == NVS_READWRITE)
    ++writable_opens;
  *handle = 1;
  return ESP_OK;
}
esp_err_t nvs_set_blob(nvs_handle_t, const char* key, const void* bytes, size_t size) {
  ++writes;
  if (fail_set)
    return ESP_FAIL;
  auto* p = static_cast<const uint8_t*>(bytes);
  flash[key] = {p, p + size};
  return ESP_OK;
}
esp_err_t nvs_commit(nvs_handle_t) {
  ++commits;
  return fail_commit ? ESP_FAIL : ESP_OK;
}
esp_err_t nvs_get_blob(nvs_handle_t, const char* key, void* bytes, size_t* size) {
  const auto found = flash.find(key);
  if (found == flash.end() || *size < found->second.size())
    return ESP_ERR_NVS_NOT_FOUND;
  *size = found->second.size();
  memcpy(bytes, found->second.data(), *size);
  return ESP_OK;
}
esp_err_t nvs_erase_all(nvs_handle_t) {
  ++erases;
  flash.clear();
  return ESP_OK;
}
void nvs_close(nvs_handle_t) {}
global_config::global_config() : _master_node(true) {}
mesh_interop::mesh_interop() {}
mesh_interop::mesh_interop_state_result_t mesh_interop::get_state() {
  mesh_interop_state_result_t result{};
  result.nodes_count = paired_nodes;
  for (uint8_t i = 0; i < paired_nodes; ++i) {
    result.nodes[i].mac[0] = 2;
    result.nodes[i].mac[5] = i + 1;
  }
  return result;
}
bool mesh_interop::slave_node_exists(const uint8_t*) { return true; }
bool mesh_interop::master_node_matches(const uint8_t*) { return true; }
esp_err_t esp_now_send(const uint8_t* mac, const uint8_t* bytes, size_t size) {
  using namespace diagnostics;
  if (size >= 5 && bytes[4] == QUERY) {
    mesh_interop_DiagnosticRequest request = mesh_interop_DiagnosticRequest_init_zero;
    assert(decode(mesh_interop_DiagnosticRequest_fields, request, bytes + 5, size - 5));
    mesh_interop_DiagnosticResponse response = mesh_interop_DiagnosticResponse_init_zero;
    response.request_id = request.request_id;
    response.complete = true;
    if (invalid_remote_snapshot) {
      response.total = response.data.size = 1;
      response.data.bytes[0] = 1;
    }
    packet p{};
    memcpy(p.mac, mac, 6);
    size_t length;
    assert(
        encode(mesh_interop_DiagnosticResponse_fields, response, p.bytes, sizeof(p.bytes), length));
    p.size = length;
    assert(xQueueSend(replies, &p, 0) == pdTRUE);
  }
  return ESP_OK;
}

int main() {
  using namespace diagnostics;
  callbacks.operation_gate = gate_hook;
  live.boot_id = 123;
  driver_hook(0, 3, ESP_FAIL);
  assert(live.drivers[0].errors == 1 && live.drivers[0].timeouts == 0);
  driver_hook(0, 3, ESP_ERR_TIMEOUT);
  assert(live.drivers[0].errors == 2 && live.drivers[0].timeouts == 1);
  count(HEAP_FREE, 50000, true);
  init_storage();
  assert(persistent_status == 1 && writes == 0 && !writable_opens);
  partition_present = true;
  fail_init = true;
  init_storage();
  assert(persistent_status == 2 && !erases && !writable_opens);
  fail_init = false;
  init_storage();
  assert(persistent_status == 0 && !writable_opens);
  clock_us = 100000000000LL;
  for (auto reason : {UNKNOWN, MANUAL, MAINTENANCE, OTA_COMPLETE, CONFIG_CHANGED}) {
    checkpoint(reason);
    persist_pending();
  }
  assert(writes == 0 && commits == 0 && writable_opens == 0);
  pending_incident = (uint32_t(ESP_RST_SW) << 16) | RMT_FAILED;
  incident_boot = 123;
  incident_id = 123;
  previous.boot_id = 123;
  previous.uptime_ms = 900000;
  pending_context = previous;
  clock_us = 600000000;
  fail_set = true;
  persist_pending();
  assert(writes == 1 && commits == 0 && budget.attempts == 1 && persistent_status == 2);
  // Software reboot restores both a pending incident and a charged attempt/cooldown.
  budget = {};
  pending_incident = UNKNOWN;
  load_retained();
  assert(budget.attempts == 1 && pending_incident != UNKNOWN && previous_valid);
  assert(pending_context.uptime_ms == 900000);
  live.boot_id = 999;
  checkpoint();
  load_retained();
  assert(previous.boot_id == 999 && pending_context.boot_id == 123 &&
         pending_context.uptime_ms == 900000);
  fail_set = false;
  init_storage();
  clock_us = 600000000;
  persist_pending();
  assert(writes == 1);
  clock_us = 3600000000LL;
  fail_commit = true;
  persist_pending();
  assert(writes == 2 && commits == 1 && budget.attempts == 2 && persistent_status == 2);
  // A committed/torn write that reads back valid is deduplicated after reboot.
  fail_commit = false;
  init_storage();
  assert(pending_incident == UNKNOWN);
  persist_pending();
  assert(writes == 2);
  incident_sequence = UINT32_MAX;
  auto older = flash.begin()->second;
  write_u32(older.data() + 12, UINT32_MAX);
  write_u32(older.data() + 8, crc32(older.data() + 12, older.size() - 12));
  flash.clear();
  flash["incident_15"] = older;
  pending_incident = (uint32_t(ESP_RST_SW) << 16) | MATRIX_STALLED;
  incident_boot = 124;
  incident_id = 124;
  clock_us = 7200000000LL;
  persist_pending();
  assert(incident_sequence == 0 && writes == 3 && commits == 2);
  have_incident_sequence = false;
  init_storage();
  assert(incident_sequence == 0);
  // Header and payload corruption are ignored; no automatic erase or main-NVS fallback.
  flash["incident_00"][28] ^= 0x80;
  have_incident_sequence = false;
  init_storage();
  assert(incident_sequence == UINT32_MAX && erases == 0);
  std::thread a([] {
    for (unsigned i = 0; i < 20000; ++i)
      count(RX_PACKETS, 1, false);
  });
  std::thread b([] {
    for (unsigned i = 0; i < 20000; ++i)
      count(RX_PACKETS, 1, false);
  });
  a.join();
  b.join();
  assert(live.values[RX_PACKETS] == 40000);
  // Build maximal counters and assert the summary is always a single ESP-NOW frame.
  for (unsigned i = 1; i < MAX_METRIC; ++i)
    count(metric(i), UINT64_MAX, true);
  fill_snapshot(wire_snapshot, true);
  uint8_t encoded[245];
  size_t size = 0;
  assert(encode(mesh_interop_DiagnosticSnapshot_fields, wire_snapshot, encoded, sizeof(encoded),
                size));
  live.master = true;
  const uint8_t node[6] = {2, 0, 0, 0, 0, 1};
  peer_hook(node, PEER_HEARTBEAT, 0);
  peer_hook(node, PEER_ACK, 0);
  mesh_interop_DiagnosticRequest request = mesh_interop_DiagnosticRequest_init_zero;
  request.request_id = 1;
  request.operation = mesh_interop_DiagnosticRequest_Operation_PEERS;
  assert(local_body(request) == mesh_interop_DiagnosticResponse_Status_OK);
  mesh_interop_DiagnosticPeers page = mesh_interop_DiagnosticPeers_init_zero;
  assert(decode(mesh_interop_DiagnosticPeers_fields, page, body, body_size));
  assert(page.peers_count == 1 && page.peers[0].heartbeat_received == 1 &&
         page.peers[0].ack_count == 1);
  assert(!page.peers[0].has_playback_state && !page.peers[0].has_boot_id);
  live.operation_mask = 0;
  assert(gate_hook(OTA, true) && !gate_hook(DIAGNOSTIC_STORAGE, true));
  gate_hook(OTA, false);
  assert(gate_hook(DIAGNOSTIC_STORAGE, true) && !gate_hook(OTA, true));
  gate_hook(DIAGNOSTIC_STORAGE, false);
  live.event_count = 0;
  live.next_sequence = UINT32_MAX;
  live.record(1000, BOOT, 0, 0);
  live.record(1001, BOOT, 0, 0);
  live.record(1002, BOOT, 0, 0);
  collect_events(0);
  assert(wire_events.events_count == 3 && wire_events.events[0].sequence == UINT32_MAX &&
         wire_events.events[1].sequence == 0 && wire_events.events[2].sequence == 1 &&
         wire_events.complete);
  checkpoint(MAINTENANCE);
  load_retained();
  assert(previous.application_reason == MAINTENANCE);
  ++live.boot_id;
  checkpoint();
  load_retained();
  assert(previous.application_reason == UNKNOWN);
  generation = 400;
  checkpoint();
  simulated_reset = ESP_RST_POWERON;
  load_retained();
  assert(retained_latest(retained) == -1 && !previous_valid);
  simulated_reset = ESP_RST_SW;
  checkpoint();
  load_retained();
  assert(previous.boot_id == live.boot_id && generation == 1);
  diagnostic_reject_task = true;
  transport_init();
  assert(!transport_ready && !incoming && !replies && !cache);
  diagnostic_reject_task = false;
  incoming = xQueueCreate(4, sizeof(packet));
  replies = xQueueCreate(2, sizeof(packet));
  request.operation = mesh_interop_DiagnosticRequest_Operation_CLEAR_HISTORY;
  assert(fetch_remote(node, request) && body_size == 0); // Empty success is a valid remote reply.
  invalid_remote_snapshot = true;
  request.operation = mesh_interop_DiagnosticRequest_Operation_FULL;
  assert(!fetch_remote(node, request));
  vQueueDelete(incoming);
  vQueueDelete(replies);
  incoming = replies = nullptr;
  packet stale{};
  stale.ble = true;
  stale.connection = 9;
  stale.generation = 100;
  active_connection = 9;
  connection_generation = 101;
  request.operation = mesh_interop_DiagnosticRequest_Operation_CLEAR_HISTORY;
  memcpy(request.node_mac, global_config::instance().get_mesh_mac(), 6);
  size_t encoded_request;
  assert(encode(mesh_interop_DiagnosticRequest_fields, request, stale.bytes, sizeof(stale.bytes),
                encoded_request));
  stale.size = encoded_request;
  const auto erased_before = erases;
  process(stale);
  assert(erases == erased_before);
  stale.generation = connection_generation;
  process(stale);
  assert(erases == erased_before + 1);
  live.master = true;
  assert(!cache && !cache_capacity && !peer_cache(node, true));
  paired_nodes = 1;
  auto* cached_peer = peer_cache(node, true);
  assert(cached_peer && cache_capacity == 1);
  observe_boot(*cached_peer, 42);
  mesh_interop_DiagnosticSnapshot old_summary = mesh_interop_DiagnosticSnapshot_init_zero;
  old_summary.schema_version = 1;
  old_summary.boot_id = 42;
  size_t summary_size;
  assert(encode(mesh_interop_DiagnosticSnapshot_fields, old_summary, cached_peer->summary,
                sizeof(cached_peer->summary), summary_size));
  cached_peer->summary_size = summary_size;
  cached_peer->received_ms = now_ms() - 1000;
  cached_peer->full_size = 100;
  observe_boot(*cached_peer, 43); // A FULL from a new boot must invalidate both old caches.
  assert(!cached_peer->summary_size && !cached_peer->full_size && cached_peer->previous_size);
  observe_boot(*cached_peer, 43); // Repeated snapshots must preserve the previous boot.
  request.operation = mesh_interop_DiagnosticRequest_Operation_PREVIOUS_SUMMARY;
  memcpy(request.node_mac, node, 6);
  assert(encode(mesh_interop_DiagnosticRequest_fields, request, stale.bytes, sizeof(stale.bytes),
                encoded_request));
  stale.size = encoded_request;
  process(stale);
  mesh_interop_DiagnosticResponse cached_response = mesh_interop_DiagnosticResponse_init_zero;
  assert(
      decode(mesh_interop_DiagnosticResponse_fields, cached_response, ble_reply, ble_reply_size));
  assert(cached_response.cached && cached_response.cache_age_ms == 1000);
  assert(decode(mesh_interop_DiagnosticSnapshot_fields, old_summary, cached_response.data.bytes,
                cached_response.data.size) &&
         old_summary.boot_id == 42);
  paired_nodes = 4;
  diagnostic_free_heap = 17000;
  cached_peer = peer_cache(node, true);
  assert(cached_peer && cache_capacity == 1 && cached_peer->boot_id == 43);
  diagnostic_free_heap = 100000;
  cached_peer = peer_cache(node, true);
  assert(cached_peer && cache_capacity == 4 && cached_peer->boot_id == 43 &&
         cached_peer->previous_size);
  assert(!memcmp(cached_peer->previous_summary, cached_response.data.bytes,
                 cached_peer->previous_size));
  free(cache);
  cache = nullptr;
  cache_capacity = 0;
  pending_incident = (uint32_t(ESP_RST_SW) << 16) | RMT_FAILED;
  incident_boot = incident_id = live.boot_id;
  checkpoint(RMT_FAILED);
  simulated_reset = ESP_RST_TASK_WDT;
  load_retained();
  assert((pending_incident >> 16) == ESP_RST_TASK_WDT && previous.application_reason == UNKNOWN);
  assert(init_transport() == ESP_ERR_INVALID_STATE);
  assert(init(true) == ESP_OK && !incoming && !replies && !transport_ready);
  assert(init_transport() == ESP_OK && incoming && replies && transport_ready && !cache);
  vQueueDelete(incoming);
  vQueueDelete(replies);
  incoming = replies = nullptr;
  printf("Diagnostics backend: absent/full/error, zero ordinary writes, set/commit charges, RTC "
         "limiter, dedup/wrap/CRC, concurrent counters and %zu-byte summary passed.\n",
         size);
}
