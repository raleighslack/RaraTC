#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "clock_model.h"

// Estimates the master's clock from beacon timestamps. No hardware access: see test/.

#define CS_SHORT_POINTS     48
#define CS_LONG_POINTS      40
#define CS_DELAY_POINTS     16

typedef enum {              // sent over BLE: do not reorder
    SYNC_FREE_RUN = 0,      // follower that has not locked to a master yet
    SYNC_ACQUIRING,
    SYNC_LOCKED,
    SYNC_HOLDOVER,          // lost the master, running on the learned rate
    SYNC_MASTER
} sync_state;

typedef struct {
    int64_t local;
    int64_t net;
} cs_point;

typedef struct {
    sync_state state;
    clock_model model;
    int32_t hold_rate_ppb;                  // best long-term rate, used when the master is lost
    int64_t last_beacon_local;
    int32_t last_offset_us;                 // newest beacon compared with the model before it was used
    uint32_t noise_us;                      // rms scatter of the accepted beacons

    cs_point near[CS_SHORT_POINTS];
    int near_count, near_head;
    cs_point far[CS_LONG_POINTS];
    int far_count, far_head;

    int32_t delay_samples[CS_DELAY_POINTS];
    int delay_count, delay_head;
    int32_t delay_us;                       // fixed radio/driver latency, may be negative
} clock_sync;

void cs_init(clock_sync *cs, const clock_model *start);
// The master's time jumped, or the master was replaced: drop the history.
void cs_restart(clock_sync *cs, bool same_master);
// Master's transmit time of a beacon, and the local time at which it was received.
void cs_add_beacon(clock_sync *cs, int64_t rx_local, int64_t tx_net);
// Local transmit time of our request, and the master's time at which it was received.
void cs_add_delay(clock_sync *cs, int64_t tx_local, int64_t rx_net);
bool cs_delay_known(const clock_sync *cs);
// Call regularly: switches to holdover when the beacons stop.
void cs_poll(clock_sync *cs, int64_t now_local);
