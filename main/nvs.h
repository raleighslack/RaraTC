#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "nvs_flash.h"
#include "esp_err.h"

typedef enum { ROLE_FOLLOWER = 0, ROLE_MASTER } box_role;

typedef struct {
    uint8_t role;               // box_role
    uint8_t group;              // only boxes with the same number sync to each other
    uint8_t fps;                // fps_mode; a follower uses its master's instead
} box_config;

uint64_t get_serial_no();
esp_err_t set_serial_no(uint64_t serial_number);
esp_err_t nvs_rara_init();
esp_err_t nvs_rara_deinit();

bool config_is_valid(const box_config *config);
void config_load(box_config *config);           // falls back to the defaults
esp_err_t config_save(const box_config *config);
