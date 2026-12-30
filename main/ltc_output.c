#include "ltc_output.h"
#include <inttypes.h>
#include "driver/rmt_tx.h"
#include "esp_attr.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "smpte_timecode.h"
#include "timebase.h"

// The RMT hardware times every edge from the 40 MHz crystal, the same crystal that drives
// esp_timer. Counting the ticks sent so far therefore gives the exact local time of each
// future edge. The refill interrupt has about 25 ms of slack.
#define TICKS_PER_US    40
#define MEM_SYMBOLS     96          // both TX memory blocks of the ESP32-C3

static const char *TAG = "ltc";

static rmt_channel_handle_t channel;
static rmt_encoder_handle_t encoder;
static gpio_num_t out_pin;

static volatile bool underrun;
static volatile int32_t underrun_late_us;
static volatile int32_t timing_error_us;
static volatile uint32_t refills;
static volatile bool origin_known;
static volatile int64_t origin_us;  // esp_timer time of the first edge

// Only touched by the encoder callback
static DRAM_ATTR ltc_planner planner;
static DRAM_ATTR int64_t ticks_sent;
static DRAM_ATTR uint8_t frame_bits[10];
static DRAM_ATTR uint32_t frame_ticks;
static DRAM_ATTR uint32_t bit_index = LTC_BITS_PER_FRAME;
static DRAM_ATTR bool level;
static DRAM_ATTR int64_t previous_end_us;

static void IRAM_ATTR next_frame(void) {
    clock_model clk;
    ltc_timeline tl;
    timecode tc;
    timebase_read_isr(&clk, &tl);

    if (origin_known) {
        if (!planner.aligned) planner.next_tick = origin_us * TICKS_PER_US + ticks_sent;
        frame_ticks = ltc_plan_frame(&planner, &clk, &tl, TICKS_PER_US, &tc);
    } else {
        // Only while the first buffer is filled, before the signal has started
        tc = (timecode){0};
        frame_ticks = 1000000 / 25 * TICKS_PER_US;
    }
    ltc_encode(&tc, tl.fps, frame_bits);
    ticks_sent += frame_ticks;
    bit_index = 0;
}

static size_t IRAM_ATTR encode_ltc(const void *data, size_t size, size_t written, size_t free,
                                   rmt_symbol_word_t *symbols, bool *done, void *arg) {
    if (origin_known) {
        // If everything written so far has already gone out, the hardware has repeated old
        // bits and ticks_sent is no longer right. ltc_output_check() then starts afresh.
        int64_t end = ticks_sent - frame_ticks + frame_ticks * bit_index / LTC_BITS_PER_FRAME;
        int64_t now = esp_timer_get_time() - origin_us;
        // Each refill comes when the hardware has just finished what was there before the last one
        if (++refills > 1) timing_error_us = now - previous_end_us;
        previous_end_us = end / TICKS_PER_US;
        if (now > previous_end_us && !underrun) {
            underrun_late_us = now - previous_end_us;
            underrun = true;
        }
    }
    for (size_t i = 0; i < free; i++) {
        if (bit_index >= LTC_BITS_PER_FRAME) next_frame();
        // Spread the rounding over the frame, so its 160 half bits add up exactly
        uint32_t half = bit_index * 2;
        uint32_t t0 = frame_ticks * half / LTC_HALF_BITS_PER_FRAME;
        uint32_t t1 = frame_ticks * (half + 1) / LTC_HALF_BITS_PER_FRAME;
        uint32_t t2 = frame_ticks * (half + 2) / LTC_HALF_BITS_PER_FRAME;
        bool one = (frame_bits[bit_index / 8] >> (bit_index % 8)) & 1;

        level = !level;                     // every bit starts with an edge
        rmt_symbol_word_t symbol = {.level0 = level, .duration0 = t1 - t0};
        if (one) level = !level;            // a one has another edge in the middle
        symbol.level1 = level;
        symbol.duration1 = t2 - t1;
        // This is the RMT's own memory, which only takes whole words. Setting the fields in
        // place would make the compiler write halves.
        *(volatile uint32_t *)&symbols[i].val = symbol.val;
        bit_index++;
    }
    return free;                            // never "done": the signal is endless
}

static void IRAM_ATTR first_edge_isr(void *arg) {
    int64_t now = esp_timer_get_time();
    gpio_intr_disable(out_pin);
    if (!origin_known) {
        origin_us = now;
        origin_known = true;
    }
}

static esp_err_t start_signal(void) {
    origin_known = false;
    underrun = false;
    refills = 0;
    timing_error_us = 0;
    planner = (ltc_planner){0};
    ticks_sent = 0;
    frame_ticks = 0;
    bit_index = LTC_BITS_PER_FRAME;
    level = false;
    ESP_RETURN_ON_ERROR(rmt_enable(channel), TAG, "RMT enable");
    ESP_RETURN_ON_ERROR(gpio_intr_enable(out_pin), TAG, "edge interrupt");
    static DRAM_ATTR const uint8_t unused = 0;     // the driver insists on a payload, in RAM
    rmt_transmit_config_t transmit_config = {.loop_count = 0};
    return rmt_transmit(channel, encoder, &unused, sizeof(unused), &transmit_config);
}

esp_err_t ltc_output_start(gpio_num_t pin) {
    out_pin = pin;
    rmt_tx_channel_config_t channel_config = {
        .gpio_num = pin,
        .clk_src = RMT_CLK_SRC_XTAL,
        .resolution_hz = TICKS_PER_US * 1000000,
        .mem_block_symbols = MEM_SYMBOLS,
        .trans_queue_depth = 1,
    };
    ESP_RETURN_ON_ERROR(rmt_new_tx_channel(&channel_config, &channel), TAG, "RMT channel");
    rmt_simple_encoder_config_t encoder_config = {.callback = encode_ltc, .min_chunk_size = 8};
    ESP_RETURN_ON_ERROR(rmt_new_simple_encoder(&encoder_config, &encoder), TAG, "RMT encoder");

    ESP_RETURN_ON_ERROR(gpio_input_enable(pin), TAG, "loopback");     // for first_edge_isr()
    ESP_RETURN_ON_ERROR(gpio_set_intr_type(pin, GPIO_INTR_POSEDGE), TAG, "edge interrupt");
    ESP_RETURN_ON_ERROR(gpio_isr_handler_add(pin, first_edge_isr, NULL), TAG, "edge interrupt");
    return start_signal();
}

void ltc_output_check(void) {
    static int seconds;
    if (!underrun) {
        // The error should stay the same, well below a millisecond
        if (++seconds % 5 == 0) {
            ESP_LOGI(TAG, "Output running, %" PRIu32 " refills, hardware is %" PRId32 " us behind the plan",
                     refills, timing_error_us);
        }
        return;
    }
    ESP_LOGE(TAG, "The signal was interrupted, restarting it (refill %" PRIu32 ", %" PRId32 " us too late)",
             refills, underrun_late_us);
    rmt_disable(channel);
    ESP_ERROR_CHECK_WITHOUT_ABORT(start_signal());
}

void ltc_output_stop(void) {
    if (channel) rmt_disable(channel);
}
