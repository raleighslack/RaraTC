#include "sync.h"
#include <inttypes.h>
#include <stdatomic.h>
#include <string.h>
#include "clock_sync.h"
#include "esp_check.h"
#include "esp_event.h"
#include "esp_idf_version.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_now.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "smpte_timecode.h"
#include "timebase.h"

#define WIFI_CHANNEL            6           // must be the same in every box
#define BEACON_INTERVAL_US      500000
#define DELAY_INTERVAL_US       4000000
#define DELAY_INTERVAL_FAST_US  1000000     // until the delay is known
#define MASTER_TIMEOUT_US       10000000    // then another master may take over
#define TX_TIMEOUT_US           200000
#define LOG_INTERVAL_US         5000000
#define PACKET_MAGIC            0x4E595352  // "RSYN"
#define PACKET_VERSION          1

static const char *TAG = "sync";
static const uint8_t BROADCAST[ESP_NOW_ETH_ALEN] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};

typedef enum { PKT_BEACON = 1, PKT_DELAY_REQUEST, PKT_DELAY_RESPONSE } packet_type;

// All types have the same size, so that they take equally long on the air. That is what
// lets the delay measurement cancel the latency out. Nothing is encrypted or signed.
typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint8_t version;
    uint8_t type;
    uint8_t group;
    uint8_t fps;                            // beacon
    uint32_t seq;
    uint32_t epoch;                         // beacon: changes when the master's time jumps
    int64_t time_us;                        // beacon: when beacon seq-1 was sent, 0 if unknown
                                            // response: when the request was received
    int64_t anchor_us;                      // beacon: see ltc_timeline
    uint8_t target[ESP_NOW_ETH_ALEN];       // response: who asked
} sync_packet;

typedef enum { EV_PACKET, EV_SENT, EV_SET_TIME, EV_SET_CONFIG } event_type;

typedef struct {
    event_type type;
    int64_t local_us;
    union {
        struct {
            uint8_t from[ESP_NOW_ETH_ALEN];
            sync_packet data;
        } packet;
        int64_t net_us;
        box_config config;
    };
} sync_event;

static QueueHandle_t events;
static atomic_bool rtc_save;
static portMUX_TYPE config_lock = portMUX_INITIALIZER_UNLOCKED;
static box_config config;                   // written by the sync task only

// ---- State of the sync task ----
static clock_sync cs;
static ltc_timeline timeline;
static uint32_t epoch;
static uint32_t seq;
static uint8_t own_mac[ESP_NOW_ETH_ALEN];

static struct {                             // packet handed to the radio, awaiting EV_SENT
    bool busy;
    uint8_t type;
    uint32_t seq;
    int64_t since;
} sending;

static int64_t last_beacon_sent_us;         // master: local time, 0 if unknown
static int64_t next_beacon_us;
static int64_t other_master_seen_us;

static uint8_t master_mac[ESP_NOW_ETH_ALEN];    // follower
static bool have_master;
static int64_t master_seen_us;
static uint32_t beacon_seq;
static int64_t beacon_rx_us;                // 0 if the previous beacon was missed
static uint32_t request_seq;
static int64_t request_sent_us;             // 0 if there is no request to answer
static int64_t next_request_us;

#define MAX_REPLIES 8
static sync_packet replies[MAX_REPLIES];
static int reply_count;

// ---- Radio callbacks (Wi-Fi task) ----

// The radio stamps packets with its own microsecond counter, which runs from the same
// crystal as esp_timer but has a different zero. This callback always runs a little late,
// so the smallest difference ever seen is the one closest to the real distance.
// If the log shows a lateness of many milliseconds, the radio's counter stops or jumps.
static atomic_int rx_max_late_us;

static int64_t rx_time_to_local(uint32_t stamp) {
    static uint32_t best, best_next;
    static int count;
    int64_t now = esp_timer_get_time();
    uint32_t diff = (uint32_t)now - stamp;

    int32_t change = (int32_t)(diff - best);
    if (count == 0 || change > 1000000 || change < -1000000) {      // first packet or radio restarted
        best = best_next = diff;
        count = 1;
    }
    if ((int32_t)(diff - best) < 0) best = diff;
    if ((int32_t)(diff - best_next) < 0) best_next = diff;
    if (++count > 256) {                    // slowly forget, in case the counters do drift
        best = best_next;
        best_next = diff;
        count = 1;
    }
    int late = (int32_t)(diff - best);
    if (late > atomic_load(&rx_max_late_us)) atomic_store(&rx_max_late_us, late);
    return now - late;
}

