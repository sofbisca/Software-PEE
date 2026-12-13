/*
 * RUMO cane <-> phone BLE link, cane side (ESP-IDF v5.x, NimBLE).
 * Protocol version 1: software_example_code/PROTOCOLO_BLE.md
 *
 * What this module guarantees (D2.a 5.2.6, 5.4, 8.4):
 *   - only one bonded phone; new phones only inside the 60 s pairing window;
 *     a connection that is not encrypted within 10 s is dropped (NFR-07);
 *   - nothing is read, written or sent before the link is encrypted;
 *   - events by indication, one in flight at a time; SOS and POSSIBLE_FALL
 *     resent every 5 s until the APP acknowledges them by sequence number;
 *   - events without a link are kept in flash and sent later (FR-C10);
 *   - link loss reported to the firmware for the haptic warning (FR-C09),
 *     fast advertising for 30 s so the phone reconnects quickly (FR-A01);
 *   - SOS escalation deadline from the app: if no "help on the way" arrives
 *     in time, the firmware is told to sound the siren (FR-A11).
 *
 * Lines marked CHECK must be confirmed on the bench (see firmware/README.md).
 */
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_timer.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/ble_store.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include "rumo_ble.h"

void ble_store_config_init(void);

#ifndef BLE_ATT_ERR_VALUE_NOT_ALLOWED
#define BLE_ATT_ERR_VALUE_NOT_ALLOWED 0x13
#endif

static const char *TAG = "rumo_ble";

/* ------------------------------------------------------------------ */
/* UUIDs (rumo_protocol.h)                                             */
static const ble_uuid128_t UUID_SERVICE  = BLE_UUID128_INIT(RUMO_UUID128_BYTES(0x00));
static const ble_uuid128_t UUID_STATUS   = BLE_UUID128_INIT(RUMO_UUID128_BYTES(RUMO_UUID_STATUS));
static const ble_uuid128_t UUID_EVENTS   = BLE_UUID128_INIT(RUMO_UUID128_BYTES(RUMO_UUID_EVENTS));
static const ble_uuid128_t UUID_CONFIG   = BLE_UUID128_INIT(RUMO_UUID128_BYTES(RUMO_UUID_CONFIG));
static const ble_uuid128_t UUID_COMMANDS = BLE_UUID128_INIT(RUMO_UUID128_BYTES(RUMO_UUID_COMMANDS));
static const ble_uuid128_t UUID_DEVINFO  = BLE_UUID128_INIT(RUMO_UUID128_BYTES(RUMO_UUID_DEVINFO));
static const ble_uuid128_t UUID_SENSOR   = BLE_UUID128_INIT(RUMO_UUID128_BYTES(RUMO_UUID_SENSOR));

enum { CHR_STATUS, CHR_EVENTS, CHR_CONFIG, CHR_COMMANDS, CHR_DEVINFO, CHR_SENSOR };

/* ------------------------------------------------------------------ */
/* Connection parameters requested after encryption.
 * Supervision timeout 4 s -> link loss noticed in ~4 s (KPI: warning <= 5 s).
 * Apple's rule: timeout > 3 * itvl_max * (latency + 1) -> 4000 > 750 ms.   */
#define CONN_ITVL_MIN   24    /* x 1.25 ms = 30 ms */
#define CONN_ITVL_MAX   40    /* x 1.25 ms = 50 ms */
#define CONN_LATENCY    4
#define CONN_SUP_TMO    400   /* x 10 ms = 4 s     */

#define ADV_ITVL_FAST   160   /* x 0.625 ms = 100 ms */
#define ADV_ITVL_SLOW   1600  /* x 0.625 ms = 1 s    */

/* ------------------------------------------------------------------ */
/* State                                                               */
static uint8_t  g_own_addr_type;
static volatile uint16_t g_conn = BLE_HS_CONN_HANDLE_NONE;
static volatile bool g_encrypted;          /* link encrypted with the bonded phone */
static int      g_bonds_at_connect;
static uint16_t h_status, h_events, h_sensor;
static volatile bool g_sub_status, g_sub_events, g_sub_sensor;
static volatile bool g_window_open, g_fast_adv, g_shutdown, g_escalation_on;
static esp_timer_handle_t t_window, t_retry, t_encrypt, t_escalation, t_fast_adv;
static rumo_status_t g_status = { .battery_pct = 0, .flags = 0, .state = RUMO_STATE_ACTIVE };
static rumo_config_t g_cfg;
static char     g_name[12];
static uint8_t  g_mac[6];
static nvs_handle_t g_nvs;
static SemaphoreHandle_t g_mtx;
static QueueHandle_t g_msgq;
static int64_t  g_last_sensor_ms;
static uint8_t  g_last_seq;

/* Recursive: if ble_gatts_indicate_custom() fails, NimBLE may call
 * gap_event(NOTIFY_TX) from inside that call, while we hold the lock. */
#define LOCK()   xSemaphoreTakeRecursive(g_mtx, portMAX_DELAY)
#define UNLOCK() xSemaphoreGiveRecursive(g_mtx)

static void advertise(void);
static void notify_status(void);

static int64_t now_ms(void) { return esp_timer_get_time() / 1000; }

static void post(rumo_msg_type_t type)
{
    rumo_ble_msg_t m = { .type = type };
    xQueueSend(g_msgq, &m, 0);              /* never block the BLE host task */
}

