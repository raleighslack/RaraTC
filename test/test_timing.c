// PC tests for the timing code. Run with test/run.sh
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "civil_time.h"
#include "clock_sync.h"
#include "smpte_timecode.h"

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
#define TICKS 40

static double uniform(void) { return (rand() + 0.5) / (RAND_MAX + 1.0); }
static double expo(double mean) { return -mean * log(uniform()); }

static int bit(const uint8_t b[10], int n) { return (b[n / 8] >> (n % 8)) & 1; }

static void test_civil(void) {
    civil_time t = {2026, 12, 26, 4, 5, 6}, r;
    int64_t us = civil_to_us(&t);
    CHECK(us == 1798257906LL * 1000000, "epoch %lld", (long long)us);
    CHECK(civil_weekday(us) == 7, "26 Dec 2026 is a Saturday, got %d", civil_weekday(us));
    for (int64_t s = 946684800; s < 4102444800LL; s += 86400 * 3 + 4567) {
        civil_from_us(s * 1000000, &r);
        CHECK(civil_is_valid(&r) && civil_to_us(&r) == s * 1000000, "round trip %lld", (long long)s);
    }
    CHECK(!civil_is_valid(&(civil_time){2026, 2, 29, 0, 0, 0}), "29 Feb 2026");
    CHECK(civil_is_valid(&(civil_time){2028, 2, 29, 0, 0, 0}), "29 Feb 2028");
}

static int64_t tod_us(int h, int m, int s) { return 20000LL * 86400 * 1000000 + (h * 3600LL + m * 60 + s) * 1000000; }

static void expect(const ltc_timeline *tl, int64_t idx, int h, int m, int s, int f) {
    timecode tc;
    ltc_frame_label(tl, idx, &tc);
    CHECK(tc.hour == h && tc.minute == m && tc.second == s && tc.frame == f,
          "fps %d idx %lld: got %02d:%02d:%02d:%02d want %02d:%02d:%02d:%02d", tl->fps, (long long)idx,
          tc.hour, tc.minute, tc.second, tc.frame, h, m, s, f);
}

static void test_labels(void) {
    ltc_timeline tl = {tod_us(23, 59, 59), FPS_24};
    expect(&tl, 23, 23, 59, 59, 23);
    expect(&tl, 24, 0, 0, 0, 0);
    expect(&tl, -1, 23, 59, 58, 23);
    tl = (ltc_timeline){tod_us(0, 0, 0), FPS_29_97_DF};
    expect(&tl, 1799, 0, 0, 59, 29);
    expect(&tl, 1800, 0, 1, 0, 2);
    expect(&tl, 17981, 0, 9, 59, 29);
    expect(&tl, 17982, 0, 10, 0, 0);
    expect(&tl, 2589407, 23, 59, 59, 29);
    expect(&tl, 2589408, 0, 0, 0, 0);
    for (int s = 0; s < 86400; s += 7) {
        tl.anchor_us = tod_us(0, 0, 0) + s * 1000000LL;
        int skipped = s % 60 == 0 && (s / 60) % 10 != 0;
        expect(&tl, 0, s / 3600, s / 60 % 60, s % 60, skipped ? 2 : 0);
    }
    for (uint8_t fps = 0; fps < FPS_COUNT; fps++) {
        tl = (ltc_timeline){tod_us(13, 14, 15), fps};
        for (int64_t k = -100000; k < 5000000; k += 997) {
            int64_t s = ltc_frame_start_us(&tl, k);
            CHECK(ltc_frame_at(&tl, s) == k && ltc_frame_at(&tl, s - 1) == k - 1, "fps %d k %lld", fps, (long long)k);
        }
    }
}

