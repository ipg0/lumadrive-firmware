#pragma once
#include "../../../test_matrix_runtime/stubs/freertos/queue.h"
inline void vQueueDelete(QueueHandle_t queue) { delete queue; }