static void post_msg(const rumo_ble_msg_t *m) { xQueueSend(g_msgq, m, 0); }

bool rumo_ble_poll(rumo_ble_msg_t *out)
{
    return g_msgq && xQueueReceive(g_msgq, out, 0) == pdTRUE;
}

static bool link_ready(void)
{
    return g_conn != BLE_HS_CONN_HANDLE_NONE && g_encrypted;
}

bool rumo_ble_is_connected(void) { return link_ready(); }

/* ------------------------------------------------------------------ */
/* Configuration                                                       */
static const rumo_config_t CFG_DEFAULT = {
    .version = RUMO_CONFIG_VERSION, .motor_intensity_pct = 80,
    .front_alert_cm = 250, .top_alert_cm = 150, .idle_timeout_s = 300,
    .fall_timeout_s = 45, .fall_answer_s = 30, .compass_intensity_pct = 40,
    .compass_limit_min = 3,
    .gesture_flags = RUMO_GESTURE_DOUBLE_PRESS_SCENE | RUMO_GESTURE_LONG_PRESS_COMPASS,
    .reserved = 0,
};

#define IN_RANGE(v, lo, hi) ((v) >= (lo) && (v) <= (hi))

static bool cfg_is_valid(const rumo_config_t *c)
{
    return c->version == RUMO_CONFIG_VERSION &&
           IN_RANGE(c->motor_intensity_pct, 10, 100) &&
           IN_RANGE(c->front_alert_cm, 20, 450) &&
           IN_RANGE(c->top_alert_cm, 20, 450) &&
           IN_RANGE(c->idle_timeout_s, 30, 3600) &&
           IN_RANGE(c->fall_timeout_s, 10, 300) &&
           IN_RANGE(c->fall_answer_s, 10, 120) &&
           IN_RANGE(c->compass_intensity_pct, 10, 100) &&
           IN_RANGE(c->compass_limit_min, 1, 10) &&
           (c->gesture_flags & ~(RUMO_GESTURE_DOUBLE_PRESS_SCENE | RUMO_GESTURE_LONG_PRESS_COMPASS)) == 0 &&
           c->reserved == 0;
}

static void cfg_load(void)
{
    size_t n = sizeof g_cfg;
    if (nvs_get_blob(g_nvs, "cfg", &g_cfg, &n) != ESP_OK || n != sizeof g_cfg ||
        !cfg_is_valid(&g_cfg)) {
        g_cfg = CFG_DEFAULT;
    }
}

void rumo_ble_get_config(rumo_config_t *out)
{
    LOCK();
    *out = g_cfg;
    UNLOCK();
}

/* ------------------------------------------------------------------ */
/* Event queue (persisted in NVS)                                      */
enum { EV_PENDING = 0, EV_IN_FLIGHT = 1, EV_WAIT_APP_ACK = 2 };

typedef struct {
    uint8_t code;
    uint8_t seq;
    uint8_t len;          /* payload length                               */
    uint8_t st;           /* EV_*                                         */
    uint8_t acked;        /* removed as soon as the indication completes  */
    uint8_t sent;         /* reached the phone at least once              */
    uint8_t payload[RUMO_EVT_PAYLOAD_MAX];
    int64_t created_ms;   /* -1 = unknown (restored after a reboot)       */
} evq_item_t;

static evq_item_t g_evq[RUMO_BLE_EVENT_QUEUE_LEN];   /* FIFO, oldest at index 0 */
static int  g_evq_count;
static bool g_in_flight;                             /* one indication at a time */

static bool needs_app_ack(uint8_t code)
{
    return code == RUMO_EVT_SOS || code == RUMO_EVT_POSSIBLE_FALL;
}

/* Called with LOCK held. Events are rare, so flash wear is not a concern. */
static void evq_save_locked(void)
{
    if (g_evq_count == 0) nvs_erase_key(g_nvs, "evq");   /* NOT_FOUND is fine */
    else nvs_set_blob(g_nvs, "evq", g_evq, sizeof(evq_item_t) * g_evq_count);
    nvs_set_u8(g_nvs, "seq", g_last_seq);
    nvs_commit(g_nvs);
}

static void evq_load(void)
{
    size_t n = sizeof g_evq;
    if (nvs_get_blob(g_nvs, "evq", g_evq, &n) == ESP_OK) {
        g_evq_count = n / sizeof(evq_item_t);
        for (int i = 0; i < g_evq_count; i++) {
            g_evq[i].st = EV_PENDING;
            g_evq[i].acked = 0;
            g_evq[i].created_ms = -1;          /* the clock restarted at boot */
        }
        ESP_LOGI(TAG, "%d unsent event(s) restored from flash", g_evq_count);
    }
    nvs_get_u8(g_nvs, "seq", &g_last_seq);
}

static void evq_remove_locked(int i)
{
    memmove(&g_evq[i], &g_evq[i + 1], sizeof(evq_item_t) * (g_evq_count - i - 1));
    g_evq_count--;
}

/* Remove every queued event with this code. Returns how many were found;
 * *reached_phone = at least one of them had already been delivered. */
