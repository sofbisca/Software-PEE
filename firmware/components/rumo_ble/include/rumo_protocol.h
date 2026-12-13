#pragma once
/*
 * RUMO BLE protocol, version 1 - cane side.
 *
 * Single source of truth: software_example_code/PROTOCOLO_BLE.md.
 * The app has the same values in app/lib/rumo_ble/rumo_protocol.dart.
 * Change the .md first, then BOTH files.
 *
 * Multi-byte fields are little-endian (the ESP32-S3 is little-endian too,
 * so the packed structs below can be sent as they are).
 */
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RUMO_PROTOCOL_VERSION  1
#define RUMO_BLE_FW_VERSION    "1.0.0"

/* ------------------------------------------------------------------ */
/* UUIDs: b0ebNNNN-0c18-4514-99cd-d3f76b34718f                         */
/* NimBLE wants the 16 bytes in little-endian order (reversed string). */
#define RUMO_UUID128_BYTES(nn) \
    0x8f, 0x71, 0x34, 0x6b, 0xf7, 0xd3, 0xcd, 0x99, \
    0x14, 0x45, 0x18, 0x0c, (nn), 0x00, 0xeb, 0xb0

#define RUMO_UUID_SERVICE_STR  "b0eb0000-0c18-4514-99cd-d3f76b34718f"
#define RUMO_UUID_STATUS       0x01   /* Read, Notify          */
#define RUMO_UUID_EVENTS       0x02   /* Indicate              */
#define RUMO_UUID_CONFIG       0x03   /* Read, Write           */
#define RUMO_UUID_COMMANDS     0x04   /* Write with response   */
#define RUMO_UUID_DEVINFO      0x05   /* Read                  */
#define RUMO_UUID_SENSOR       0x06   /* Notify (optional)     */

/* ------------------------------------------------------------------ */
/* Cane states (Status byte 2)                                          */
typedef enum {
    RUMO_STATE_ACTIVE        = 0,
    RUMO_STATE_COMPASS_LOCK  = 1,
    RUMO_STATE_SLEEP         = 2,
    RUMO_STATE_CHARGING      = 3,
    RUMO_STATE_DROPPED       = 4,
    RUMO_STATE_POSSIBLE_FALL = 5,
    RUMO_STATE_SOS           = 6,
    RUMO_STATE_SHUTDOWN      = 7,
} rumo_state_t;

/* Status flags (Status byte 1) */
#define RUMO_FLAG_CHARGING     0x01
#define RUMO_FLAG_SIREN        0x02
#define RUMO_FLAG_PAIRING      0x04

typedef struct __attribute__((packed)) {
    uint8_t battery_pct;
    uint8_t flags;
    uint8_t state;           /* rumo_state_t */
    uint8_t link_quality;    /* 0..100, filled in by the BLE module */
} rumo_status_t;

/* ------------------------------------------------------------------ */
/* Events (cane -> app, indications)                                    */
/* Frame: [code, seq, age_s lo, age_s hi, payload...]  (4..20 bytes)    */
typedef enum {
    RUMO_EVT_SOS              = 0x01, /* [origin], app ACK required     */
    RUMO_EVT_SOS_CANCELLED    = 0x02,
    RUMO_EVT_CANE_DROPPED     = 0x03,
    RUMO_EVT_CANE_PICKED_UP   = 0x04,
    RUMO_EVT_POSSIBLE_FALL    = 0x05, /* app ACK required               */
    RUMO_EVT_USER_OK          = 0x06,
    RUMO_EVT_SCENE_REQUEST    = 0x07,
    RUMO_EVT_BATTERY_REQUEST  = 0x08, /* [battery_pct]                  */
    RUMO_EVT_LOW_BATTERY      = 0x09, /* [battery_pct]                  */
    RUMO_EVT_SENSOR_FAILURE   = 0x0A, /* [sensor] 0 front, 1 top        */
    RUMO_EVT_MAGNETIC_DISTURB = 0x0B,
} rumo_event_t;

/* SOS origin (payload byte of RUMO_EVT_SOS) */
#define RUMO_SOS_FROM_BUTTON        0
#define RUMO_SOS_FROM_FALL_NO_ANSWER 1
#define RUMO_SOS_FROM_FALL_APP      2

#define RUMO_EVT_HEADER_LEN   4
#define RUMO_EVT_PAYLOAD_MAX  16      /* 4 + 16 = 20 = default ATT MTU - 3 */
#define RUMO_EVT_AGE_UNKNOWN  0xFFFF

/* ------------------------------------------------------------------ */
/* Commands (app -> cane, write with response)                          */
typedef enum {
    RUMO_CMD_ACK_EVENT       = 0x01, /* [01, seq, deadline_s lo, hi]     */
    RUMO_CMD_SIREN_ON        = 0x02,
    RUMO_CMD_SIREN_OFF       = 0x03,
    RUMO_CMD_CANCEL_SOS      = 0x04,
    RUMO_CMD_HELP_ON_THE_WAY = 0x05,
    RUMO_CMD_FALL_CONFIRM    = 0x06,
    RUMO_CMD_FALL_CANCEL     = 0x07,
} rumo_cmd_t;

/* ------------------------------------------------------------------ */
/* Configuration (read / write), 16 bytes                               */
#define RUMO_CONFIG_VERSION   1

#define RUMO_GESTURE_DOUBLE_PRESS_SCENE  0x01
#define RUMO_GESTURE_LONG_PRESS_COMPASS  0x02

typedef struct __attribute__((packed)) {
    uint8_t  version;                /* = 1                              */
    uint8_t  motor_intensity_pct;    /* 10..100, default 80              */
    uint16_t front_alert_cm;         /* 20..450, default 250             */
    uint16_t top_alert_cm;           /* 20..450, default 150             */
    uint16_t idle_timeout_s;         /* 30..3600, default 300 -> SLEEP   */
    uint16_t fall_timeout_s;         /* 10..300, default 45              */
    uint16_t fall_answer_s;          /* 10..120, default 30              */
    uint8_t  compass_intensity_pct;  /* 10..100, default 40              */
    uint8_t  compass_limit_min;      /* 1..10, default 3 (FR-C05)        */
    uint8_t  gesture_flags;          /* RUMO_GESTURE_*, default 0x03     */
    uint8_t  reserved;               /* 0                                */
} rumo_config_t;

#ifdef __cplusplus
#define RUMO_STATIC_ASSERT static_assert
#else
#define RUMO_STATIC_ASSERT _Static_assert
#endif
RUMO_STATIC_ASSERT(sizeof(rumo_status_t) == 4,  "Status must be 4 bytes");
RUMO_STATIC_ASSERT(sizeof(rumo_config_t) == 16, "Configuration must be 16 bytes");

/* ------------------------------------------------------------------ */
/* Sensor data (notify), 4 bytes                                        */
#define RUMO_SENSOR_NO_READING  0xFFFF
#define RUMO_SENSOR_PERIOD_MS   250   /* 4 Hz (D3.a: 2-5 Hz) */

typedef struct __attribute__((packed)) {
    uint16_t front_cm;
    uint16_t top_cm;
} rumo_sensor_t;

#ifdef __cplusplus
}
#endif
