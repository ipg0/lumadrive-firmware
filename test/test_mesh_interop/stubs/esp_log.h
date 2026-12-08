#pragma once
#include <cassert>
#include <esp_err.h>
template <typename... arguments> inline void fake_log(const arguments&...) {}
inline const char* esp_err_to_name(esp_err_t) { return "stub"; }
#define ESP_LOGI(...) fake_log(__VA_ARGS__)
#define ESP_LOGW(...) fake_log(__VA_ARGS__)
#define ESP_LOGE(...) fake_log(__VA_ARGS__)
#define ESP_LOGD(...) fake_log(__VA_ARGS__)
#define ESP_LOGV(...) fake_log(__VA_ARGS__)
#define ESP_EARLY_LOGW(...) fake_log(__VA_ARGS__)
#define ESP_ERROR_CHECK(value) assert((value) == ESP_OK)
