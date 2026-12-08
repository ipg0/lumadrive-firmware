#pragma once
#include <cstddef>
#include <cstdint>
#include <esp_err.h>
#define ESP_NOW_ETH_ALEN 6
#define ESP_NOW_MAX_DATA_LEN 250
constexpr esp_err_t ESP_ERR_ESPNOW_EXIST = 0x3067, ESP_ERR_ESPNOW_NOT_FOUND = 0x3068;
struct esp_now_recv_info_t {
  const uint8_t* src_addr;
  struct radio_control {
    int8_t rssi;
  }* rx_ctrl = nullptr;
};
struct esp_now_peer_info_t {
  uint8_t peer_addr[6];
  uint8_t channel;
  bool encrypt;
};
esp_err_t esp_now_init();
esp_err_t esp_now_register_recv_cb(void (*)(const esp_now_recv_info_t*, const uint8_t*, int));
struct esp_now_send_info_t {};
enum esp_now_send_status_t { ESP_NOW_SEND_SUCCESS, ESP_NOW_SEND_FAIL };
inline esp_err_t esp_now_register_send_cb(void (*)(const esp_now_send_info_t*,
                                                   esp_now_send_status_t)) {
  return ESP_OK;
}
esp_err_t esp_now_add_peer(const esp_now_peer_info_t*);
esp_err_t esp_now_del_peer(const uint8_t*);
bool esp_now_is_peer_exist(const uint8_t*);
esp_err_t esp_now_send(const uint8_t*, const uint8_t*, size_t);
esp_err_t esp_now_set_wake_window(uint16_t);
