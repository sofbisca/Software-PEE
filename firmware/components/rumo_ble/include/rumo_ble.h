#pragma once
/*
 * RUMO cane <-> phone BLE link, cane side.
 * ESP32-S3, ESP-IDF v5.x, NimBLE. Works from plain ESP-IDF C code and from
 * Arduino code compiled with "Arduino as an ESP-IDF component".
 *
 * Protocol: software_example_code/PROTOCOLO_BLE.md (version 1).
 *
 * HOW THE REST OF THE FIRMWARE USES IT
 *   setup / app_main:   rumo_ble_init();
 *   every loop:         rumo_ble_msg_t m; while (rumo_ble_poll(&m)) { ...react... }
 *   state changes:      rumo_ble_set_status(...), rumo_ble_send_event(...)
 *   sensor task:        rumo_ble_send_sensor(front_cm, top_cm)   (throttled here)
 *   button gesture:     rumo_ble_open_pairing_window()           (hold 10 s while charging)
 *   below 3.0 V:        rumo_ble_shutdown() before deep sleep
 *
 * Thread safety: every function can be called from any task (e.g. the Arduino
 * loop). The module never calls into the rest of the firmware: everything it
 * has to tell comes out of rumo_ble_poll(), in the caller's own task.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "rumo_protocol.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Timings (PROTOCOLO_BLE.md section 8) */
#define RUMO_BLE_PAIRING_WINDOW_MS   60000
#define RUMO_BLE_ENCRYPT_TIMEOUT_MS  10000
#define RUMO_BLE_ACK_RETRY_MS        5000
#define RUMO_BLE_FAST_ADV_MS         30000
#define RUMO_BLE_EVENT_QUEUE_LEN     8

/* D2.a 5.2.6: after pairing, only the bonded phone may connect (filter
 * accept list). Phones use rotating private addresses, so keep this at 0 until
 * the bench test shows the cane still reconnects with it at 1. With 0, a
 * stranger can connect but is dropped after 10 s and never gets any data. */
#ifndef RUMO_BLE_USE_ACCEPT_LIST
#define RUMO_BLE_USE_ACCEPT_LIST     0
#endif

/* ------------------------------------------------------------------ */
/* Messages from the BLE module to the firmware (rumo_ble_poll)         */
typedef enum {
    RUMO_MSG_CONNECTED,        /* paired phone connected and encrypted          */
    RUMO_MSG_DISCONNECTED,     /* expected disconnect (shutdown, or we closed it) */
    RUMO_MSG_LINK_LOST,        /* unexpected loss -> 3 long pulses (FR-C09)     */
    RUMO_MSG_PAIRING_OPEN,     /* 60 s window opened -> short beep              */
    RUMO_MSG_PAIRING_CLOSED,   /* window closed (timeout or a phone paired)     */
    RUMO_MSG_PAIRED,           /* a new phone was paired -> 2 short pulses      */
    RUMO_MSG_COMMAND,          /* a command from the app, see .cmd              */
    RUMO_MSG_CONFIG_CHANGED,   /* new configuration, read it with rumo_ble_get_config */
    RUMO_MSG_EVENT_DELIVERED,  /* the app handled an SOS / POSSIBLE_FALL, see .event */
    RUMO_MSG_ESCALATION,       /* SOS deadline passed, no "help on the way":
                                  sound the siren (FR-A11)                     */
} rumo_msg_type_t;

typedef struct {
    rumo_msg_type_t type;
    rumo_cmd_t      cmd;       /* RUMO_MSG_COMMAND: SIREN_ON, SIREN_OFF, CANCEL_SOS,
                                  HELP_ON_THE_WAY, FALL_CONFIRM, FALL_CANCEL.
                                  ACK_EVENT is handled inside the module.       */
    rumo_event_t    event;     /* RUMO_MSG_EVENT_DELIVERED                      */
    int             reason;    /* RUMO_MSG_LINK_LOST: HCI reason (for the log)  */
} rumo_ble_msg_t;

/* ------------------------------------------------------------------ */
/* Start NimBLE, load bonds / configuration / unsent events from flash.
 * Call once, after the rest of the hardware is initialised. */
void rumo_ble_init(void);

/* Next message for the firmware, if any. Never blocks. Call it in the main
 * loop until it returns false. */
bool rumo_ble_poll(rumo_ble_msg_t *out);

/* Current cane status. Call whenever something changes (or every second:
 * the app is only notified when a value actually changed). */
void rumo_ble_set_status(uint8_t battery_pct, bool charging, rumo_state_t state);

/* Tell the module whether the buzzer siren is on (shown in Status flags). */
void rumo_ble_set_siren(bool on);

/* Queue an event and deliver it by indication; returns its sequence number.
 * Without a link it is kept in flash and sent after reconnection (FR-C10).
 * SOS and POSSIBLE_FALL are resent every 5 s until the app acknowledges them.
 * Automatic clean-up, so the firmware does not have to remember:
 *   SOS_CANCELLED  removes a queued SOS that never reached the phone
 *                  (and then is not sent either) and stops the SOS deadline;
 *   USER_OK / CANE_PICKED_UP remove a queued POSSIBLE_FALL the same way.
 * payload may be NULL when len is 0. */
uint8_t rumo_ble_send_event(rumo_event_t evt, const uint8_t *payload, size_t len);

/* Helpers for the events that carry one byte. */
static inline uint8_t rumo_ble_send_sos(uint8_t origin)          { return rumo_ble_send_event(RUMO_EVT_SOS, &origin, 1); }
static inline uint8_t rumo_ble_send_battery_request(uint8_t pct) { return rumo_ble_send_event(RUMO_EVT_BATTERY_REQUEST, &pct, 1); }
static inline uint8_t rumo_ble_send_low_battery(uint8_t pct)     { return rumo_ble_send_event(RUMO_EVT_LOW_BATTERY, &pct, 1); }
static inline uint8_t rumo_ble_send_sensor_failure(uint8_t id)   { return rumo_ble_send_event(RUMO_EVT_SENSOR_FAILURE, &id, 1); }

/* Distances for the scene-description fusion. Call it at every sensor update
 * (about 10 Hz); it is only sent at 4 Hz, and only while the app subscribed.
 * Use RUMO_SENSOR_NO_READING for a sensor without a valid echo. */
void rumo_ble_send_sensor(uint16_t front_cm, uint16_t top_cm);

/* Button gesture "hold 10 s while charging": accept a new phone for 60 s. */
void rumo_ble_open_pairing_window(void);
bool rumo_ble_pairing_window_is_open(void);

/* Paired phone connected AND link encrypted. */
bool rumo_ble_is_connected(void);

/* Configuration: defaults, flash, or the last write from the app. */
void rumo_ble_get_config(rumo_config_t *out);

/* Below 3.0 V: announce SHUTDOWN to the app, close the link, stop advertising.
 * Blocks for up to ~0.5 s. Call it just before the controlled shutdown. */
void rumo_ble_shutdown(void);

#ifdef __cplusplus
}
#endif
