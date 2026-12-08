#pragma once
#include <esp_err.h>
using wifi_second_chan_t = int;
inline esp_err_t esp_wifi_get_channel(uint8_t* channel, wifi_second_chan_t*) {
  *channel = 6;
  return ESP_OK;
}
