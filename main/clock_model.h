#pragma once
#include <stdint.h>

// Straight-line relation between this box's esp_timer and the shared time, both in us.
typedef struct {
    int64_t local0;
    int64_t net0;
    int32_t rate_ppb;       // how much faster shared time runs than the local crystal
} clock_model;

int64_t clock_to_net(const clock_model *m, int64_t local);
int64_t clock_to_local(const clock_model *m, int64_t net);
