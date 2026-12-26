#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "nvs.h"

// Keeps this box in step with the others in its group over ESP-NOW.
// The time and settings from here on belong to the sync task: BLE only posts requests to it.

esp_err_t sync_start(const box_config *config);
void sync_stop(void);

// `net_us` was the right time when esp_timer showed `local_us`.
// Refused while this box follows a master, whose time would overrule it.
bool sync_request_time(int64_t local_us, int64_t net_us);
bool sync_request_config(const box_config *config);
void sync_get_config(box_config *config);

// True once after the time changed in a way worth storing in the RTC.
bool sync_take_rtc_save(void);