static void on_receive(const esp_now_recv_info_t *info, const uint8_t *data, int len) {
    int64_t local = rx_time_to_local(info->rx_ctrl->timestamp);
    if (len != sizeof(sync_packet)) return;
    sync_event ev = {.type = EV_PACKET, .local_us = local};
    memcpy(ev.packet.from, info->src_addr, ESP_NOW_ETH_ALEN);
    memcpy(&ev.packet.data, data, sizeof(sync_packet));
    if (ev.packet.data.magic != PACKET_MAGIC || ev.packet.data.version != PACKET_VERSION) return;
    xQueueSend(events, &ev, 0);
}

#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 5, 0)
static void on_sent(const esp_now_send_info_t *info, esp_now_send_status_t status) {
#else
static void on_sent(const uint8_t *mac, esp_now_send_status_t status) {
#endif
    sync_event ev = {.type = EV_SENT, .local_us = esp_timer_get_time()};
    if (status != ESP_NOW_SEND_SUCCESS) ev.local_us = 0;
    xQueueSend(events, &ev, 0);
}

// ---- Sync task ----

static bool is_master(void) {
    return config.role == ROLE_MASTER;
}

static void publish(void) {
    timebase_set(&cs.model, &timeline);
}

static void publish_status(int64_t now) {
    sync_status st = {
        .state = is_master() ? SYNC_MASTER : cs.state,
        .conflict = other_master_seen_us && now - other_master_seen_us < MASTER_TIMEOUT_US,
        .delay_known = cs_delay_known(&cs),
        .offset_us = cs.last_offset_us,
        .noise_us = cs.noise_us,
        .rate_ppb = cs.model.rate_ppb,
        .last_beacon_local = cs.last_beacon_local,
    };
    timebase_set_status(&st);
}

static void set_anchor(int64_t net_us) {
    timeline.anchor_us = net_us - net_us % 1000000;
    timeline.fps = config.fps;
}

static void send_packet(sync_packet *p, int64_t now) {
    p->magic = PACKET_MAGIC;
    p->version = PACKET_VERSION;
    p->group = config.group;
    esp_err_t err = esp_now_send(BROADCAST, (const uint8_t *)p, sizeof(*p));
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "send: %s", esp_err_to_name(err));
        return;
    }
    sending.busy = true;
    sending.type = p->type;
    sending.seq = p->seq;
    sending.since = now;
}

// Sends at most one packet at a time, so that every EV_SENT can be matched to its packet.
static void send_what_is_due(int64_t now) {
    if (sending.busy) {
        if (now - sending.since < TX_TIMEOUT_US) return;
        sending.busy = false;
        last_beacon_sent_us = 0;
    }
    if (is_master()) {
        if (reply_count) {
            sync_packet p = replies[0];
            reply_count--;
            memmove(&replies[0], &replies[1], reply_count * sizeof(replies[0]));
            send_packet(&p, now);
        } else if (now >= next_beacon_us) {
            sync_packet p = {
                .type = PKT_BEACON,
                .fps = timeline.fps,
                .seq = ++seq,
                .epoch = epoch,
                .time_us = last_beacon_sent_us ? clock_to_net(&cs.model, last_beacon_sent_us) : 0,
                .anchor_us = timeline.anchor_us,
            };
            last_beacon_sent_us = 0;
            next_beacon_us = now + BEACON_INTERVAL_US;
            send_packet(&p, now);
        }
    } else if (cs.state == SYNC_LOCKED && now >= next_request_us) {
        sync_packet p = {.type = PKT_DELAY_REQUEST, .seq = ++seq};
        request_sent_us = 0;
        // Vary the interval, so that boxes don't keep talking over each other
        next_request_us = now + (cs_delay_known(&cs) ? DELAY_INTERVAL_US : DELAY_INTERVAL_FAST_US)
                        + esp_random() % 500000;
        send_packet(&p, now);
    }
}

static void handle_sent(int64_t local_us) {
    if (!sending.busy) return;
    sending.busy = false;
    if (sending.type == PKT_BEACON) {
        last_beacon_sent_us = local_us;
    } else if (sending.type == PKT_DELAY_REQUEST) {
        request_seq = sending.seq;
        request_sent_us = local_us;
    }
}