static int evq_drop_code_locked(uint8_t code, bool *reached_phone)
{
    int n = 0;
    *reached_phone = false;
    for (int i = g_evq_count - 1; i >= 0; i--) {
        if (g_evq[i].code != code) continue;
        n++;
        if (g_evq[i].st == EV_IN_FLIGHT) {      /* removed when the indication ends */
            g_evq[i].acked = 1;
            *reached_phone = true;
        } else {
            if (g_evq[i].sent) *reached_phone = true;
            evq_remove_locked(i);
        }
    }
    return n;
}

static size_t evq_frame(const evq_item_t *it, uint8_t *out)
{
    uint16_t age = RUMO_EVT_AGE_UNKNOWN;
    if (it->created_ms >= 0) {
        int64_t a = (now_ms() - it->created_ms) / 1000;
        age = a < 0 ? 0 : (a > 0xFFFE ? 0xFFFE : (uint16_t)a);
    }
    out[0] = it->code;
    out[1] = it->seq;
    out[2] = age & 0xFF;
    out[3] = age >> 8;
    memcpy(&out[RUMO_EVT_HEADER_LEN], it->payload, it->len);
    return RUMO_EVT_HEADER_LEN + it->len;
}

/* Send the oldest PENDING event, if the link allows it. LOCK held. */
static void evq_flush_locked(void)
{
    if (!link_ready() || !g_sub_events || g_in_flight) return;
    for (int i = 0; i < g_evq_count; i++) {
        if (g_evq[i].st != EV_PENDING) continue;
        uint8_t buf[RUMO_EVT_HEADER_LEN + RUMO_EVT_PAYLOAD_MAX];
        size_t n = evq_frame(&g_evq[i], buf);
        struct os_mbuf *om = ble_hs_mbuf_from_flat(buf, n);
        if (!om) return;
        int rc = ble_gatts_indicate_custom(g_conn, h_events, om);   /* consumes om */
        if (rc == 0) {
            g_evq[i].st = EV_IN_FLIGHT;
            g_in_flight = true;
            ESP_LOGI(TAG, "event 0x%02x seq %u sent", g_evq[i].code, g_evq[i].seq);
        } else {
            ESP_LOGW(TAG, "indicate rc=%d, retrying later", rc);
        }
        return;
    }
}

static void evq_flush(void) { LOCK(); evq_flush_locked(); UNLOCK(); }

/* Indication confirmed by the phone (BLE_HS_EDONE) or failed. */
static void evq_on_indicate_done(int status)
{
    LOCK();
    int i;
    for (i = 0; i < g_evq_count; i++)
        if (g_evq[i].st == EV_IN_FLIGHT) break;
    if (i == g_evq_count) {          /* failure reported from inside indicate(): */
        UNLOCK();                    /* the caller already handles it            */
        return;
    }
    if (status == BLE_HS_EDONE) {
        g_evq[i].sent = 1;
        if (needs_app_ack(g_evq[i].code) && !g_evq[i].acked) {
            g_evq[i].st = EV_WAIT_APP_ACK;       /* resent by the retry timer */
        } else {
            evq_remove_locked(i);
            evq_save_locked();
        }
    } else {
        g_evq[i].st = EV_PENDING;                /* try again later */
    }
    g_in_flight = false;
    if (status == BLE_HS_EDONE) evq_flush_locked();   /* after a failure wait for the timer */
    UNLOCK();
}

/* ------------------------------------------------------------------ */
/* SOS escalation deadline (FR-A11)                                    */
static void escalation_stop(void)
{
    if (g_escalation_on) {
        esp_timer_stop(t_escalation);
        g_escalation_on = false;
        ESP_LOGI(TAG, "SOS deadline stopped");
    }
}

static void escalation_cb(void *arg)
{
    g_escalation_on = false;
    ESP_LOGW(TAG, "SOS deadline passed without 'help on the way'");
    post(RUMO_MSG_ESCALATION);
}

/* RUMO_CMD_ACK_EVENT: the app handled event `seq`. */
static void evq_on_app_ack(uint8_t seq, uint16_t deadline_s)
{
    int code = -1;
    LOCK();
    for (int i = 0; i < g_evq_count; i++) {
        if (g_evq[i].seq != seq) continue;
        code = g_evq[i].code;
        if (g_evq[i].st == EV_IN_FLIGHT) g_evq[i].acked = 1;   /* removed on EDONE */
        else evq_remove_locked(i);
        evq_save_locked();
        break;
    }
    UNLOCK();
    if (code < 0) return;                     /* repeated ACK: already handled */
    ESP_LOGI(TAG, "app acknowledged event 0x%02x seq %u (deadline %u s)", code, seq, deadline_s);
    if (code == RUMO_EVT_SOS && deadline_s > 0 && !g_escalation_on) {
        g_escalation_on = true;
        esp_timer_start_once(t_escalation, (uint64_t)deadline_s * 1000000ULL);
    }
    rumo_ble_msg_t m = { .type = RUMO_MSG_EVENT_DELIVERED, .event = (rumo_event_t)code };
    post_msg(&m);
}

static void retry_timer_cb(void *arg)
{
    LOCK();
    for (int i = 0; i < g_evq_count; i++)
        if (g_evq[i].st == EV_WAIT_APP_ACK) g_evq[i].st = EV_PENDING;
    evq_flush_locked();
    UNLOCK();
}

