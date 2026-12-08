#pragma once
constexpr int ESP_PARTITION_TYPE_DATA = 1, ESP_PARTITION_SUBTYPE_DATA_NVS = 2;
struct esp_partition_t {};
const esp_partition_t* esp_partition_find_first(int, int, const char*);
