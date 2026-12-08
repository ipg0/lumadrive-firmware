#pragma once
#include "FreeRTOS.h"
using TaskHandle_t = void*;
inline bool diagnostic_reject_task = false;
inline TaskHandle_t xTaskGetCurrentTaskHandle() { return nullptr; }
inline unsigned uxTaskGetStackHighWaterMark(TaskHandle_t) { return 1000; }
inline int xTaskCreate(void (*)(void*), const char*, uint32_t, void*, unsigned, TaskHandle_t*) {
  return diagnostic_reject_task ? pdFALSE : pdPASS;
}
inline void vTaskDelay(TickType_t) {}
inline void xTaskNotifyGive(TaskHandle_t) {}
inline unsigned ulTaskNotifyTake(BaseType_t, TickType_t) { return 0; }
inline void vTaskDelete(TaskHandle_t) {}
