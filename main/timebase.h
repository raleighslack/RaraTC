#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "clock_model.h"
#include "clock_sync.h"
#include "smpte_timecode.h"

// The clock and timeline that everything on this box follows. Only sync.c changes them.

typedef struct {
    sync_state state;
    bool conflict;              // another master is active in our group
    bool delay_known;
    int32_t offset_us;
    uint32_t noise_us;
    int32_t rate_ppb;
    int64_t last_beacon_local;
} sync_status;

void timebase_set(const clock_model *clk, const ltc_timeline *tl);
void timebase_read(clock_model *clk, ltc_timeline *tl);
void timebase_read_isr(clock_model *clk, ltc_timeline *tl);
int64_t timebase_now(void);                 // shared time, us
void timebase_timecode(timecode *tc);

void timebase_set_status(const sync_status *status);
void timebase_get_status(sync_status *status);

// The RTC chip keeps the time of day while the ESP32 is off.
int64_t timebase_from_rtc(int64_t *local_us);       // waits up to a second for the RTC to tick
void timebase_save_to_rtc(void);                    // waits up to a second for a whole second
