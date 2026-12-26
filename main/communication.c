#include "communication.h"
#include <stdio.h>
#include <string.h>
#include "civil_time.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "host/ble_hs.h"
#include "lipo.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include "sync.h"
#include "timebase.h"

static const char *TAG = "ble";
static uint8_t ble_addr_type;
static void ble_app_advertise(void);

// 5a9d00xx-7c1e-4b52-9f3a-6e2d8c41b7a0, least significant byte first
#define RSYNC_UUID(id) BLE_UUID128_INIT(0xa0, 0xb7, 0x41, 0x8c, 0x2d, 0x6e, 0x3a, 0x9f, \
                                        0x52, 0x4b, 0x1e, 0x7c, id, 0x00, 0x9d, 0x5a)
static const ble_uuid128_t service_uuid = RSYNC_UUID(0x01);
static const ble_uuid128_t battery_uuid = RSYNC_UUID(0x02);
static const ble_uuid128_t set_time_uuid = RSYNC_UUID(0x03);
static const ble_uuid128_t config_uuid = RSYNC_UUID(0x04);
static const ble_uuid128_t status_uuid = RSYNC_UUID(0x05);

static uint16_t battery_handle;
static uint16_t status_handle;

typedef struct __attribute__((packed)) {
    uint16_t year;
    uint8_t month, day, hour, minute, second;
    uint16_t ms;
} set_time_message;

// 16 bytes, so that it fits in a notification of any connection
typedef struct __attribute__((packed)) {
    uint8_t state;              // sync_state
    uint8_t flags;              // 1: second master in the group, 2: radio delay known, 4: drop frame
    int32_t offset_us;          // last beacon compared with this box's clock
    uint16_t noise_us;
    uint16_t beacon_age_ds;     // tenths of a second, 0xFFFF if none or long ago
    int16_t rate_cppm;          // crystal correction, 0.01 ppm
    uint8_t hour, minute, second, frame;
} status_message;

static void fill_status(status_message *m) {
    sync_status st;
    timecode tc;
    timebase_get_status(&st);
    timebase_timecode(&tc);
    int64_t age = (esp_timer_get_time() - st.last_beacon_local) / 100000;
    *m = (status_message){
        .state = st.state,
        .flags = (st.conflict ? 1 : 0) | (st.delay_known ? 2 : 0) | (tc.drop_frame ? 4 : 0),
        .offset_us = st.offset_us,
        .noise_us = st.noise_us > 0xFFFF ? 0xFFFF : st.noise_us,
        .beacon_age_ds = (st.last_beacon_local == 0 || age > 0xFFFF) ? 0xFFFF : age,
        .rate_cppm = st.rate_ppb / 10,
        .hour = tc.hour, .minute = tc.minute, .second = tc.second, .frame = tc.frame,
    };
}

static int reply(struct ble_gatt_access_ctxt *ctxt, const void *data, uint16_t len) {
    return os_mbuf_append(ctxt->om, data, len) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
}

// Copies a write into `out`. Anything but the exact length is refused.
static int read_exact(struct ble_gatt_access_ctxt *ctxt, void *out, uint16_t len) {
    if (OS_MBUF_PKTLEN(ctxt->om) != len) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    return ble_hs_mbuf_to_flat(ctxt->om, out, len, NULL) == 0 ? 0 : BLE_ATT_ERR_UNLIKELY;
}

static int battery_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg) {
    uint8_t percent = get_lipo_percent();
    return reply(ctxt, &percent, sizeof(percent));
}

static int status_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg) {
    status_message m;
    fill_status(&m);
    return reply(ctxt, &m, sizeof(m));
}

static int set_time_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg) {
    int64_t received = esp_timer_get_time();
    set_time_message m;
    int err = read_exact(ctxt, &m, sizeof(m));
    if (err) return err;
    civil_time t = {m.year, m.month, m.day, m.hour, m.minute, m.second};
    if (!civil_is_valid(&t) || m.ms > 999) return BLE_ATT_ERR_VALUE_NOT_ALLOWED;
    if (!sync_request_time(received, civil_to_us(&t) + m.ms * 1000)) return BLE_ATT_ERR_WRITE_NOT_PERMITTED;
    return 0;
}

