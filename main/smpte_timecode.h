#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "clock_model.h"

#define LTC_BITS_PER_FRAME 80
#define LTC_HALF_BITS_PER_FRAME (LTC_BITS_PER_FRAME * 2)

// Sent over the air and over BLE: do not reorder.
typedef enum {
    FPS_23_976 = 0,
    FPS_24,
    FPS_25,
    FPS_29_97_NDF,
    FPS_29_97_DF,
    FPS_30,
    FPS_COUNT
} fps_mode;

typedef struct {
    uint8_t hour;
    uint8_t minute;
    uint8_t second;
    uint8_t frame;
    bool drop_frame;
} timecode;

// Defines which frame is on air at any instant of shared time. Every box that has the
// same timeline and the same shared clock outputs identical frames.
typedef struct {
    int64_t anchor_us;      // shared time (a whole second) at which timecode equals time of day
    uint8_t fps;            // fps_mode
} ltc_timeline;

// Decides the label and length of each frame so that the output follows shared time.
typedef struct {
    int64_t next_tick;      // local time at which the next frame starts, in RMT ticks
    int64_t next_index;
    bool aligned;
    ltc_timeline timeline;
} ltc_planner;

uint8_t fps_nominal(uint8_t fps);
int64_t ltc_frame_at(const ltc_timeline *tl, int64_t net_us);
int64_t ltc_frame_start_us(const ltc_timeline *tl, int64_t index);
void ltc_frame_label(const ltc_timeline *tl, int64_t index, timecode *tc);

// Bit n of the LTC frame is (bits[n / 8] >> (n % 8)) & 1, in transmission order.
void ltc_encode(const timecode *tc, uint8_t fps, uint8_t bits[10]);

// Plans the next frame. Returns its duration in ticks and fills in its label.
uint32_t ltc_plan_frame(ltc_planner *p, const clock_model *clk, const ltc_timeline *tl,
                        uint32_t ticks_per_us, timecode *tc);
