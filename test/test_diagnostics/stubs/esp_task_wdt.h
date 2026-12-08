#pragma once
#include <esp_err.h>
using esp_task_wdt_user_handle_t = void*;
inline esp_err_t esp_task_wdt_add_user(const char*, esp_task_wdt_user_handle_t*) { return ESP_OK; }
inline esp_err_t esp_task_wdt_delete_user(esp_task_wdt_user_handle_t) { return ESP_OK; }
inline esp_err_t esp_task_wdt_reset_user(esp_task_wdt_user_handle_t) { return ESP_OK; }
