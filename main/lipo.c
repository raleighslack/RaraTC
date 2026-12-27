#include "lipo.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_check.h"

#define LIPO_CHANNEL    ADC_CHANNEL_1       // GPIO 1, behind a divider that halves the voltage

static const char *TAG = "lipo";
static adc_oneshot_unit_handle_t adc;
static adc_cali_handle_t calibration;

esp_err_t init_lipo(void) {
    adc_oneshot_unit_init_cfg_t unit_config = {.unit_id = ADC_UNIT_1};
    ESP_RETURN_ON_ERROR(adc_oneshot_new_unit(&unit_config, &adc), TAG, "ADC unit");
    adc_oneshot_chan_cfg_t channel_config = {.atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_12};
    ESP_RETURN_ON_ERROR(adc_oneshot_config_channel(adc, LIPO_CHANNEL, &channel_config), TAG, "ADC channel");
    adc_cali_curve_fitting_config_t calibration_config = {
        .unit_id = ADC_UNIT_1,
        .chan = LIPO_CHANNEL,
        .atten = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_12,
    };
    return adc_cali_create_scheme_curve_fitting(&calibration_config, &calibration);
}

float get_lipo_voltage(void) {
    static int millivolts;                  // keeps the last good value if a reading fails
    int reading;
    if (adc_oneshot_get_calibrated_result(adc, calibration, LIPO_CHANNEL, &reading) == ESP_OK) {
        millivolts = reading;
    }
    return millivolts / 1000.0f * 2.0f;
}

int get_lipo_percent(void) {
    int percent = (get_lipo_voltage() - 3.3f) * 100 / (4.2f - 3.3f);
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;
    return percent;
}
