#pragma once
/*
 * RUMO cane <-> phone BLE link (ESP32-S3, ESP-IDF + NimBLE)
 * Peripheral with a custom GATT service, LE Secure Connections bonding,
 * and a 60 s pairing window opened by the button (D2.a, Tables 5.3 / 5.4).
 */
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#define BLE_LINK_PAIRING_WINDOW_MS 60000

/* Event codes written to the Events characteristic (indications).
 * Must be kept identical in the app: see docs/ble-protocol.md */
typedef enum {
    RUMO_EVT_SOS = 0x01,
    RUMO_EVT_SOS_CANCELLED = 0x02,
    RUMO_EVT_CANE_DROPPED = 0x03,
    RUMO_EVT_CANE_PICKED_UP = 0x04,
    RUMO_EVT_POSSIBLE_FALL = 0x05,
    RUMO_EVT_USER_OK = 0x06,
    RUMO_EVT_SCENE_REQUEST = 0x07,
    RUMO_EVT_BATTERY_REQUEST = 0x08,
    RUMO_EVT_LOW_BATTERY = 0x09,
    RUMO_EVT_SENSOR_FAILURE = 0x0A,
    RUMO_EVT_MAGNETIC_DISTURB = 0x0B,
} rumo_event_t;

/* Command codes written by the app to the Commands characteristic. */
typedef enum {
    RUMO_CMD_ACK_EVENT = 0x01, /* [cmd, event_code, deadline_s (u16 LE)] */
    RUMO_CMD_SIREN_ON = 0x02,
    RUMO_CMD_SIREN_OFF = 0x03,
    RUMO_CMD_CANCEL_SOS = 0x04,
    RUMO_CMD_HELP_ON_THE_WAY = 0x05,
    RUMO_CMD_FALL_CONFIRM = 0x06,
    RUMO_CMD_FALL_CANCEL = 0x07,
} rumo_cmd_t;

typedef struct {
    uint8_t battery_pct;
    uint8_t charging;   /* 0/1 */
    uint8_t state;      /* 0 active, 1 compass lock, 2 sleep, 3 charging */
    uint8_t link_quality;
} ble_link_status_t;

typedef struct {
    /* Called from the BLE host task: keep it short (post to a queue). */
    void (*on_command)(const uint8_t *data, size_t len);
    void (*on_config_write)(const uint8_t *data, size_t len);
    void (*on_connected)(bool connected);          /* link up / down        */
    void (*on_pairing_window)(bool open);          /* e.g. short beep       */
    void (*on_paired)(void);                       /* new bond stored       */
} ble_link_callbacks_t;

void ble_link_init(const ble_link_callbacks_t *cb);

/* Called by the button task on "hold 10 s while charging". */
void ble_link_open_pairing_window(void);
bool ble_link_pairing_window_is_open(void);

bool ble_link_is_connected(void);

/* Queues the event and sends it by GATT indication; if there is no link it
 * stays in a small queue and is delivered after reconnection. */
void ble_link_send_event(rumo_event_t evt, const uint8_t *payload, size_t len);

/* Updates the Status characteristic and notifies if subscribed. */
void ble_link_update_status(const ble_link_status_t *st);
