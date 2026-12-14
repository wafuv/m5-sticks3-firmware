#pragma once

#include <esp_partition.h>

inline const char* customSettingsPartition() {
    static const auto* partition = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_NVS, "custom_nvs");
    return partition ? partition->label : nullptr;
}