static int config_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg) {
    box_config c;
    _Static_assert(sizeof(c) == 3, "box_config is sent as it is");
    if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        sync_get_config(&c);
        return reply(ctxt, &c, sizeof(c));
    }
    int err = read_exact(ctxt, &c, sizeof(c));
    if (err) return err;
    return sync_request_config(&c) ? 0 : BLE_ATT_ERR_VALUE_NOT_ALLOWED;
}

static const struct ble_gatt_svc_def gatt_svcs[] = {
    {.type = BLE_GATT_SVC_TYPE_PRIMARY,
     .uuid = &service_uuid.u,
     .characteristics = (struct ble_gatt_chr_def[]){
         {.uuid = &battery_uuid.u,
          .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY,
          .val_handle = &battery_handle,
          .access_cb = battery_access},
         {.uuid = &set_time_uuid.u,
          .flags = BLE_GATT_CHR_F_WRITE,
          .access_cb = set_time_access},
         {.uuid = &config_uuid.u,
          .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_WRITE,
          .access_cb = config_access},
         {.uuid = &status_uuid.u,
          .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY,
          .val_handle = &status_handle,
          .access_cb = status_access},
         {0}}},
    {0}};

// BLE event handling
static int ble_gap_event(struct ble_gap_event *event, void *arg)
{
    switch (event->type)
    {
    case BLE_GAP_EVENT_CONNECT:
        ESP_LOGI(TAG, "Connection %s", event->connect.status == 0 ? "OK" : "failed");
        if (event->connect.status != 0) ble_app_advertise();
        break;
    // Advertise again, otherwise the box can't be found until it restarts
    case BLE_GAP_EVENT_DISCONNECT:
        ESP_LOGI(TAG, "Disconnected, reason %d", event->disconnect.reason);
        ble_app_advertise();
        break;
    case BLE_GAP_EVENT_ADV_COMPLETE:
        ble_app_advertise();
        break;
    default:
        break;
    }
    return 0;
}

static void ble_app_advertise(void)
{
    const char *device_name = ble_svc_gap_device_name();
    struct ble_hs_adv_fields fields = {
        .flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP,
        .name = (uint8_t *)device_name,
        .name_len = strlen(device_name),
        .name_is_complete = 1,
    };
    int rc = ble_gap_adv_set_fields(&fields);

    // The service ID doesn't fit next to the name, so it goes in the scan response
    struct ble_hs_adv_fields response = {
        .uuids128 = &service_uuid,
        .num_uuids128 = 1,
        .uuids128_is_complete = 1,
    };
    if (rc == 0) rc = ble_gap_adv_rsp_set_fields(&response);

    struct ble_gap_adv_params adv_params = {
        .conn_mode = BLE_GAP_CONN_MODE_UND,
        .disc_mode = BLE_GAP_DISC_MODE_GEN,
    };
    if (rc == 0) rc = ble_gap_adv_start(ble_addr_type, NULL, BLE_HS_FOREVER, &adv_params, ble_gap_event, NULL);
    if (rc != 0 && rc != BLE_HS_EALREADY) ESP_LOGE(TAG, "Can't advertise: %d", rc);
}

static void ble_app_on_sync(void)
{
    ble_hs_id_infer_auto(0, &ble_addr_type); // Determines the best address type automatically
    ble_app_advertise();
}

static void host_task(void *param)
{
    nimble_port_run(); // This function will return only when nimble_port_stop() is executed
    nimble_port_freertos_deinit();
}

esp_err_t bluetooth_main(const char *name)
{
    esp_err_t err = nimble_port_init();
    if (err != ESP_OK) return err;
    ble_svc_gap_init();
    ble_svc_gatt_init();
    int rc = ble_svc_gap_device_name_set(name);
    if (rc == 0) rc = ble_gatts_count_cfg(gatt_svcs);
    if (rc == 0) rc = ble_gatts_add_svcs(gatt_svcs);
    if (rc != 0) {
        ESP_LOGE(TAG, "Can't set up the BLE service: %d", rc);
        return ESP_FAIL;
    }
    ble_hs_cfg.sync_cb = ble_app_on_sync;
    nimble_port_freertos_init(host_task);
    return ESP_OK;
}

void ble_notify_battery(void) {
    ble_gatts_chr_updated(battery_handle);
}

void ble_notify_status(void) {
    ble_gatts_chr_updated(status_handle);
}

void ble_deinit(void)
{
    if (nimble_port_stop() == 0) nimble_port_deinit();
}