static void test_bits(void) {
    static const char sync[] = "0011111111111101";
    uint8_t b[10];
    for (uint8_t fps = 0; fps < FPS_COUNT; fps++) {
        for (int i = 0; i < 86400; i += 11) {
            timecode tc = {i / 3600, i / 60 % 60, i % 60, i % fps_nominal(fps), fps == FPS_29_97_DF};
            ltc_encode(&tc, fps, b);
            int zeros = 0;
            for (int n = 0; n < 80; n++) zeros += !bit(b, n);
            CHECK(zeros % 2 == 0, "parity");
            for (int n = 0; n < 16; n++) CHECK(bit(b, 64 + n) == sync[n] - '0', "sync word bit %d", n);
            #define F(at, len) ((b[(at) / 8] >> ((at) % 8)) & ((1 << (len)) - 1))
            CHECK(F(0, 4) + 10 * F(8, 2) == tc.frame && F(16, 4) + 10 * F(24, 3) == tc.second &&
                  F(32, 4) + 10 * F(40, 3) == tc.minute && F(48, 4) + 10 * F(56, 2) == tc.hour, "fields");
            CHECK(bit(b, 10) == tc.drop_frame, "drop flag");
            CHECK(!bit(b, 28) && !bit(b, 11) && !bit(b, 43) && !bit(b, 58), "reserved bits");
        }
    }
}

// Frames must be continuous, correctly labelled and of the right length for hours, even
// though the crystal is off, and must land on the shared frame boundaries.
static void test_planner(void) {
    for (uint8_t fps = 0; fps < FPS_COUNT; fps++) {
        ltc_timeline tl = {tod_us(23, 0, 0), fps};
        clock_model clk = {5000000, tod_us(23, 0, 3) + 123456, 18000};
        ltc_planner p = {.next_tick = 5000000LL * TICKS};
        timecode tc, want;
        for (int i = 0; i < 400000; i++) {
            int64_t start = p.next_tick;
            uint32_t d = ltc_plan_frame(&p, &clk, &tl, TICKS, &tc);
            CHECK(d / 160 + 1 < 32768, "half bit too long for the RMT");
            if (i == 0) continue;
            ltc_frame_label(&tl, p.next_index - 1, &want);
            int64_t err = clock_to_net(&clk, start / TICKS) - ltc_frame_start_us(&tl, p.next_index - 1);
            CHECK(llabs(err) <= 2, "fps %d frame %d off by %lld us", fps, i, (long long)err);
            CHECK(!memcmp(&tc, &want, sizeof tc), "label");
            if (failures > 20) return;
        }
        // A small correction is steered in without repeating or skipping a frame
        clk.net0 += 3000;
        int64_t before = p.next_index;
        for (int i = 0; i < 200; i++) ltc_plan_frame(&p, &clk, &tl, TICKS, &tc);
        CHECK(p.next_index == before + 200, "steering skipped a frame");
        int64_t err = clock_to_net(&clk, p.next_tick / TICKS) - ltc_frame_start_us(&tl, p.next_index);
        CHECK(llabs(err) <= 2, "steering left %lld us", (long long)err);
    }
}

typedef struct { double max_early, rms, max_late, hold5, hold30; } sim_result;

// True time in seconds; each box has its own crystal error, slow temperature drift and start time.
static double local_us(double t, double ppm, double wobble, double start) {
    double w = 2 * M_PI / 1800;
    return start + t * 1e6 * (1 + ppm * 1e-6) + wobble * (1 - cos(w * t)) / w;
}

