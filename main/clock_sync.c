#include "clock_sync.h"
#include <math.h>
#include <string.h>
#include "platform_attr.h"

#define LOCK_POINTS         4
#define MIN_RATE_SPAN_US    8000000LL       // shorter baselines can't measure the rate
#define FAR_INTERVAL_US     15000000LL
#define FAR_MIN_SPAN_US     45000000LL
#define HOLDOVER_AFTER_US   5000000LL
#define STALE_GAP_US        30000000LL
#define MAX_RATE            100e-6          // two crystals can't differ by more than this
#define MIN_REJECT_US       15.0
#define MIN_NOISE_US        5.0
#define UNKNOWN_RATE_SIGMA  10e-6           // typical disagreement between two crystals
#define KNOWN_RATE_SIGMA    1e-6            // how far temperature moves it from the long-term rate
#define MIN_DELAY_SAMPLES   5
#define MAX_DELAY_US        5000

IRAM_ATTR int64_t clock_to_net(const clock_model *m, int64_t local) {
    int64_t d = local - m->local0;
    return m->net0 + d + d * m->rate_ppb / 1000000000LL;
}

IRAM_ATTR int64_t clock_to_local(const clock_model *m, int64_t net) {
    int64_t d = net - m->net0;
    return m->local0 + d - d * m->rate_ppb / (1000000000LL + m->rate_ppb);
}

static double median(double *v, int n) {
    for (int i = 1; i < n; i++) {           // insertion sort, n is small
        double x = v[i];
        int j = i - 1;
        for (; j >= 0 && v[j] > x; j--) v[j + 1] = v[j];
        v[j + 1] = x;
    }
    return (n % 2) ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2;
}

// Fits (net - local) = offset + rate * (local - ref), ignoring outliers.
// `rate` goes in as the expected rate, trusted to within `rate_sigma`: the noisier the points
// and the shorter the time they span, the closer the result stays to it.
static double fit_line(const cs_point *pts, int n, int64_t ref, int64_t base,
                       double rate_sigma, double *rate, double *rms) {
    double x[CS_SHORT_POINTS], y[CS_SHORT_POINTS], work[CS_SHORT_POINTS];
    const double expected = *rate;
    for (int i = 0; i < n; i++) {
        x[i] = (double)(pts[i].local - ref);
        y[i] = (double)(pts[i].net - pts[i].local - base);
    }

    for (int i = 0; i < n; i++) work[i] = y[i] - *rate * x[i];
    double offset = median(work, n);
    *rms = 0;
    for (int pass = 0; pass < 4; pass++) {
        for (int i = 0; i < n; i++) work[i] = fabs(y[i] - offset - *rate * x[i]);
        double limit = 3 * 1.4826 * median(work, n);
        if (limit < MIN_REJECT_US) limit = MIN_REJECT_US;

        double sx = 0, sy = 0, sxx = 0, sxy = 0, see = 0;
        int used = 0;
        for (int i = 0; i < n; i++) {
            double e = y[i] - offset - *rate * x[i];
            if (fabs(e) > limit) continue;
            used++;
            sx += x[i];
            sy += y[i];
            see += e * e;
        }
        if (used < 2) break;
        double mx = sx / used, my = sy / used;
        for (int i = 0; i < n; i++) {
            if (fabs(y[i] - offset - *rate * x[i]) > limit) continue;
            sxx += (x[i] - mx) * (x[i] - mx);
            sxy += (x[i] - mx) * (y[i] - my);
        }
        *rms = sqrt(see / used);
        double noise = *rms > MIN_NOISE_US ? *rms : MIN_NOISE_US;
        double trust = (noise / rate_sigma) * (noise / rate_sigma);
        double r = (sxy + trust * expected) / (sxx + trust);
        *rate = r > MAX_RATE ? MAX_RATE : (r < -MAX_RATE ? -MAX_RATE : r);
        offset = my - *rate * mx;
    }
    return offset;
}

static int64_t span_of(const cs_point *pts, int n) {
    if (n < 2) return 0;
    int64_t lo = pts[0].local, hi = pts[0].local;
    for (int i = 1; i < n; i++) {
        if (pts[i].local < lo) lo = pts[i].local;
        if (pts[i].local > hi) hi = pts[i].local;
    }
    return hi - lo;
}

static void push_point(cs_point *ring, int size, int *count, int *head, int64_t local, int64_t net) {
    ring[*head] = (cs_point){local, net};
    *head = (*head + 1) % size;
    if (*count < size) (*count)++;
}

void cs_init(clock_sync *cs, const clock_model *start) {
    memset(cs, 0, sizeof(*cs));
    cs->model = *start;
    cs->hold_rate_ppb = start->rate_ppb;
}

