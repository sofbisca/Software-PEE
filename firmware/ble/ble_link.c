/*
 * RUMO BLE link - firmware side (ESP-IDF v5.x, NimBLE).
 * NOT yet compiled on hardware: treat as a first working skeleton and
 * verify on the bench (see the TODO/CHECK comments).
 */
#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_timer.h"
#include "nvs_flash.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/ble_store.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include "ble_link.h"

extern void ble_store_config_init(void);

static const char *TAG = "ble_link";

/* ---- UUIDs (placeholders, "TBD" in D2.a: generate your own and keep them
 *      in docs/ble-protocol.md). 128-bit values are written little-endian. */
#define RUMO_UUID(n) BLE_UUID128_INIT(0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, \
        0x00, 0x00, 0x00, 0x00, (n), 0x00, 0x52, 0x4D) /* ...4D52 = "RM" */
static const ble_uuid128_t UUID_SERVICE = RUMO_UUID(0x00);
static const ble_uuid128_t UUID_STATUS  = RUMO_UUID(0x01);
static const ble_uuid128_t UUID_EVENTS  = RUMO_UUID(0x02);
static const ble_uuid128_t UUID_CONFIG  = RUMO_UUID(0x03);
static const ble_uuid128_t UUID_COMMAND = RUMO_UUID(0x04);
static const ble_uuid128_t UUID_DEVINFO = RUMO_UUID(0x05);

enum { CHR_STATUS, CHR_EVENTS, CHR_CONFIG, CHR_COMMAND, CHR_DEVINFO };

/* ---- state ---- */
static ble_link_callbacks_t g_cb;
static uint8_t g_own_addr_type;
static uint16_t g_conn = BLE_HS_CONN_HANDLE_NONE;
static uint16_t h_status, h_events;
static bool g_sub_status, g_sub_events;
static volatile bool g_window_open;
static esp_timer_handle_t g_window_timer;
static ble_link_status_t g_status;
static uint8_t g_config[32];            /* raw config blob, app defines layout */
static size_t g_config_len;
static char g_name[16];

#define EVQ_LEN 8
#define EVT_MAX 20
typedef struct { uint8_t len; uint8_t data[EVT_MAX]; } evq_item_t;
static evq_item_t g_evq[EVQ_LEN];
static int g_evq_count;                  /* simple FIFO, oldest at index 0 */

static void advertise(void);

/* ------------------------------------------------------------------ */
/* Event queue (events generated while disconnected are kept)          */
static void evq_push(const uint8_t *d, size_t n)
{
    if (n > EVT_MAX) n = EVT_MAX;
    if (g_evq_count == EVQ_LEN) {                 /* drop the oldest */
        memmove(&g_evq[0], &g_evq[1], sizeof(evq_item_t) * (EVQ_LEN - 1));
        g_evq_count--;
    }
    g_evq[g_evq_count].len = n;
    memcpy(g_evq[g_evq_count].data, d, n);
    g_evq_count++;
}

static bool indicate_one(const evq_item_t *it)
{
    struct os_mbuf *om = ble_hs_mbuf_from_flat(it->data, it->len);
    if (!om) return false;
    return ble_gatts_indicate_custom(g_conn, h_events, om) == 0;
}

/* One indication in flight at a time: the next one is sent when the
 * phone confirms (BLE_GAP_EVENT_NOTIFY_TX with status BLE_HS_EDONE). */
static void evq_flush(void)
{
    if (g_conn == BLE_HS_CONN_HANDLE_NONE || !g_sub_events || g_evq_count == 0) return;
    if (!indicate_one(&g_evq[0])) ESP_LOGW(TAG, "indicate failed, will retry");
}

static void evq_pop(void)
{
    if (g_evq_count == 0) return;
    memmove(&g_evq[0], &g_evq[1], sizeof(evq_item_t) * (g_evq_count - 1));
    g_evq_count--;
}

/* ------------------------------------------------------------------ */
/* Pairing window                                                      */
static void window_close(void)
{
    if (!g_window_open) return;
    g_window_open = false;
    esp_timer_stop(g_window_timer);
    ESP_LOGI(TAG, "pairing window closed");
    if (g_cb.on_pairing_window) g_cb.on_pairing_window(false);
    if (g_conn == BLE_HS_CONN_HANDLE_NONE) { ble_gap_adv_stop(); advertise(); }
}

static void window_timeout_cb(void *arg) { window_close(); }

void ble_link_open_pairing_window(void)
{
    g_window_open = true;
    esp_timer_stop(g_window_timer);
    esp_timer_start_once(g_window_timer, (uint64_t)BLE_LINK_PAIRING_WINDOW_MS * 1000);
    ESP_LOGI(TAG, "pairing window open (60 s)");
    if (g_cb.on_pairing_window) g_cb.on_pairing_window(true);
    if (g_conn == BLE_HS_CONN_HANDLE_NONE) {
        ble_gap_adv_stop();
        advertise();                    /* restart with fast interval */
    }
}