static sim_result simulate(unsigned seed, double jitter, double spike_chance, double loss) {
    srand(seed);
    double mp = 20 * uniform() - 10, fp = 20 * uniform() - 10;
    double mw = 0.4 * uniform(), fw = -0.4 * uniform();
    double ms = 1e6, fs = 7.7e6;
    clock_model master = {0, tod_us(10, 0, 0), 0}, start = {0, tod_us(9, 0, 0), 0};
    clock_sync cs;
    cs_init(&cs, &start);
    sim_result r = {0};
    double sum = 0;
    int n = 0;
    #define M(t) ((int64_t)local_us(t, mp, mw, ms))
    #define L(t) ((int64_t)local_us(t, fp, fw, fs))
    #define TXCB (350e-6 + (expo(jitter) + (uniform() < spike_chance ? 3000 * uniform() : 0)) * 1e-6)
    #define RXTS (80e-6 + 2e-6 * uniform())
    #define ERR(t) ((double)(clock_to_net(&cs.model, L(t)) - clock_to_net(&master, M(t))))
    for (int i = 0; i < 2400; i++) {                        // 20 minutes of beacons
        double t = i * 0.5;
        if (uniform() >= loss) {
            cs_add_beacon(&cs, L(t + RXTS), clock_to_net(&master, M(t + TXCB)));
        }
        if (cs.state == SYNC_LOCKED && i % (cs_delay_known(&cs) ? 8 : 2) == 0 && uniform() >= loss) {
            cs_add_delay(&cs, L(t + 0.2 + TXCB), clock_to_net(&master, M(t + 0.2 + RXTS)));
        }
        cs_poll(&cs, L(t + 0.4));
        double e = fabs(ERR(t + 0.4));
        if (t > 10 && t < 60 && e > r.max_early) r.max_early = e;
        if (t >= 60) {
            if (e > r.max_late) r.max_late = e;
            sum += e * e;
            n++;
        }
    }
    r.rms = sqrt(sum / n);
    CHECK(cs.state == SYNC_LOCKED, "not locked");
    for (double t = 1200; t <= 3000; t += 1) {              // master switched off
        cs_poll(&cs, L(t));
        if (t == 1500) r.hold5 = fabs(ERR(t));
    }
    r.hold30 = fabs(ERR(3000));
    CHECK(cs.state == SYNC_HOLDOVER, "not in holdover");
    return r;
}

static void report(const char *name, double jitter, double spikes, double loss, double limit_us) {
    sim_result w = {0};
    for (unsigned s = 1; s <= 40; s++) {
        sim_result r = simulate(s, jitter, spikes, loss);
        w.max_early = fmax(w.max_early, r.max_early);
        w.max_late = fmax(w.max_late, r.max_late);
        w.rms = fmax(w.rms, r.rms);
        w.hold5 = fmax(w.hold5, r.hold5);
        w.hold30 = fmax(w.hold30, r.hold30);
    }
    printf("  %-28s worst of 40: 10-60s %4.0f us | later %4.0f us (rms %3.0f) | master gone 5 min %4.0f us, 30 min %5.0f us\n",
           name, w.max_early, w.max_late, w.rms, w.hold5, w.hold30);
    CHECK(w.max_late < limit_us, "%s: %f", name, w.max_late);
}

static void test_restart(void) {
    clock_model start = {0, 0, 0};
    clock_sync cs;
    cs_init(&cs, &start);
    for (int i = 0; i < 100; i++) cs_add_beacon(&cs, i * 500000LL, i * 500000LL + i * 5 + 1000000);
    CHECK(abs(cs.model.rate_ppb - 10000) < 50, "rate %d", (int)cs.model.rate_ppb);
    cs_restart(&cs, true);                                  // the time was set on the master
    for (int i = 100; i < 104; i++) cs_add_beacon(&cs, i * 500000LL, i * 500000LL + i * 5 + 3600000000LL);
    int64_t e = clock_to_net(&cs.model, 52000000) - (52000000 + 520 + 3600000000LL);
    CHECK(cs.state == SYNC_LOCKED && llabs(e) < 5, "after a time change: off by %lld us", (long long)e);
}

int main(void) {
    test_civil();
    test_labels();
    test_bits();
    test_planner();
    test_restart();
    printf("Simulated follower error:\n");
    report("quiet radio", 15, 0.0, 0.02, 100);
    report("BLE active, 10% loss", 60, 0.10, 0.10, 200);
    report("very busy, 40% loss", 150, 0.25, 0.40, 1000);
    printf(failures ? "%d FAILURES\n" : "All timing tests passed\n", failures);
    return failures != 0;
}
