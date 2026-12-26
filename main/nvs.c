#include "nvs.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "smpte_timecode.h"

static const char *serial_number_key = "serial_no";
static const char *config_namespace = "rsync";
static const char *config_key = "config";
static const char *TAG = "nvs";

esp_err_t nvs_rara_init() {
    return nvs_flash_init();
}

esp_err_t nvs_rara_deinit() {
    return nvs_flash_deinit();
}

uint64_t get_serial_no() {
    nvs_handle_t handle;
    uint64_t serial_number = 0;
    esp_err_t err = nvs_open(serial_number_key, NVS_READONLY, &handle);
    if (err == ESP_OK) {
        err = nvs_get_u64(handle, serial_number_key, &serial_number);
        nvs_close(handle);
    }
    if (err != ESP_OK) {
        // Not stored yet on a new board: the MAC address is unique as well
        uint8_t mac[8] = {0};
        esp_efuse_mac_get_default(mac);
        for (int i = 0; i < 6; i++) serial_number = (serial_number << 8) | mac[i];
        ESP_LOGW(TAG, "No serial number stored (%s), using the MAC address", esp_err_to_name(err));
    }
    return serial_number;
}

esp_err_t set_serial_no(uint64_t serial_number) {
    nvs_handle_t handle;
    esp_err_t err = nvs_open(serial_number_key, NVS_READWRITE, &handle);
    if (err != ESP_OK) return err;
    err = nvs_set_u64(handle, serial_number_key, serial_number);
    if (err == ESP_OK) err = nvs_commit(handle);
    nvs_close(handle);
    return err;
}

bool config_is_valid(const box_config *config) {
    return config->role <= ROLE_MASTER && config->group >= 1 && config->fps < FPS_COUNT;
}

void config_load(box_config *config) {
    nvs_handle_t handle;
    size_t size = sizeof(*config);
    esp_err_t err = nvs_open(config_namespace, NVS_READONLY, &handle);
    if (err == ESP_OK) {
        err = nvs_get_blob(handle, config_key, config, &size);
        nvs_close(handle);
    }
    if (err != ESP_OK || size != sizeof(*config) || !config_is_valid(config)) {
        *config = (box_config){.role = ROLE_FOLLOWER, .group = 1, .fps = FPS_24};
    }
}

esp_err_t config_save(const box_config *config) {
    nvs_handle_t handle;
    esp_err_t err = nvs_open(config_namespace, NVS_READWRITE, &handle);
    if (err != ESP_OK) return err;
    err = nvs_set_blob(handle, config_key, config, sizeof(*config));
    if (err == ESP_OK) err = nvs_commit(handle);
    nvs_close(handle);
    return err;
}
