#pragma once
// Lets the timing maths compile both for the ESP32 and for the tests on a PC (see test/).
#ifdef ESP_PLATFORM
#include "esp_attr.h"
#else
#define IRAM_ATTR
#define DRAM_ATTR
#endif
