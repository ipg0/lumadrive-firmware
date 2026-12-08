#pragma once
#include <freertos/FreeRTOS.h>
int xTaskCreate(void (*callback)(void*), const char*, uint32_t, void*, unsigned, void*);
void vTaskDelay(TickType_t ticks);
