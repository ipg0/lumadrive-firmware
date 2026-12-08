#include "mesh_interop_frame_heartbeat_reply.hpp"
#include "../../../diagnostics/hooks.hpp"
#include "mesh_interop_frame_heartbeat.hpp"
#include "../../mesh_interop.hpp"
#include "global_config/global_config.hpp"
#include <esp_log.h>

void mesh_interop_frame<mesh_interop_frame_type::HEARTBEAT_REPLY>::apply_payload(
    const uint8_t* payload, size_t payload_size) {
  if (payload_size != sizeof(_heartbeat_frame_id)) {
    ESP_LOGE(TAG, "Invalid payload size for HEARTBEAT_REPLY frame: %zu", payload_size);
    _heartbeat_frame_id = 0;
    return;
  }
  memcpy(&_heartbeat_frame_id, payload, sizeof(_heartbeat_frame_id));
}

mesh_interop_frame_base::serialized_frame_t*
mesh_interop_frame<mesh_interop_frame_type::HEARTBEAT_REPLY>::serialize_payload() const {
  const size_t payload_size = sizeof(_heartbeat_frame_id);
  auto* frame =
      reinterpret_cast<serialized_frame_t*>(new uint8_t[sizeof(serialized_frame_t) + payload_size]);
  frame->frame_id = this->frame_id;
  frame->magic = mesh_interop::MESH_INTEROP_FRAME_MAGIC;
  frame->frame_type = static_cast<uint8_t>(this->type());
  frame->payload_size = sizeof(_heartbeat_frame_id);
  memcpy(frame->payload, &_heartbeat_frame_id, sizeof(_heartbeat_frame_id));
  return frame;
}

mesh_interop_frame<mesh_interop_frame_type::HEARTBEAT_REPLY>::mesh_interop_frame(
    const mesh_interop_frame<mesh_interop_frame_type::HEARTBEAT>* heartbeat_frame)
    : mesh_interop_frame_base(heartbeat_frame->mac) {
  _heartbeat_frame_id = heartbeat_frame->frame_id;
}

esp_err_t mesh_interop_frame<mesh_interop_frame_type::HEARTBEAT_REPLY>::handle() const {
  if (!global_config::instance().is_master_node()) {
    ESP_LOGI(TAG, "Received HEARTBEAT_REPLY frame on slave node or in "
                  "discovery mode, ignoring");
    return ESP_OK;
  }
  const auto error = mesh_interop::instance().sync_slave_node(mac);
  if (error == ESP_OK) {
    diagnostics::add(diagnostics::HEARTBEATS);
    diagnostics::set(diagnostics::LAST_HEARTBEAT_MS, uint64_t(received_at_us) / 1000);
  }
  return error;
}