static void handle_beacon(const uint8_t *from, const sync_packet *p, int64_t rx_us) {
    if (is_master()) {
        other_master_seen_us = rx_us;
        return;
    }
    bool same = have_master && memcmp(from, master_mac, ESP_NOW_ETH_ALEN) == 0;
    if (have_master && !same && rx_us - master_seen_us < MASTER_TIMEOUT_US) {
        other_master_seen_us = rx_us;
        return;
    }
    if (p->fps >= FPS_COUNT) return;
    if (!same || p->epoch != epoch) {
        ESP_LOGI(TAG, "%s " MACSTR, same ? "New time from" : "Following", MAC2STR(from));
        cs_restart(&cs, same);
        memcpy(master_mac, from, ESP_NOW_ETH_ALEN);
        have_master = true;
        epoch = p->epoch;
        beacon_rx_us = 0;
        request_sent_us = 0;
    }
    master_seen_us = rx_us;

    // This beacon tells when the previous one was sent
    if (beacon_rx_us && p->seq == beacon_seq + 1 && p->time_us) {
        sync_state before = cs.state;
        cs_add_beacon(&cs, beacon_rx_us, p->time_us);
        if (cs.state == SYNC_LOCKED) {
            timeline.anchor_us = p->anchor_us;
            timeline.fps = p->fps;
            if (config.fps != p->fps) {     // so that the app shows the rate in use
                portENTER_CRITICAL(&config_lock);
                config.fps = p->fps;
                portEXIT_CRITICAL(&config_lock);
            }
            publish();
            if (before == SYNC_ACQUIRING) atomic_store(&rtc_save, true);
        }
    }
    beacon_seq = p->seq;
    beacon_rx_us = rx_us;
}

static void handle_packet(const sync_event *ev) {
    const sync_packet *p = &ev->packet.data;
    if (p->group != config.group) return;
    switch (p->type) {
    case PKT_BEACON:
        handle_beacon(ev->packet.from, p, ev->local_us);
        break;
    case PKT_DELAY_REQUEST:
        if (is_master() && reply_count < MAX_REPLIES) {
            sync_packet *r = &replies[reply_count++];
            *r = (sync_packet){
                .type = PKT_DELAY_RESPONSE,
                .seq = p->seq,
                .epoch = epoch,
                .time_us = clock_to_net(&cs.model, ev->local_us),
            };
            memcpy(r->target, ev->packet.from, ESP_NOW_ETH_ALEN);
        }
        break;
    case PKT_DELAY_RESPONSE:
        if (!is_master() && have_master && request_sent_us && p->seq == request_seq && p->epoch == epoch
            && memcmp(p->target, own_mac, ESP_NOW_ETH_ALEN) == 0
            && memcmp(ev->packet.from, master_mac, ESP_NOW_ETH_ALEN) == 0) {
            cs_add_delay(&cs, request_sent_us, p->time_us);
            request_sent_us = 0;
            publish();
        }
        break;
    }
}

static void become_master(int64_t now) {
    // Carry on from the current time and rate, so that taking over is not audible or visible
    cs.model.net0 = clock_to_net(&cs.model, now);
    cs.model.local0 = now;
    cs.model.rate_ppb = cs.hold_rate_ppb;
    epoch = esp_random();
    last_beacon_sent_us = 0;
    next_beacon_us = now;
    reply_count = 0;
    other_master_seen_us = 0;
}

static void handle_set_time(int64_t local_us, int64_t net_us) {
    if (!is_master() && cs.state != SYNC_FREE_RUN) return;
    cs.model.local0 = local_us;
    cs.model.net0 = net_us;
    set_anchor(net_us);
    epoch++;
    last_beacon_sent_us = 0;                // it was measured on the old time
    reply_count = 0;
    publish();
    atomic_store(&rtc_save, true);
    ESP_LOGI(TAG, "Time set");
}

static void handle_set_config(const box_config *c, int64_t now) {
    box_config old = config;
    portENTER_CRITICAL(&config_lock);
    config = *c;
    portEXIT_CRITICAL(&config_lock);

    if (config.role != old.role || config.group != old.group) {
        if (is_master()) {
            become_master(now);
        } else {
            cs.state = SYNC_FREE_RUN;       // keeps running until a master is heard
            other_master_seen_us = 0;
        }
        have_master = false;
    }
    if (is_master() || cs.state == SYNC_FREE_RUN) {
        if (config.fps != timeline.fps) set_anchor(clock_to_net(&cs.model, now));
        publish();
    }
    esp_err_t err = config_save(&config);
    if (err != ESP_OK) ESP_LOGW(TAG, "Could not store the settings: %s", esp_err_to_name(err));
}

static void log_status(int64_t now) {
    static const char *names[] = {"free run", "acquiring", "locked", "holdover", "master"};
    timecode tc;
    timebase_timecode(&tc);
    ESP_LOGI(TAG, "%02d:%02d:%02d%c%02d group %d %s | offset %" PRId32 " us, noise %" PRIu32
             " us, rate %.2f ppm, delay %" PRId32 " us, rx late %d us%s",
             tc.hour, tc.minute, tc.second, tc.drop_frame ? ';' : ':', tc.frame, config.group,
             names[is_master() ? SYNC_MASTER : cs.state], cs.last_offset_us, cs.noise_us,
             cs.model.rate_ppb / 1000.0, cs.delay_us,
             atomic_exchange(&rx_max_late_us, 0),
             other_master_seen_us && now - other_master_seen_us < MASTER_TIMEOUT_US ? " | SECOND MASTER" : "");
}