void cs_restart(clock_sync *cs, bool same_master) {
    cs->near_count = cs->near_head = 0;
    cs->far_count = cs->far_head = 0;
    if (!same_master) {
        cs->hold_rate_ppb = 0;
        cs->delay_count = cs->delay_head = 0;
        cs->delay_us = 0;
    }
    cs->state = SYNC_ACQUIRING;
}

void cs_add_beacon(clock_sync *cs, int64_t rx_local, int64_t tx_net) {
    if (cs->near_count && rx_local - cs->last_beacon_local > STALE_GAP_US) {
        cs->near_count = cs->near_head = 0;
    }
    cs->last_beacon_local = rx_local;
    bool comparable = cs->state == SYNC_LOCKED || cs->state == SYNC_HOLDOVER;
    cs->last_offset_us = comparable ? (int32_t)(tx_net + cs->delay_us - clock_to_net(&cs->model, rx_local)) : 0;
    push_point(cs->near, CS_SHORT_POINTS, &cs->near_count, &cs->near_head, rx_local, tx_net);
    if (cs->near_count < LOCK_POINTS) {
        if (cs->state == SYNC_FREE_RUN) cs->state = SYNC_ACQUIRING;
        return;
    }

    double rate = cs->hold_rate_ppb * 1e-9, rms;
    int64_t base = tx_net - rx_local;
    bool rate_known = span_of(cs->far, cs->far_count) >= FAR_MIN_SPAN_US;
    double offset = fit_line(cs->near, cs->near_count, rx_local, base,
                             rate_known ? KNOWN_RATE_SIGMA : UNKNOWN_RATE_SIGMA, &rate, &rms);
    int64_t net_at_rx = rx_local + base + llround(offset);
    cs->model.local0 = rx_local;
    cs->model.net0 = net_at_rx + cs->delay_us;
    cs->model.rate_ppb = (int32_t)lround(rate * 1e9);
    cs->noise_us = (uint32_t)lround(rms);
    cs->state = SYNC_LOCKED;

    // Smoothed points far apart measure the rate much better than the last few seconds do
    int newest = (cs->far_head + CS_LONG_POINTS - 1) % CS_LONG_POINTS;
    bool settled = span_of(cs->near, cs->near_count) >= MIN_RATE_SPAN_US;
    if (settled && (!cs->far_count || rx_local - cs->far[newest].local >= FAR_INTERVAL_US)) {
        push_point(cs->far, CS_LONG_POINTS, &cs->far_count, &cs->far_head, rx_local, net_at_rx);
    }
    if (span_of(cs->far, cs->far_count) >= FAR_MIN_SPAN_US) {
        double far_rate = rate, far_rms;
        fit_line(cs->far, cs->far_count, rx_local, base, UNKNOWN_RATE_SIGMA, &far_rate, &far_rms);
        cs->hold_rate_ppb = (int32_t)lround(far_rate * 1e9);
    } else if (settled) {
        cs->hold_rate_ppb = cs->model.rate_ppb;
    }
}

// Both directions suffer the same fixed latency (same chip, packet size and data rate), so
// half of the disagreement between them is the latency to correct for.
void cs_add_delay(clock_sync *cs, int64_t tx_local, int64_t rx_net) {
    if (cs->state != SYNC_LOCKED) return;
    int64_t uncorrected = clock_to_net(&cs->model, tx_local) - cs->delay_us;
    int64_t delay = (rx_net - uncorrected) / 2;
    if (delay > MAX_DELAY_US || delay < -MAX_DELAY_US) return;

    cs->delay_samples[cs->delay_head] = (int32_t)delay;
    cs->delay_head = (cs->delay_head + 1) % CS_DELAY_POINTS;
    if (cs->delay_count < CS_DELAY_POINTS) cs->delay_count++;
    if (!cs_delay_known(cs)) return;

    double work[CS_DELAY_POINTS];
    for (int i = 0; i < cs->delay_count; i++) work[i] = cs->delay_samples[i];
    int32_t updated = (int32_t)lround(median(work, cs->delay_count));
    cs->model.net0 += updated - cs->delay_us;
    cs->delay_us = updated;
}

bool cs_delay_known(const clock_sync *cs) {
    return cs->delay_count >= MIN_DELAY_SAMPLES;
}

void cs_poll(clock_sync *cs, int64_t now_local) {
    if (cs->state != SYNC_LOCKED || now_local - cs->last_beacon_local < HOLDOVER_AFTER_US) return;
    cs->model.net0 = clock_to_net(&cs->model, now_local);
    cs->model.local0 = now_local;
    cs->model.rate_ppb = cs->hold_rate_ppb;
    cs->state = SYNC_HOLDOVER;
}
