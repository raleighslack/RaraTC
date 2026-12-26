#pragma once
#include "driver/gpio.h"
#include "esp_err.h"

// Starts the LTC signal on `pin`. It then runs without a gap, following timebase_*().
// Needs gpio_install_isr_service(). Call before starting Wi-Fi or BLE, so that nothing
// delays the measurement of the instant at which the signal starts.
esp_err_t ltc_output_start(gpio_num_t pin);
void ltc_output_check(void);         // call about once a second: repairs the signal if it broke
void ltc_output_stop(void);