static void evq_on_disconnect(void)
{
    LOCK();
    for (int i = 0; i < g_evq_count; i++) {
        if (g_evq[i].st == EV_IN_FLIGHT && g_evq[i].acked) { evq_remove_locked(i); i--; continue; }
        g_evq[i].st = EV_PENDING;
    }
    g_in_flight = false;
    evq_save_locked();
    UNLOCK();
}

uint8_t rumo_ble_send_event(rumo_event_t evt, const uint8_t *payload, size_t len)
{
    if (len > RUMO_EVT_PAYLOAD_MAX) len = RUMO_EVT_PAYLOAD_MAX;
    bool reached = false;

    LOCK();
    if (evt == RUMO_EVT_SOS_CANCELLED) {
        escalation_stop();
        int n = evq_drop_code_locked(RUMO_EVT_SOS, &reached);
        if (n > 0 && !reached) {             /* the phone never saw the SOS */
            evq_save_locked();
            UNLOCK();
            ESP_LOGI(TAG, "SOS cancelled before reaching the phone: nothing sent");
            return 0;
        }
    } else if (evt == RUMO_EVT_USER_OK || evt == RUMO_EVT_CANE_PICKED_UP) {
        int n = evq_drop_code_locked(RUMO_EVT_POSSIBLE_FALL, &reached);
        if (evt == RUMO_EVT_USER_OK && n > 0 && !reached) {
            evq_save_locked();
            UNLOCK();
            return 0;
        }
    }

    if (g_evq_count == RUMO_BLE_EVENT_QUEUE_LEN) {
        /* Full: drop the oldest non-safety event that is not in flight;
         * only if all are safety events, drop the oldest of those. */
        int victim = -1;
        for (int i = 0; i < g_evq_count && victim < 0; i++)
            if (g_evq[i].st != EV_IN_FLIGHT && !needs_app_ack(g_evq[i].code)) victim = i;
        for (int i = 0; i < g_evq_count && victim < 0; i++)
            if (g_evq[i].st != EV_IN_FLIGHT) victim = i;
        if (victim < 0) {                    /* cannot happen with one in flight */
            UNLOCK();
            return 0;
        }
        ESP_LOGW(TAG, "event queue full, dropping event 0x%02x", g_evq[victim].code);
        evq_remove_locked(victim);
    }

    if (++g_last_seq == 0) g_last_seq = 1;   /* 1..255 */
    evq_item_t *it = &g_evq[g_evq_count++];
    memset(it, 0, sizeof *it);
    it->code = (uint8_t)evt;
    it->seq = g_last_seq;
    it->len = (uint8_t)len;
    it->st = EV_PENDING;
    it->created_ms = now_ms();
    if (len && payload) memcpy(it->payload, payload, len);
    uint8_t seq = it->seq;
    evq_save_locked();
    evq_flush_locked();
    UNLOCK();
    ESP_LOGI(TAG, "event 0x%02x queued, seq %u%s", evt, seq, link_ready() ? "" : " (no link: kept)");
    return seq;
}

/* ------------------------------------------------------------------ */
/* Status and sensor data                                              */
static uint8_t link_quality(void)          /* RSSI -100..-40 dBm -> 0..100 */
{
    int8_t rssi;
    if (!link_ready() || ble_gap_conn_rssi(g_conn, &rssi) != 0) return 0;
    int q = (rssi + 100) * 100 / 60;
    return q < 0 ? 0 : (q > 100 ? 100 : q);
}

static void notify_status(void)
{
    if (link_ready() && g_sub_status) ble_gatts_chr_updated(h_status);   /* reads chr_access */
}

static void status_set_flag(uint8_t flag, bool on)
{
    LOCK();
    uint8_t old = g_status.flags;
    g_status.flags = on ? (old | flag) : (old & ~flag);
    bool changed = g_status.flags != old;
    UNLOCK();
    if (changed) notify_status();
}

void rumo_ble_set_status(uint8_t battery_pct, bool charging, rumo_state_t state)
{
    if (battery_pct > 100) battery_pct = 100;
    LOCK();
    if (g_status.state == RUMO_STATE_SHUTDOWN) { UNLOCK(); return; }   /* final */
    uint8_t flags = charging ? (g_status.flags | RUMO_FLAG_CHARGING)
                             : (g_status.flags & ~RUMO_FLAG_CHARGING);
    bool changed = g_status.battery_pct != battery_pct || g_status.flags != flags ||
                   g_status.state != (uint8_t)state;
    g_status.battery_pct = battery_pct;
    g_status.flags = flags;
    g_status.state = (uint8_t)state;
    UNLOCK();
    if (changed) notify_status();
}

void rumo_ble_set_siren(bool on) { status_set_flag(RUMO_FLAG_SIREN, on); }

void rumo_ble_send_sensor(uint16_t front_cm, uint16_t top_cm)
{
    if (!link_ready() || !g_sub_sensor) return;
    int64_t t = now_ms();
    if (t - g_last_sensor_ms < RUMO_SENSOR_PERIOD_MS) return;   /* 4 Hz */
    g_last_sensor_ms = t;
    rumo_sensor_t s = { .front_cm = front_cm, .top_cm = top_cm };
    struct os_mbuf *om = ble_hs_mbuf_from_flat(&s, sizeof s);
    if (om) ble_gatts_notify_custom(g_conn, h_sensor, om);
}

