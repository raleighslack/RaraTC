// Writes the LTC of two simulated boxes as CSV, using the firmware's own encoder.
// make_ltc <fps mode> <offset of B in us> <seconds>
#include <stdio.h>
#include <stdlib.h>
#include "smpte_timecode.h"

#define TICKS 40
typedef struct { double t; int ch, level; } edge;

static int by_time(const void *a, const void *b) {
    double d = ((const edge *)a)->t - ((const edge *)b)->t;
    return d < 0 ? -1 : d > 0;
}

int main(int argc, char **argv) {
    if (argc != 4) return 1;
    int seconds = atoi(argv[3]);
    edge *edges = malloc(sizeof(edge) * 5000 * 2 * (seconds + 2));
    int n = 0;
    ltc_timeline tl = {20000LL * 86400 * 1000000 + 35999LL * 1000000, atoi(argv[1])};
    for (int ch = 0; ch < 2; ch++) {
        double rate = ch ? 1 - 7e-6 : 1 + 9e-6;                 // crystal speed of this box
        clock_model clk = {1000000, tl.anchor_us + 700000 - (ch ? atoi(argv[2]) : 0), ch ? 7000 : -9000};
        ltc_planner p = {.next_tick = 1000000LL * TICKS};
        int level = 0;
        while (p.next_tick < (seconds + 1) * 1000000LL * TICKS) {
            timecode tc;
            uint8_t bits[10];
            int64_t start = p.next_tick;
            uint32_t len = ltc_plan_frame(&p, &clk, &tl, TICKS, &tc);
            ltc_encode(&tc, tl.fps, bits);
            for (int h = 0; h < 160; h++) {
                if (h % 2 && !((bits[h / 16] >> (h / 2 % 8)) & 1)) continue;
                level = !level;
                int64_t tick = start - 1000000LL * TICKS + (uint32_t)(len * h / 160);
                edges[n++] = (edge){tick / (TICKS * 1e6 * rate), ch, level};
            }
        }
    }
    qsort(edges, n, sizeof(edge), by_time);
    int now[2] = {0, 0};
    printf("Time [s],Channel 0,Channel 1\n");
    for (int i = 0; i < n; i++) {
        now[edges[i].ch] = edges[i].level;
        printf("%.9f,%d,%d\n", edges[i].t, now[0], now[1]);
    }
    return 0;
}