static void sync_task(void *arg) {
    int64_t next_log = 0;
    while (true) {
        sync_event ev;
        if (xQueueReceive(events, &ev, pdMS_TO_TICKS(20))) {
            switch (ev.type) {
            case EV_PACKET:     handle_packet(&ev); break;
            case EV_SENT:       handle_sent(ev.local_us); break;
            case EV_SET_TIME:   handle_set_time(ev.local_us, ev.net_us); break;
            case EV_SET_CONFIG: handle_set_config(&ev.config, esp_timer_get_time()); break;
            }
        }
        int64_t now = esp_timer_get_time();
        if (!is_master()) {
            sync_state before = cs.state;
            cs_poll(&cs, now);
            if (cs.state == SYNC_ACQUIRING && now - master_seen_us > MASTER_TIMEOUT_US) {
                cs.state = SYNC_FREE_RUN;   // it went away before we could lock to it
                have_master = false;
            }
            if (cs.state == SYNC_HOLDOVER && before == SYNC_LOCKED) {
                publish();
                ESP_LOGW(TAG, "Master lost, holding the learned rate");
            }
        }
        send_what_is_due(now);
        publish_status(now);
        if (now >= next_log) {
            next_log = now + LOG_INTERVAL_US;
            log_status(now);
        }
    }
}

static esp_err_t radio_start(void) {
    ESP_RETURN_ON_ERROR(esp_event_loop_create_default(), TAG, "event loop");
    wifi_init_config_t wifi_config = WIFI_INIT_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_wifi_init(&wifi_config), TAG, "Wi-Fi init");
    ESP_RETURN_ON_ERROR(esp_wifi_set_storage(WIFI_STORAGE_RAM), TAG, "Wi-Fi storage");
    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_STA), TAG, "Wi-Fi mode");
    ESP_RETURN_ON_ERROR(esp_wifi_start(), TAG, "Wi-Fi start");
    // Keep listening. BLE still gets its share of the radio.
    ESP_RETURN_ON_ERROR(esp_wifi_set_ps(WIFI_PS_NONE), TAG, "power saving");
    ESP_RETURN_ON_ERROR(esp_wifi_set_channel(WIFI_CHANNEL, WIFI_SECOND_CHAN_NONE), TAG, "Wi-Fi channel");
    ESP_RETURN_ON_ERROR(esp_wifi_get_mac(WIFI_IF_STA, own_mac), TAG, "MAC");
    ESP_RETURN_ON_ERROR(esp_now_init(), TAG, "ESP-NOW init");
    esp_now_peer_info_t peer = {.channel = WIFI_CHANNEL, .ifidx = WIFI_IF_STA};
    memcpy(peer.peer_addr, BROADCAST, ESP_NOW_ETH_ALEN);
    ESP_RETURN_ON_ERROR(esp_now_add_peer(&peer), TAG, "broadcast peer");
    ESP_RETURN_ON_ERROR(esp_now_register_recv_cb(on_receive), TAG, "receive callback");
    ESP_RETURN_ON_ERROR(esp_now_set_wake_window(UINT16_MAX), TAG, "wake window");
    return esp_now_register_send_cb(on_sent);
}

esp_err_t sync_start(const box_config *start_config) {
    config = *start_config;
    clock_model start;
    timebase_read(&start, &timeline);
    cs_init(&cs, &start);
    events = xQueueCreate(24, sizeof(sync_event));
    if (!events) return ESP_ERR_NO_MEM;
    ESP_RETURN_ON_ERROR(radio_start(), TAG, "radio");
    if (is_master()) become_master(esp_timer_get_time());
    return xTaskCreate(sync_task, "sync_task", 6144, NULL, 12, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}

void sync_stop(void) {
    esp_now_deinit();
    esp_wifi_stop();
}

bool sync_request_time(int64_t local_us, int64_t net_us) {
    sync_status st;
    timebase_get_status(&st);
    if (st.state != SYNC_MASTER && st.state != SYNC_FREE_RUN) return false;
    sync_event ev = {.type = EV_SET_TIME, .local_us = local_us, .net_us = net_us};
    return xQueueSend(events, &ev, pdMS_TO_TICKS(50)) == pdTRUE;
}

bool sync_request_config(const box_config *c) {
    if (!config_is_valid(c)) return false;
    sync_event ev = {.type = EV_SET_CONFIG, .config = *c};
    return xQueueSend(events, &ev, pdMS_TO_TICKS(50)) == pdTRUE;
}

void sync_get_config(box_config *c) {
    portENTER_CRITICAL(&config_lock);
    *c = config;
    portEXIT_CRITICAL(&config_lock);
}

bool sync_take_rtc_save(void) {
    return atomic_exchange(&rtc_save, false);
}