/* ------------------------------------------------------------------ */
/* Pairing window and bonds                                            */
static int bond_count(void)
{
    ble_addr_t peers[MYNEWT_VAL(BLE_STORE_MAX_BONDS)];
    int n = 0;
    if (ble_store_util_bonded_peers(peers, &n, MYNEWT_VAL(BLE_STORE_MAX_BONDS)) != 0) return -1;
    return n;
}

/* Keep only the phone that just paired (one bonded phone, D2.a 5.2.6). */
static void delete_other_bonds(const ble_addr_t *keep)
{
    ble_addr_t peers[MYNEWT_VAL(BLE_STORE_MAX_BONDS)];
    int n = 0;
    if (ble_store_util_bonded_peers(peers, &n, MYNEWT_VAL(BLE_STORE_MAX_BONDS)) != 0) return;
    for (int i = 0; i < n; i++)
        if (ble_addr_cmp(&peers[i], keep) != 0) ble_store_util_delete_peer(&peers[i]);
}

static void restart_advertising(void)
{
    if (g_conn != BLE_HS_CONN_HANDLE_NONE) return;
    ble_gap_adv_stop();
    advertise();
}

static void window_close(void)
{
    if (!g_window_open) return;
    g_window_open = false;
    esp_timer_stop(t_window);
    ESP_LOGI(TAG, "pairing window closed");
    status_set_flag(RUMO_FLAG_PAIRING, false);
    post(RUMO_MSG_PAIRING_CLOSED);
    restart_advertising();               /* back to the slow interval */
}

static void window_timeout_cb(void *arg) { window_close(); }

void rumo_ble_open_pairing_window(void)
{
    if (g_shutdown) return;
    g_window_open = true;
    esp_timer_stop(t_window);
    esp_timer_start_once(t_window, (uint64_t)RUMO_BLE_PAIRING_WINDOW_MS * 1000);
    ESP_LOGI(TAG, "pairing window open (%d s)", RUMO_BLE_PAIRING_WINDOW_MS / 1000);
    status_set_flag(RUMO_FLAG_PAIRING, true);
    post(RUMO_MSG_PAIRING_OPEN);
    restart_advertising();               /* 100 ms interval while open */
}

bool rumo_ble_pairing_window_is_open(void) { return g_window_open; }

static void fast_adv_start(void)
{
    g_fast_adv = true;
    esp_timer_stop(t_fast_adv);
    esp_timer_start_once(t_fast_adv, (uint64_t)RUMO_BLE_FAST_ADV_MS * 1000);
}

static void fast_adv_cb(void *arg)
{
    g_fast_adv = false;
    restart_advertising();               /* slow down to save power */
}

static void encrypt_timeout_cb(void *arg)
{
    if (g_conn != BLE_HS_CONN_HANDLE_NONE && !g_encrypted) {
        ESP_LOGW(TAG, "no encryption within %d s: dropping the connection",
                 RUMO_BLE_ENCRYPT_TIMEOUT_MS / 1000);
        ble_gap_terminate(g_conn, BLE_ERR_REM_USER_CONN_TERM);
    }
}

/* ------------------------------------------------------------------ */
/* Link up / down                                                      */
static void link_up(uint16_t conn)
{
    esp_timer_stop(t_encrypt);
    g_encrypted = true;
    struct ble_gap_upd_params p = {
        .itvl_min = CONN_ITVL_MIN, .itvl_max = CONN_ITVL_MAX,
        .latency = CONN_LATENCY, .supervision_timeout = CONN_SUP_TMO,
        .min_ce_len = 0, .max_ce_len = 0,
    };
    int rc = ble_gap_update_params(conn, &p);    /* the phone may refuse: CHECK log */
    if (rc != 0) ESP_LOGW(TAG, "conn param update rc=%d", rc);
    esp_timer_stop(t_retry);
    esp_timer_start_periodic(t_retry, (uint64_t)RUMO_BLE_ACK_RETRY_MS * 1000);
    ESP_LOGI(TAG, "link ready (encrypted, bonded phone)");
    post(RUMO_MSG_CONNECTED);
    evq_flush();
}

static void reject_peer(uint16_t conn, const ble_addr_t *addr, const char *why)
{
    ESP_LOGW(TAG, "rejecting phone: %s", why);
    if (addr) ble_store_util_delete_peer(addr);
    ble_gap_terminate(conn, BLE_ERR_REM_USER_CONN_TERM);
}

