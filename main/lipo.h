#pragma once
#include "esp_err.h"

esp_err_t init_lipo(void);
float get_lipo_voltage(void);
int get_lipo_percent(void);