bool ble_link_pairing_window_is_open(void) { return g_window_open; }
bool ble_link_is_connected(void) { return g_conn != BLE_HS_CONN_HANDLE_NONE; }

/* Keep only the bond of the phone that just paired (single bonded phone). */
static void delete_other_bonds(const ble_addr_t *keep)
{
    ble_addr_t peers[4];
    int n = 0;
    if (ble_store_util_bonded_peers(peers, &n, 4) != 0) return;
    for (int i = 0; i < n; i++)
        if (ble_addr_cmp(&peers[i], keep) != 0) ble_store_util_delete_peer(&peers[i]);
}

/* ------------------------------------------------------------------ */
/* GAP                                                                 */
static int gap_event(struct ble_gap_event *ev, void *arg)
{
    struct ble_gap_conn_desc d;

    switch (ev->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (ev->connect.status == 0) {
            g_conn = ev->connect.conn_handle;
            ESP_LOGI(TAG, "connected, handle %d", g_conn);
            if (g_cb.on_connected) g_cb.on_connected(true);
        } else {
            advertise();
        }
        break;

    case BLE_GAP_EVENT_DISCONNECT:
        ESP_LOGI(TAG, "disconnected, reason 0x%x", ev->disconnect.reason);
        g_conn = BLE_HS_CONN_HANDLE_NONE;
        g_sub_status = g_sub_events = false;
        if (g_cb.on_connected) g_cb.on_connected(false);
        advertise();
        break;

    case BLE_GAP_EVENT_ENC_CHANGE:
        if (ev->enc_change.status != 0) {
            ble_gap_terminate(ev->enc_change.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
            break;
        }
        if (ble_gap_conn_find(ev->enc_change.conn_handle, &d) != 0) break;
        if (!g_window_open && !d.sec_state.bonded) {
            /* Unknown phone trying to pair outside the window: reject and
             * remove whatever bond may have been created. CHECK on the bench
             * that no bond remains after this. */
            ESP_LOGW(TAG, "pairing outside window rejected");
            ble_store_util_delete_peer(&d.peer_id_addr);
            ble_gap_terminate(ev->enc_change.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
        } else if (g_window_open) {
            ESP_LOGI(TAG, "paired (encrypted=%d)", d.sec_state.encrypted);
            delete_other_bonds(&d.peer_id_addr);
            if (g_cb.on_paired) g_cb.on_paired();
            window_close();
        }
        break;

    case BLE_GAP_EVENT_REPEAT_PAIRING:
        /* Phone lost its bond and tries again: only allowed in the window. */
        if (g_window_open) {
            ble_gap_conn_find(ev->repeat_pairing.conn_handle, &d);
            ble_store_util_delete_peer(&d.peer_id_addr);
            return BLE_GAP_REPEAT_PAIRING_RETRY;
        }
        return BLE_GAP_REPEAT_PAIRING_IGNORE;

    case BLE_GAP_EVENT_SUBSCRIBE:
        if (ev->subscribe.attr_handle == h_status) g_sub_status = ev->subscribe.cur_notify;
        if (ev->subscribe.attr_handle == h_events) {
            g_sub_events = ev->subscribe.cur_indicate;
            evq_flush();                       /* deliver what was queued */
        }
        break;

    case BLE_GAP_EVENT_NOTIFY_TX:
        /* Indication confirmed by the phone's BLE stack -> pop and send next. */
        if (ev->notify_tx.attr_handle == h_events && ev->notify_tx.status == BLE_HS_EDONE) {
            evq_pop();
            evq_flush();
        }
        break;

    case BLE_GAP_EVENT_ADV_COMPLETE:
        advertise();
        break;
    default: break;
    }
    return 0;
}

static void advertise(void)
{
    struct ble_hs_adv_fields f = {0};
    f.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    f.uuids128 = (ble_uuid128_t *)&UUID_SERVICE;   /* the app scans by this UUID */
    f.num_uuids128 = 1;
    f.uuids128_is_complete = 1;
    ble_gap_adv_set_fields(&f);

    struct ble_hs_adv_fields rsp = {0};            /* name goes in scan response */
    rsp.name = (uint8_t *)g_name;
    rsp.name_len = strlen(g_name);
    rsp.name_is_complete = 1;
    ble_gap_adv_rsp_set_fields(&rsp);

    struct ble_gap_adv_params p = {0};
    p.conn_mode = BLE_GAP_CONN_MODE_UND;
    p.disc_mode = BLE_GAP_DISC_MODE_GEN;
    /* units of 0.625 ms: 100 ms in the pairing window, 1 s otherwise (saves power) */
    p.itvl_min = p.itvl_max = g_window_open ? 160 : 1600;

    int rc = ble_gap_adv_start(g_own_addr_type, NULL, BLE_HS_FOREVER, &p, gap_event, NULL);
    if (rc != 0 && rc != BLE_HS_EALREADY) ESP_LOGE(TAG, "adv start rc=%d", rc);
}

/* ------------------------------------------------------------------ */
/* GATT                                                                */
static int chr_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *c, void *arg)
{
    uint8_t buf[32];
    uint16_t len = 0;
    int id = (int)(intptr_t)arg;

    if (c->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        switch (id) {
        case CHR_STATUS:  return os_mbuf_append(c->om, &g_status, sizeof g_status) ? BLE_ATT_ERR_INSUFFICIENT_RES : 0;
        case CHR_CONFIG:  return os_mbuf_append(c->om, g_config, g_config_len) ? BLE_ATT_ERR_INSUFFICIENT_RES : 0;
        case CHR_DEVINFO: {
            char info[48];
            int n = snprintf(info, sizeof info, "%s;fw=0.1.0", g_name);
            return os_mbuf_append(c->om, info, n) ? BLE_ATT_ERR_INSUFFICIENT_RES : 0;
        }
        }
    } else if (c->op == BLE_GATT_ACCESS_OP_WRITE_CHR) {
        if (ble_hs_mbuf_to_flat(c->om, buf, sizeof buf, &len) != 0) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
        if (id == CHR_COMMAND && g_cb.on_command) g_cb.on_command(buf, len);
        if (id == CHR_CONFIG) {
            memcpy(g_config, buf, len); g_config_len = len;
            if (g_cb.on_config_write) g_cb.on_config_write(buf, len);
        }
        return 0;
    }
    return BLE_ATT_ERR_UNLIKELY;
}

/* Every characteristic needs an encrypted link (the *_ENC flags make the
 * stack demand pairing/encryption before allowing access). */
static const struct ble_gatt_svc_def gatt_svcs[] = {
    { .type = BLE_GATT_SVC_TYPE_PRIMARY, .uuid = &UUID_SERVICE.u,
      .characteristics = (struct ble_gatt_chr_def[]) {
        { .uuid = &UUID_STATUS.u, .access_cb = chr_access, .arg = (void *)CHR_STATUS,
          .val_handle = &h_status,
          .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC | BLE_GATT_CHR_F_NOTIFY },
        { .uuid = &UUID_EVENTS.u, .access_cb = chr_access, .arg = (void *)CHR_EVENTS,
          .val_handle = &h_events,
          .flags = BLE_GATT_CHR_F_INDICATE | BLE_GATT_CHR_F_READ_ENC },
        { .uuid = &UUID_CONFIG.u, .access_cb = chr_access, .arg = (void *)CHR_CONFIG,
          .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC |
                   BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_ENC },
        { .uuid = &UUID_COMMAND.u, .access_cb = chr_access, .arg = (void *)CHR_COMMAND,
          .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_ENC },   /* write with response */
        { .uuid = &UUID_DEVINFO.u, .access_cb = chr_access, .arg = (void *)CHR_DEVINFO,
          .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC },
        { 0 } } },
    { 0 }
};

/* ------------------------------------------------------------------ */
/* Public API                                                          */
void ble_link_send_event(rumo_event_t evt, const uint8_t *payload, size_t len)
{
    uint8_t b[EVT_MAX];
    if (len > EVT_MAX - 1) len = EVT_MAX - 1;
    b[0] = evt;
    if (len) memcpy(&b[1], payload, len);
    evq_push(b, len + 1);
    evq_flush();
    /* TODO: safety events (SOS, fall) must be repeated until the app writes
     * RUMO_CMD_ACK_EVENT: add an esp_timer that re-sends while unacknowledged. */
}

void ble_link_update_status(const ble_link_status_t *st)
{
    g_status = *st;
    if (g_conn != BLE_HS_CONN_HANDLE_NONE && g_sub_status)
        ble_gatts_chr_updated(h_status);
}

static void on_sync(void)
{
    ble_hs_util_ensure_addr(0);
    ble_hs_id_infer_auto(0, &g_own_addr_type);
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_BT);
    snprintf(g_name, sizeof g_name, "RUMO-%02X%02X", mac[4], mac[5]);
    ble_svc_gap_device_name_set(g_name);
    advertise();
}

static void host_task(void *p) { nimble_port_run(); nimble_port_freertos_deinit(); }

void ble_link_init(const ble_link_callbacks_t *cb)
{
    if (cb) g_cb = *cb;
    esp_err_t r = nvs_flash_init();                 /* bonds are stored in NVS */
    if (r == ESP_ERR_NVS_NO_FREE_PAGES || r == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase(); nvs_flash_init();
    }
    const esp_timer_create_args_t ta = { .callback = window_timeout_cb, .name = "pair_win" };
    esp_timer_create(&ta, &g_window_timer);

    nimble_port_init();
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;
    /* No display/keypad -> "Just Works" with LE Secure Connections + bonding.
     * Just Works has no MITM protection: the 60 s window opened physically on
     * the cane is what limits who can pair. */
    ble_hs_cfg.sm_io_cap = BLE_HS_IO_NO_INPUT_OUTPUT;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_mitm = 0;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;

    ble_svc_gap_init();
    ble_svc_gatt_init();
    ble_gatts_count_cfg(gatt_svcs);
    ble_gatts_add_svcs(gatt_svcs);
    ble_store_config_init();
    nimble_port_freertos_init(host_task);
}