/* ------------------------------------------------------------------ */
/* GAP events                                                          */
static int gap_event(struct ble_gap_event *ev, void *arg)
{
    struct ble_gap_conn_desc d;

    switch (ev->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (ev->connect.status != 0) { advertise(); break; }
        g_conn = ev->connect.conn_handle;
        g_encrypted = false;
        g_bonds_at_connect = bond_count();
        ESP_LOGI(TAG, "connected, handle %d (waiting for encryption)", g_conn);
        /* Ask the phone to encrypt now: a bonded phone restores its keys,
         * an unknown phone starts pairing (accepted only inside the window). */
        ble_gap_security_initiate(g_conn);
        esp_timer_stop(t_encrypt);
        esp_timer_start_once(t_encrypt, (uint64_t)RUMO_BLE_ENCRYPT_TIMEOUT_MS * 1000);
        break;

    case BLE_GAP_EVENT_DISCONNECT: {
        int reason = ev->disconnect.reason;
        bool was_ready = g_encrypted;
        ESP_LOGI(TAG, "disconnected, reason 0x%x", reason);
        g_conn = BLE_HS_CONN_HANDLE_NONE;
        g_encrypted = false;
        g_sub_status = g_sub_events = g_sub_sensor = false;
        esp_timer_stop(t_retry);
        esp_timer_stop(t_encrypt);
        evq_on_disconnect();
        if (was_ready) {
            /* 0x208 supervision timeout = out of range / phone dead;
             * 0x213 = the phone closed it (Bluetooth off, app killed).
             * Not a loss if WE closed it on purpose. */
            bool expected = g_shutdown || reason == BLE_HS_HCI_ERR(BLE_ERR_CONN_TERM_LOCAL);
            rumo_ble_msg_t m = { .type = expected ? RUMO_MSG_DISCONNECTED : RUMO_MSG_LINK_LOST,
                                 .reason = reason };
            post_msg(&m);
            if (!expected) fast_adv_start();   /* let the phone come back quickly */
        }
        advertise();
        break;
    }

    case BLE_GAP_EVENT_ENC_CHANGE: {
        uint16_t c = ev->enc_change.conn_handle;
        if (ble_gap_conn_find(c, &d) != 0) break;
        if (ev->enc_change.status != 0) { reject_peer(c, NULL, "encryption failed"); break; }
        if (!d.sec_state.bonded) { reject_peer(c, &d.peer_id_addr, "no bond"); break; }
        int now = bond_count();
        bool new_bond = now > g_bonds_at_connect;   /* CHECK on the bench */
        if (new_bond && !g_window_open) {
            reject_peer(c, &d.peer_id_addr, "pairing outside the 60 s window");
            break;
        }
        if (new_bond) {
            ESP_LOGI(TAG, "new phone paired");
            delete_other_bonds(&d.peer_id_addr);
            post(RUMO_MSG_PAIRED);
            window_close();
        }
        link_up(c);
        break;
    }

    case BLE_GAP_EVENT_REPEAT_PAIRING:
        /* The phone lost its keys and pairs again: only inside the window. */
        if (g_window_open && ble_gap_conn_find(ev->repeat_pairing.conn_handle, &d) == 0) {
            ble_store_util_delete_peer(&d.peer_id_addr);
            g_bonds_at_connect = bond_count();    /* so it counts as a new bond */
            return BLE_GAP_REPEAT_PAIRING_RETRY;
        }
        return BLE_GAP_REPEAT_PAIRING_IGNORE;

    case BLE_GAP_EVENT_SUBSCRIBE:
        if (ev->subscribe.attr_handle == h_status) g_sub_status = ev->subscribe.cur_notify;
        if (ev->subscribe.attr_handle == h_sensor) g_sub_sensor = ev->subscribe.cur_notify;
        if (ev->subscribe.attr_handle == h_events) {
            g_sub_events = ev->subscribe.cur_indicate;
            evq_flush();                            /* deliver what was kept */
        }
        break;

    case BLE_GAP_EVENT_NOTIFY_TX:
        /* status 0 = sent, BLE_HS_EDONE = indication confirmed, other = error */
        if (ev->notify_tx.indication && ev->notify_tx.attr_handle == h_events &&
            ev->notify_tx.status != 0) {
            evq_on_indicate_done(ev->notify_tx.status);
        }
        break;

    case BLE_GAP_EVENT_CONN_UPDATE:
        if (ble_gap_conn_find(ev->conn_update.conn_handle, &d) == 0)
            ESP_LOGI(TAG, "conn params: itvl=%d x1.25ms latency=%d timeout=%d x10ms",
                     d.conn_itvl, d.conn_latency, d.supervision_timeout);
        break;

    case BLE_GAP_EVENT_MTU:
        ESP_LOGI(TAG, "MTU %d", ev->mtu.value);
        break;

    case BLE_GAP_EVENT_ADV_COMPLETE:
        advertise();
        break;

    default:
        break;
    }
    return 0;
}

static void advertise(void)
{
    if (g_shutdown || g_conn != BLE_HS_CONN_HANDLE_NONE) return;   /* one phone at a time */
    if (!g_window_open && bond_count() <= 0) {
        ESP_LOGI(TAG, "no phone paired yet: hold the button 10 s while charging");
        return;
    }

    struct ble_hs_adv_fields f = {0};
    f.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    f.uuids128 = (ble_uuid128_t *)&UUID_SERVICE;     /* the app scans by this */
    f.num_uuids128 = 1;
    f.uuids128_is_complete = 1;
    int rc = ble_gap_adv_set_fields(&f);
    if (rc != 0) { ESP_LOGE(TAG, "adv fields rc=%d", rc); return; }

    struct ble_hs_adv_fields rsp = {0};               /* name in the scan response */
    rsp.name = (uint8_t *)g_name;
    rsp.name_len = strlen(g_name);
    rsp.name_is_complete = 1;
    ble_gap_adv_rsp_set_fields(&rsp);

    struct ble_gap_adv_params p = {0};
    p.conn_mode = BLE_GAP_CONN_MODE_UND;
    p.disc_mode = BLE_GAP_DISC_MODE_GEN;
    p.itvl_min = p.itvl_max = (g_window_open || g_fast_adv) ? ADV_ITVL_FAST : ADV_ITVL_SLOW;
#if RUMO_BLE_USE_ACCEPT_LIST
    if (!g_window_open) {
        ble_addr_t peers[MYNEWT_VAL(BLE_STORE_MAX_BONDS)];
        int n = 0;
        if (ble_store_util_bonded_peers(peers, &n, MYNEWT_VAL(BLE_STORE_MAX_BONDS)) == 0 &&
            n > 0 && ble_gap_wl_set(peers, n) == 0)
            p.filter_policy = BLE_HCI_ADV_FILT_CONN;
    }
#endif
    rc = ble_gap_adv_start(g_own_addr_type, NULL, BLE_HS_FOREVER, &p, gap_event, NULL);
    if (rc != 0 && rc != BLE_HS_EALREADY) ESP_LOGE(TAG, "adv start rc=%d", rc);
}

