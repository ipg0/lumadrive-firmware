#pragma once
constexpr int pdPASS = 1;
constexpr unsigned portMAX_DELAY = ~0u;
constexpr unsigned pdMS_TO_TICKS(unsigned milliseconds) { return milliseconds; }
#define portNUM_PROCESSORS 2
