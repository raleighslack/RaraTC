#include <inttypes.h>
#include <stdio.h>
#include "driver/gpio.h"
#include "esp_idf_version.h"
#include "esp_log.h"
#include "esp_sleep.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "communication.h"
#include "lipo.h"
#include "ltc_output.h"
#include "mcp7940.h"
#include "nvs.h"
#include "sync.h"
#include "timebase.h"

#define USB_WAKE            0
#define LIPO_VOLTAGE        1
#define BTN_INPUT_PIN       3               // high while pressed, also wakes the box up
#define LTC_OUTPUT_PIN      4
#define RTC_INPUT_PIN       5

#define BTN_DEBOUNCE_MS     30
#define BTN_SLEEP_HOLD_US   5000000
#define BATTERY_INTERVAL_S  30

static const char *TAG = "main";
static QueueHandle_t btn_evt_queue;
static const char* BASE58_ALPHABET = "123456789ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz";

static void IRAM_ATTR btn_isr_handler(void* arg) {
    int64_t now = esp_timer_get_time();
    xQueueSendFromISR(btn_evt_queue, &now, NULL);
}

static void go_to_sleep(void) {
    ESP_LOGI(TAG, "Going to sleep");
    sync_stop();
    ble_deinit();
    ltc_output_stop();
    esp_deep_sleep_start();
}

// Hold the button for five seconds and release it to switch off
static void btn_task(void* arg) {
    bool was_down = gpio_get_level(BTN_INPUT_PIN);
    int64_t down_since = -1;                // unknown: the press that woke the box doesn't count
    int64_t edge;
    while (1) {
        if (!xQueueReceive(btn_evt_queue, &edge, portMAX_DELAY)) continue;
        vTaskDelay(pdMS_TO_TICKS(BTN_DEBOUNCE_MS));
        xQueueReset(btn_evt_queue);         // contact bounce
        bool is_down = gpio_get_level(BTN_INPUT_PIN);
        if (is_down == was_down) continue;
        was_down = is_down;
        if (is_down) {
            down_since = edge;
        } else if (down_since >= 0 && edge - down_since >= BTN_SLEEP_HOLD_US) {
            go_to_sleep();
        }
    }
}

// Things that may take a while and must not hold up the sync task
static void housekeeping_task(void* arg) {
    for (int seconds = 0; ; seconds++) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        ltc_output_check();
        if (sync_take_rtc_save()) timebase_save_to_rtc();
        ble_notify_status();
        if (seconds % BATTERY_INTERVAL_S == 0) ble_notify_battery();
    }
}

static void encode_base58(uint64_t value, char *output) {
    char buffer[16];                        // max 11 chars for 64-bit + null
    int i = 0;
    do {
        buffer[i++] = BASE58_ALPHABET[value % 58];
        value /= 58;
    } while (value);
    // Reverse the string into output
    for (int j = 0; j < i; ++j) {
        output[j] = buffer[i - j - 1];
    }
    output[i] = '\0';
}

static void init_time(const box_config *config) {
    // Starts the RTC if it isn't running: 1 Hz square wave output, external clock input
    if (!(get_rtc_register(REG_SECONDS) & 0x80)) {
        ESP_ERROR_CHECK(set_rtc_register(REG_CONTROL, 0x48));
        ESP_ERROR_CHECK(set_rtc_register(REG_SECONDS, 0x80));
    }
    clock_model clk = {0};
    clk.net0 = timebase_from_rtc(&clk.local0);
    ltc_timeline timeline = {.anchor_us = clk.net0, .fps = config->fps};
    timebase_set(&clk, &timeline);
}

void app_main(void)
{
    gpio_config_t btn_conf = {
        .pin_bit_mask = BIT64(BTN_INPUT_PIN),
        .mode = GPIO_MODE_INPUT,
        .intr_type = GPIO_INTR_ANYEDGE,
    };
    ESP_ERROR_CHECK(gpio_config(&btn_conf));
    gpio_config_t rtc_conf = {.pin_bit_mask = BIT64(RTC_INPUT_PIN), .mode = GPIO_MODE_INPUT};
    ESP_ERROR_CHECK(gpio_config(&rtc_conf));

    ESP_ERROR_CHECK(init_rtc());
    ESP_ERROR_CHECK(init_lipo());
    ESP_ERROR_CHECK(nvs_rara_init());
    ESP_ERROR_CHECK(gpio_install_isr_service(ESP_INTR_FLAG_LEVEL1));
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(6, 0, 0)
    ESP_ERROR_CHECK(esp_sleep_enable_gpio_wakeup_on_hp_periph_powerdown(BIT(BTN_INPUT_PIN), ESP_GPIO_WAKEUP_GPIO_HIGH));
#else
    ESP_ERROR_CHECK(esp_deep_sleep_enable_gpio_wakeup(BIT(BTN_INPUT_PIN), ESP_GPIO_WAKEUP_GPIO_HIGH));
#endif

    btn_evt_queue = xQueueCreate(10, sizeof(int64_t));
    xTaskCreate(btn_task, "btn_task", 4096, NULL, 10, NULL);
    ESP_ERROR_CHECK(gpio_isr_handler_add(BTN_INPUT_PIN, btn_isr_handler, NULL));

    box_config config;
    config_load(&config);
    init_time(&config);
    ESP_ERROR_CHECK(ltc_output_start(LTC_OUTPUT_PIN));      // before the radio, see ltc_output.h
    vTaskDelay(pdMS_TO_TICKS(50));
    ESP_ERROR_CHECK(sync_start(&config));

    char serial_base58[16];
    char bt_name[32];
    encode_base58(get_serial_no(), serial_base58);
    snprintf(bt_name, sizeof(bt_name), "RSYNC - %s", serial_base58);
    ESP_LOGI(TAG, "%s", bt_name);
    ESP_ERROR_CHECK(bluetooth_main(bt_name));

    xTaskCreate(housekeeping_task, "housekeeping", 4096, NULL, 5, NULL);
}