/* ------------------------------------------------------------------ */
/* GATT                                                                */
static int handle_command(const uint8_t *b, uint16_t len)
{
    rumo_ble_msg_t m = { .type = RUMO_MSG_COMMAND, .cmd = (rumo_cmd_t)b[0] };
    bool reached;

    switch (b[0]) {
    case RUMO_CMD_ACK_EVENT:
        if (len < 2) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
        evq_on_app_ack(b[1], len >= 4 ? (uint16_t)(b[2] | (b[3] << 8)) : 0);
        return 0;                                   /* handled here */
    case RUMO_CMD_CANCEL_SOS:
        escalation_stop();
        LOCK(); evq_drop_code_locked(RUMO_EVT_SOS, &reached); evq_save_locked(); UNLOCK();
        break;
    case RUMO_CMD_HELP_ON_THE_WAY:
        escalation_stop();
        break;
    case RUMO_CMD_FALL_CANCEL:
        LOCK(); evq_drop_code_locked(RUMO_EVT_POSSIBLE_FALL, &reached); evq_save_locked(); UNLOCK();
        break;
    case RUMO_CMD_SIREN_ON:
    case RUMO_CMD_SIREN_OFF:
    case RUMO_CMD_FALL_CONFIRM:
        break;
    default:
        ESP_LOGW(TAG, "unknown command 0x%02x", b[0]);
        return BLE_ATT_ERR_REQ_NOT_SUPPORTED;
    }
    ESP_LOGI(TAG, "command 0x%02x from the app", b[0]);
    post_msg(&m);                                   /* the state machine reacts */
    return 0;
}

static int chr_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *c, void *arg)
{
    int id = (int)(intptr_t)arg;

    /* Encrypted is not enough: a stranger being rejected is encrypted for a
     * moment. Only the accepted phone is served. */
    if (!link_ready() || conn != g_conn) return BLE_ATT_ERR_INSUFFICIENT_AUTHEN;

    if (c->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        int rc;
        switch (id) {
        case CHR_STATUS: {
            rumo_status_t s;
            LOCK(); s = g_status; UNLOCK();
            s.link_quality = link_quality();
            rc = os_mbuf_append(c->om, &s, sizeof s);
            break;
        }
        case CHR_CONFIG: {
            rumo_config_t cfg;
            rumo_ble_get_config(&cfg);
            rc = os_mbuf_append(c->om, &cfg, sizeof cfg);
            break;
        }
        case CHR_DEVINFO: {
            char info[64];
            int n = snprintf(info, sizeof info, "%s;fw=%s;proto=%d;sn=%02X%02X%02X%02X%02X%02X",
                             g_name, RUMO_BLE_FW_VERSION, RUMO_PROTOCOL_VERSION,
                             g_mac[0], g_mac[1], g_mac[2], g_mac[3], g_mac[4], g_mac[5]);
            rc = os_mbuf_append(c->om, info, n);
            break;
        }
        default:
            return BLE_ATT_ERR_READ_NOT_PERMITTED;
        }
        return rc == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
    }

    if (c->op == BLE_GATT_ACCESS_OP_WRITE_CHR) {
        uint8_t buf[sizeof(rumo_config_t)];
        uint16_t len = 0;
        if (ble_hs_mbuf_to_flat(c->om, buf, sizeof buf, &len) != 0 || len == 0)
            return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;

        if (id == CHR_COMMANDS) return handle_command(buf, len);

        if (id == CHR_CONFIG) {
            rumo_config_t nc;
            if (len != sizeof nc) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;   /* 0x0D */
            memcpy(&nc, buf, sizeof nc);
            if (!cfg_is_valid(&nc)) return BLE_ATT_ERR_VALUE_NOT_ALLOWED;     /* 0x13 */
            LOCK();
            g_cfg = nc;
            nvs_set_blob(g_nvs, "cfg", &g_cfg, sizeof g_cfg);
            nvs_commit(g_nvs);
            UNLOCK();
            ESP_LOGI(TAG, "new configuration from the app");
            post(RUMO_MSG_CONFIG_CHANGED);
            return 0;
        }
    }
    return BLE_ATT_ERR_UNLIKELY;
}

/* *_ENC flags: the stack refuses access until the link is encrypted (NFR-07).
 * Notifications / indications are only sent by this module when encrypted. */
