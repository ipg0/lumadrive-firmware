#pragma once
#include <cstddef>
#include <esp_err.h>
constexpr int UART_NUM_0 = 0;
inline int uart_read_bytes(int, void*, size_t, uint32_t) { return 0; }
inline bool uart_is_driver_installed(int) { return true; }
inline esp_err_t uart_driver_install(int, int, int, int, void*, int) { return ESP_OK; }
