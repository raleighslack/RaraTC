#include "timebase.h"
#include "civil_time.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mcp7940.h"

static const char *TAG = "timebase";

static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
static DRAM_ATTR clock_model clock_now;
static DRAM_ATTR ltc_timeline timeline = {.fps = FPS_24};
static sync_status status_now;

void timebase_set(const clock_model *clk, const ltc_timeline *tl) {
    portENTER_CRITICAL(&lock);
    clock_now = *clk;
    timeline = *tl;
    portEXIT_CRITICAL(&lock);
}

void timebase_read(clock_model *clk, ltc_timeline *tl) {
    portENTER_CRITICAL(&lock);
    *clk = clock_now;
    *tl = timeline;
    portEXIT_CRITICAL(&lock);
}

void IRAM_ATTR timebase_read_isr(clock_model *clk, ltc_timeline *tl) {
    portENTER_CRITICAL_SAFE(&lock);     // also called from a task when the output starts
    *clk = clock_now;
    *tl = timeline;
    portEXIT_CRITICAL_SAFE(&lock);
}

int64_t timebase_now(void) {
    clock_model clk;
    ltc_timeline tl;
    timebase_read(&clk, &tl);
    return clock_to_net(&clk, esp_timer_get_time());
}

void timebase_timecode(timecode *tc) {
    clock_model clk;
    ltc_timeline tl;
    timebase_read(&clk, &tl);
    int64_t net = clock_to_net(&clk, esp_timer_get_time());
    ltc_frame_label(&tl, ltc_frame_at(&tl, net), tc);
}

void timebase_set_status(const sync_status *status) {
    portENTER_CRITICAL(&lock);
    status_now = *status;
    portEXIT_CRITICAL(&lock);
}

void timebase_get_status(sync_status *status) {
    portENTER_CRITICAL(&lock);
    *status = status_now;
    portEXIT_CRITICAL(&lock);
}

int64_t timebase_from_rtc(int64_t *local_us) {
    civil_time t = {0}, next = {0};
    bool ok = rtc_read_time(&t) == ESP_OK;
    // Catch the moment at which the seconds change
    for (int i = 0; ok && i < 110; i++) {
        vTaskDelay(1);
        ok = rtc_read_time(&next) == ESP_OK;
        *local_us = esp_timer_get_time();
        if (next.second != t.second) break;
    }
    if (!ok || !civil_is_valid(&next)) {
        ESP_LOGW(TAG, "RTC has no valid time, starting from 2025-01-01 00:00:00");
        next = (civil_time){.year = 2025, .month = 1, .day = 1};
        *local_us = esp_timer_get_time();
    }
    return civil_to_us(&next);
}

void timebase_save_to_rtc(void) {
    int64_t next_second = (timebase_now() / 1000000 + 1) * 1000000;
    int64_t wait_ms = (next_second - timebase_now()) / 1000;
    vTaskDelay(pdMS_TO_TICKS(wait_ms));
    civil_time t;
    int64_t now = timebase_now() + 5000;        // the delay may end just before the second
    civil_from_us(now, &t);
    esp_err_t err = set_rtc_date_from_bt(t.year % 100, t.month, t.day, civil_weekday(now),
                                         t.hour, t.minute, t.second);
    if (err != ESP_OK) ESP_LOGW(TAG, "Could not write the RTC");
}