static const struct ble_gatt_svc_def gatt_svcs[] = {
    { .type = BLE_GATT_SVC_TYPE_PRIMARY, .uuid = &UUID_SERVICE.u,
      .characteristics = (struct ble_gatt_chr_def[]) {
        { .uuid = &UUID_STATUS.u, .access_cb = chr_access, .arg = (void *)CHR_STATUS,
          .val_handle = &h_status,
          .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC | BLE_GATT_CHR_F_NOTIFY },
        { .uuid = &UUID_EVENTS.u, .access_cb = chr_access, .arg = (void *)CHR_EVENTS,
          .val_handle = &h_events,
          .flags = BLE_GATT_CHR_F_INDICATE },
        { .uuid = &UUID_CONFIG.u, .access_cb = chr_access, .arg = (void *)CHR_CONFIG,
          .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC |
                   BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_ENC },
        { .uuid = &UUID_COMMANDS.u, .access_cb = chr_access, .arg = (void *)CHR_COMMANDS,
          .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_ENC },
        { .uuid = &UUID_DEVINFO.u, .access_cb = chr_access, .arg = (void *)CHR_DEVINFO,
          .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC },
        { .uuid = &UUID_SENSOR.u, .access_cb = chr_access, .arg = (void *)CHR_SENSOR,
          .val_handle = &h_sensor,
          .flags = BLE_GATT_CHR_F_NOTIFY },
        { 0 } } },
    { 0 }
};

/* ------------------------------------------------------------------ */
/* Shutdown (cell below 3.0 V)                                         */
void rumo_ble_shutdown(void)
{
    LOCK();
    g_status.state = RUMO_STATE_SHUTDOWN;
    UNLOCK();
    notify_status();                       /* the app now expects the disconnect */
    vTaskDelay(pdMS_TO_TICKS(300));
    g_shutdown = true;
    esp_timer_stop(t_window);
    esp_timer_stop(t_fast_adv);
    esp_timer_stop(t_retry);
    escalation_stop();
    if (g_conn != BLE_HS_CONN_HANDLE_NONE) ble_gap_terminate(g_conn, BLE_ERR_REM_USER_CONN_TERM);
    ble_gap_adv_stop();
    vTaskDelay(pdMS_TO_TICKS(200));
    ESP_LOGW(TAG, "BLE stopped for shutdown");
}

/* ------------------------------------------------------------------ */
/* Init                                                                */
static void on_sync(void)
{
    ble_hs_util_ensure_addr(0);
    ble_hs_id_infer_auto(0, &g_own_addr_type);
    /* Name = last four hex digits of the BLE address (D2.a Table 5.4).
     * esp_read_mac gives the address most significant byte first. */
    snprintf(g_name, sizeof g_name, "RUMO-%02X%02X", g_mac[4], g_mac[5]);
    ble_svc_gap_device_name_set(g_name);
    ESP_LOGI(TAG, "%s, protocol v%d, %d phone(s) paired", g_name, RUMO_PROTOCOL_VERSION, bond_count());
    fast_adv_start();                      /* quick reconnection after a reboot too */
    advertise();
}

static void on_reset(int reason) { ESP_LOGE(TAG, "NimBLE reset, reason %d", reason); }

static void host_task(void *p)
{
    nimble_port_run();                     /* returns only after nimble_port_stop() */
    nimble_port_freertos_deinit();
}

static esp_timer_handle_t make_timer(esp_timer_cb_t cb, const char *name)
{
    esp_timer_handle_t t;
    const esp_timer_create_args_t a = { .callback = cb, .name = name };
    ESP_ERROR_CHECK(esp_timer_create(&a, &t));
    return t;
}

void rumo_ble_init(void)
{
    g_mtx = xSemaphoreCreateRecursiveMutex();
    g_msgq = xQueueCreate(16, sizeof(rumo_ble_msg_t));

    esp_err_t r = nvs_flash_init();        /* bonds, event queue and configuration */
    if (r == ESP_ERR_NVS_NO_FREE_PAGES || r == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        r = nvs_flash_init();
    }
    ESP_ERROR_CHECK(r);
    ESP_ERROR_CHECK(nvs_open("rumo_ble", NVS_READWRITE, &g_nvs));
    cfg_load();
    evq_load();
    esp_read_mac(g_mac, ESP_MAC_BT);

    t_window     = make_timer(window_timeout_cb,  "rumo_pair");
    t_retry      = make_timer(retry_timer_cb,     "rumo_retry");
    t_encrypt    = make_timer(encrypt_timeout_cb, "rumo_enc");
    t_escalation = make_timer(escalation_cb,      "rumo_escal");
    t_fast_adv   = make_timer(fast_adv_cb,        "rumo_fastadv");

    ESP_ERROR_CHECK(nimble_port_init());
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.reset_cb = on_reset;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;
    /* No display or keypad -> "Just Works" + LE Secure Connections + bonding.
     * Just Works has no MITM protection: the 60 s window, opened physically on
     * the cane, is what limits who can pair. */
    ble_hs_cfg.sm_io_cap = BLE_HS_IO_NO_INPUT_OUTPUT;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_mitm = 0;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;

    ble_svc_gap_init();
    ble_svc_gatt_init();
    ESP_ERROR_CHECK(ble_gatts_count_cfg(gatt_svcs));
    ESP_ERROR_CHECK(ble_gatts_add_svcs(gatt_svcs));
    ble_store_config_init();
    nimble_port_freertos_init(host_task);
}
