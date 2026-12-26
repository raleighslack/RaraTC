#include "smpte_timecode.h"
#include "platform_attr.h"

// Everything here is called from the RMT interrupt, which keeps running while the flash
// cache is off. Code must stay in IRAM and tables in DRAM (so no switch statements).

typedef struct {
    int32_t num;            // real frame rate is num / den
    int32_t den;
    uint8_t nominal;        // frames counted per timecode second
    bool drop;
} fps_info;

static DRAM_ATTR const fps_info FPS_TABLE[FPS_COUNT] = {
    [FPS_23_976]    = {24000, 1001, 24, false},
    [FPS_24]        = {24, 1, 24, false},
    [FPS_25]        = {25, 1, 25, false},
    [FPS_29_97_NDF] = {30000, 1001, 30, false},
    [FPS_29_97_DF]  = {30000, 1001, 30, true},
    [FPS_30]        = {30, 1, 30, false},
};

#define US_PER_SEC      1000000LL
#define US_PER_DAY      (86400LL * US_PER_SEC)
#define DF_PER_10MIN    17982       // drop-frame frames in ten minutes
#define DF_PER_MIN      1798        // ...and in a minute that drops two
#define DF_PER_DAY      (DF_PER_10MIN * 144)

static IRAM_ATTR int64_t floor_div(int64_t a, int64_t b) {
    int64_t q = a / b;
    return (q * b > a) ? q - 1 : q;
}

static IRAM_ATTR const fps_info *info_for(uint8_t fps) {
    return &FPS_TABLE[fps < FPS_COUNT ? fps : FPS_24];
}

uint8_t fps_nominal(uint8_t fps) {
    return info_for(fps)->nominal;
}

IRAM_ATTR int64_t ltc_frame_at(const ltc_timeline *tl, int64_t net_us) {
    const fps_info *f = info_for(tl->fps);
    return floor_div((net_us - tl->anchor_us) * f->num, f->den * US_PER_SEC);
}

IRAM_ATTR int64_t ltc_frame_start_us(const ltc_timeline *tl, int64_t index) {
    const fps_info *f = info_for(tl->fps);
    return tl->anchor_us - floor_div(-index * f->den * US_PER_SEC, f->num);     // rounds up
}

IRAM_ATTR void ltc_frame_label(const ltc_timeline *tl, int64_t index, timecode *tc) {
    const fps_info *f = info_for(tl->fps);
    int64_t us_of_day = tl->anchor_us - floor_div(tl->anchor_us, US_PER_DAY) * US_PER_DAY;
    int32_t anchor_sec = (int32_t)(us_of_day / US_PER_SEC);
    int32_t per_day = f->drop ? DF_PER_DAY : f->nominal * 86400;

    // Number of the anchor frame, counted from 00:00:00:00
    int32_t base = anchor_sec * f->nominal;
    if (f->drop) {
        int32_t minutes = anchor_sec / 60;
        if (anchor_sec % 60 == 0 && minutes % 10 != 0) base += 2;               // ;00 and ;01 don't exist
        base -= 2 * (minutes - minutes / 10);
    }

    int64_t total = base + index;
    int32_t n = (int32_t)(total - floor_div(total, per_day) * per_day);

    if (f->drop) {
        int32_t tens = n / DF_PER_10MIN;
        int32_t rest = n % DF_PER_10MIN;
        n += 18 * tens;
        if (rest >= 2) n += 2 * ((rest - 2) / DF_PER_MIN);
    }
    int32_t sec = n / f->nominal;
    tc->frame = n % f->nominal;
    tc->second = sec % 60;
    tc->minute = (sec / 60) % 60;
    tc->hour = sec / 3600;
    tc->drop_frame = f->drop;
}

IRAM_ATTR void ltc_encode(const timecode *tc, uint8_t fps, uint8_t bits[10]) {
    // BCD digits in the low nibble of each byte. User bits (high nibbles) are left at 0.
    bits[0] = tc->frame % 10;
    bits[1] = (tc->frame / 10) | (tc->drop_frame ? 0x04 : 0);                   // bit 10: drop frame
    bits[2] = tc->second % 10;
    bits[3] = tc->second / 10;
    bits[4] = tc->minute % 10;
    bits[5] = tc->minute / 10;
    bits[6] = tc->hour % 10;
    bits[7] = tc->hour / 10;
    bits[8] = 0xFC;                                                             // sync word 0011 1111
    bits[9] = 0xBF;                                                             //           1111 1101

    // The polarity bit keeps the number of zeros even, so every frame starts with the same
    // edge. It is bit 27, except at 25 fps where it is bit 59.
    uint32_t parity = 0;
    for (int i = 0; i < 10; i++) {
        for (uint8_t b = bits[i]; b; b &= b - 1) parity ^= 1;
    }
    if (parity) {
        if (fps == FPS_25) bits[7] |= 0x08;
        else bits[3] |= 0x08;
    }
}

IRAM_ATTR uint32_t ltc_plan_frame(ltc_planner *p, const clock_model *clk, const ltc_timeline *tl,
                                  uint32_t ticks_per_us, timecode *tc) {
    const fps_info *f = info_for(tl->fps);
    int32_t nominal = (int32_t)(f->den * US_PER_SEC * ticks_per_us / f->num);
    int64_t net = clock_to_net(clk, p->next_tick / ticks_per_us);

    bool jump = !p->aligned || tl->anchor_us != p->timeline.anchor_us || tl->fps != p->timeline.fps;
    if (!jump) {
        int64_t error = net - ltc_frame_start_us(tl, p->next_index);
        int32_t half_frame_us = nominal / (int32_t)ticks_per_us / 2;
        jump = error > half_frame_us || error < -half_frame_us;
    }
    int32_t slack = nominal / 200;                          // normal running: steer by at most 0.5%
    if (jump) {
        p->next_index = ltc_frame_at(tl, net + nominal / (int32_t)ticks_per_us / 2);
        p->timeline = *tl;
        p->aligned = true;
        slack = nominal / 2 + ticks_per_us;                 // one odd-length frame, then exactly in step
    }
    ltc_frame_label(tl, p->next_index, tc);

    int64_t end = clock_to_local(clk, ltc_frame_start_us(tl, p->next_index + 1)) * ticks_per_us;
    int64_t duration = end - p->next_tick;
    if (duration > nominal + slack) duration = nominal + slack;
    if (duration < nominal - slack) duration = nominal - slack;

    p->next_index++;
    p->next_tick += duration;
    return (uint32_t)duration;
}
