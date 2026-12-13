/*
 * RUMO - bench test of the BLE link (cane side).
 *
 * Needs only the ESP32-S3 board and a phone with nRF Connect (or the RUMO app).
 * The BLE module (components/rumo_ble) is the real, final one. Everything
 * else here is SIMULATED: battery, sensors, motors and buzzer are log lines.
 *
 * Button: the BOOT button of the dev board (GPIO0). On the real handle the
 * button is GPIO2: change PIN_BUTTON.
 *   short press        -> BATTERY_REQUEST
 *   double press       -> SCENE_REQUEST
 *   hold 1 s           -> Compass Lock on/off (state only)
 *   hold 3 s           -> 5 s SOS countdown; any press cancels it
 *   hold 10 s charging -> pairing window (charging = GPIO21 to 3V3, NEVER 5 V)
 *   press during the "Are you OK?" prompt -> USER_OK
 *
 * Keys typed in the serial monitor (idf.py monitor):
 *   d dropped   u picked up   f possible fall   m magnetic disturbance
 *   s sensor failure   l battery to 14 %   p open pairing window   x shutdown
 *
 * TEST_PAIRING_AT_BOOT = 1 opens the pairing window at every boot, so the
 * first test does not need the charging wire. Set it to 0 in the real firmware.
 */
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "rumo_ble.h"

#define TEST_PAIRING_AT_BOOT  1

#define PIN_BUTTON        GPIO_NUM_0    /* BOOT button; GPIO2 on the handle */
#define PIN_5V_DETECT     GPIO_NUM_21   /* 3V3 = charging (bench)           */

#define DEBOUNCE_MS       40
#define DOUBLE_PRESS_MS   350
#define COMPASS_PRESS_MS  1000
#define SOS_HOLD_MS       3000
#define PAIR_HOLD_MS      10000
#define SOS_COUNTDOWN_MS  5000
#define LOW_BATTERY_PCT   15

static const char *TAG = "teste";

static int64_t ms(void) { return esp_timer_get_time() / 1000; }

/* ---------------- simulated cane ---------------- */
static rumo_state_t g_state = RUMO_STATE_ACTIVE, g_before_sos = RUMO_STATE_ACTIVE;
static uint8_t g_battery = 100;
static bool    g_low_sent, g_siren;
static int64_t g_sos_countdown_end;      /* 0 = no countdown           */
static int64_t g_fall_prompt_end;        /* 0 = no "Are you OK?" prompt */
static volatile char g_key;              /* last key from the monitor   */

static void haptic(const char *what) { ESP_LOGI("haptic", ">>> %s", what); }

static void siren(bool on)
{
    if (g_siren == on) return;
    g_siren = on;
    ESP_LOGW("buzzer", ">>> siren %s", on ? "ON" : "OFF");
    rumo_ble_set_siren(on);
}

static bool charging(void) { return gpio_get_level(PIN_5V_DETECT) == 1; }

static void enter_sos(uint8_t origin)
{
    if (g_state != RUMO_STATE_SOS) g_before_sos = g_state;
    g_state = RUMO_STATE_SOS;
    g_fall_prompt_end = 0;
    rumo_ble_send_sos(origin);
    /* D2.a 5.4: SOS with no BLE link -> siren to call people nearby */
    if (!rumo_ble_is_connected()) siren(true);
    ESP_LOGW(TAG, "SOS (origin %u) %s", origin,
             rumo_ble_is_connected() ? "sent to the phone" : "kept, no link: siren");
}

static void leave_sos(void)
{
    g_state = g_before_sos;
    siren(false);
}

/* ---------------- button: debounce + gestures ---------------- */
static void on_short_press(void)
{
    if (g_fall_prompt_end) {                     /* answer to "Are you OK?" */
        g_fall_prompt_end = 0;
        g_state = RUMO_STATE_DROPPED;
        rumo_ble_send_event(RUMO_EVT_USER_OK, NULL, 0);
        haptic("user OK");
        return;
    }
    rumo_ble_send_battery_request(g_battery);
    ESP_LOGI(TAG, "battery request (%u %%)", g_battery);
}

static void on_double_press(void)
{
    rumo_config_t c;
    rumo_ble_get_config(&c);
    if (!(c.gesture_flags & RUMO_GESTURE_DOUBLE_PRESS_SCENE)) return;
    rumo_ble_send_event(RUMO_EVT_SCENE_REQUEST, NULL, 0);
    ESP_LOGI(TAG, "scene description requested");
}

static void on_long_press(void)
{
    if (g_state == RUMO_STATE_ACTIVE) g_state = RUMO_STATE_COMPASS_LOCK;
    else if (g_state == RUMO_STATE_COMPASS_LOCK) g_state = RUMO_STATE_ACTIVE;
    ESP_LOGI(TAG, "Compass Lock %s", g_state == RUMO_STATE_COMPASS_LOCK ? "ON" : "OFF");
}

static void button_update(void)
{
    static bool stable_down, last_raw;
    static int64_t t_change, t_down, single_deadline;
    static bool pending_single, sos_fired, pair_fired, press_consumed;

    int64_t now = ms();
    bool raw = gpio_get_level(PIN_BUTTON) == 0;
    if (raw != last_raw) { last_raw = raw; t_change = now; }

    if (now - t_change >= DEBOUNCE_MS && raw != stable_down) {
        stable_down = raw;
        if (stable_down) {                               /* pressed */
            t_down = now;
            sos_fired = pair_fired = press_consumed = false;
            if (g_sos_countdown_end) {                   /* cancel the countdown */
                g_sos_countdown_end = 0;
                press_consumed = true;
                haptic("SOS countdown cancelled");
            }
        } else if (!press_consumed && !sos_fired && !pair_fired) {   /* released */
            int64_t held = now - t_down;
            if (held >= COMPASS_PRESS_MS) {
                pending_single = false;
                on_long_press();
            } else if (pending_single) {
                pending_single = false;
                on_double_press();
            } else if (g_fall_prompt_end) {
                on_short_press();                        /* answer at once */
            } else {
                pending_single = true;
                single_deadline = now + DOUBLE_PRESS_MS;
            }
        }
    }

    if (stable_down && !press_consumed) {
        int64_t held = now - t_down;
        if (!sos_fired && !charging() && held >= SOS_HOLD_MS) {
            sos_fired = true;
            pending_single = false;
            g_sos_countdown_end = now + SOS_COUNTDOWN_MS;
            haptic("SOS countdown 5 s (press to cancel)");
        }
        if (!pair_fired && charging() && held >= PAIR_HOLD_MS) {
            pair_fired = true;
            rumo_ble_open_pairing_window();
        }
    }

    if (pending_single && now >= single_deadline) {
        pending_single = false;
        on_short_press();
    }
}

/* ---------------- messages from the BLE module ---------------- */
static void handle_ble(void)
{
    rumo_ble_msg_t m;
    while (rumo_ble_poll(&m)) {
        switch (m.type) {
        case RUMO_MSG_CONNECTED:       ESP_LOGI(TAG, "phone connected"); break;
        case RUMO_MSG_DISCONNECTED:    ESP_LOGI(TAG, "phone disconnected (expected)"); break;
        case RUMO_MSG_LINK_LOST:
            haptic("LINK LOST: 3 long pulses on all motors");   /* FR-C09 */
            ESP_LOGW(TAG, "link lost, reason 0x%x", m.reason);
            if (g_state == RUMO_STATE_SOS) siren(true);          /* SOS without link */
            break;
        case RUMO_MSG_PAIRING_OPEN:    haptic("short beep: pairing window open"); break;
        case RUMO_MSG_PAIRING_CLOSED:  ESP_LOGI(TAG, "pairing window closed"); break;
        case RUMO_MSG_PAIRED:          haptic("2 short pulses: phone paired"); break;
        case RUMO_MSG_CONFIG_CHANGED: {
            rumo_config_t c;
            rumo_ble_get_config(&c);
            ESP_LOGI(TAG, "config: motors %u%%, front %u cm, top %u cm, idle %u s, fall %u s / %u s, "
                     "compass %u%% %u min, gestures 0x%02x",
                     c.motor_intensity_pct, c.front_alert_cm, c.top_alert_cm, c.idle_timeout_s,
                     c.fall_timeout_s, c.fall_answer_s, c.compass_intensity_pct,
                     c.compass_limit_min, c.gesture_flags);
            break;
        }
        case RUMO_MSG_EVENT_DELIVERED:
            if (m.event == RUMO_EVT_SOS) { siren(false); haptic("SOS delivered"); }
            break;
        case RUMO_MSG_ESCALATION:
            siren(true);                                          /* FR-A11 */
            break;
        case RUMO_MSG_COMMAND:
            switch (m.cmd) {
            case RUMO_CMD_SIREN_ON:        siren(true);  break;
            case RUMO_CMD_SIREN_OFF:       siren(false); break;
            case RUMO_CMD_CANCEL_SOS:      if (g_state == RUMO_STATE_SOS) leave_sos(); break;
            case RUMO_CMD_HELP_ON_THE_WAY: siren(false); haptic("help on the way"); break;
            case RUMO_CMD_FALL_CONFIRM:    if (g_state == RUMO_STATE_POSSIBLE_FALL) enter_sos(RUMO_SOS_FROM_FALL_APP); break;
            case RUMO_CMD_FALL_CANCEL:
                if (g_state == RUMO_STATE_POSSIBLE_FALL) { g_fall_prompt_end = 0; g_state = RUMO_STATE_DROPPED; }
                break;
            default: break;
            }
            break;
        }
    }
}

/* ---------------- serial keys: simulate the other modules ---------------- */
static void key_task(void *arg)
{
    setvbuf(stdin, NULL, _IONBF, 0);             /* one key at a time */
    for (;;) {
        int c = getchar();
        if (c == EOF) { clearerr(stdin); vTaskDelay(pdMS_TO_TICKS(50)); continue; }
        if (c > ' ') g_key = (char)c;
    }
}

static void handle_key(void)
{
    char k = g_key;
    if (!k) return;
    g_key = 0;
    rumo_config_t cfg;
    rumo_ble_get_config(&cfg);
    switch (k) {
    case 'd':
        g_state = RUMO_STATE_DROPPED;
        rumo_ble_send_event(RUMO_EVT_CANE_DROPPED, NULL, 0);
        haptic("beacon beeping (cane dropped)");
        break;
    case 'u':
        g_fall_prompt_end = 0;
        g_state = RUMO_STATE_ACTIVE;
        rumo_ble_send_event(RUMO_EVT_CANE_PICKED_UP, NULL, 0);
        break;
    case 'f':
        g_state = RUMO_STATE_POSSIBLE_FALL;
        g_fall_prompt_end = ms() + (int64_t)cfg.fall_answer_s * 1000;
        rumo_ble_send_event(RUMO_EVT_POSSIBLE_FALL, NULL, 0);
        haptic("'Are you OK?' prompt: press the button to answer");
        break;
    case 'm': rumo_ble_send_event(RUMO_EVT_MAGNETIC_DISTURB, NULL, 0); break;
    case 's': rumo_ble_send_sensor_failure(0); break;
    case 'l': g_battery = 14; break;
    case 'p': rumo_ble_open_pairing_window(); break;
    case 'x':
        ESP_LOGW(TAG, "simulated shutdown (cell < 3.0 V)");
        rumo_ble_shutdown();
        break;
    default: ESP_LOGI(TAG, "keys: d u f m s l p x"); break;
    }
}

void app_main(void)
{
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << PIN_BUTTON, .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE, .pull_down_en = GPIO_PULLDOWN_DISABLE,
    };
    gpio_config(&io);
    io.pin_bit_mask = 1ULL << PIN_5V_DETECT;
    io.pull_up_en = GPIO_PULLUP_DISABLE;
    io.pull_down_en = GPIO_PULLDOWN_ENABLE;      /* bench only: the handle has a divider */
    gpio_config(&io);

    rumo_ble_init();
#if TEST_PAIRING_AT_BOOT
    rumo_ble_open_pairing_window();
#endif
    xTaskCreate(key_task, "keys", 2048, NULL, 2, NULL);
    ESP_LOGI(TAG, "ready. Keys: d u f m s l p x (see main_teste.c)");

    int64_t next_battery = ms() + 10000, next_sensor = 0;
    uint16_t fake_cm = 300;

    for (;;) {
        int64_t now = ms();
        button_update();
        handle_ble();
        handle_key();

        if (g_sos_countdown_end && now >= g_sos_countdown_end) {
            g_sos_countdown_end = 0;
            enter_sos(RUMO_SOS_FROM_BUTTON);
        }
        if (g_fall_prompt_end && now >= g_fall_prompt_end) {     /* nobody answered */
            g_fall_prompt_end = 0;
            enter_sos(RUMO_SOS_FROM_FALL_NO_ANSWER);
        }

        if (now >= next_battery) {                               /* -1 % every 10 s */
            next_battery = now + 10000;
            if (g_battery > 0 && !charging()) g_battery--;
            if (g_battery <= LOW_BATTERY_PCT && !g_low_sent) {
                g_low_sent = true;
                rumo_ble_send_low_battery(g_battery);
                haptic("low battery pattern");
            }
        }

        if (now >= next_sensor) {                                /* sensors at 10 Hz */
            next_sensor = now + 100;
            fake_cm = fake_cm <= 30 ? 300 : fake_cm - 3;
            rumo_ble_send_sensor(fake_cm, RUMO_SENSOR_NO_READING);   /* sent at 4 Hz */
        }

        rumo_state_t shown = charging() ? RUMO_STATE_CHARGING : g_state;
        rumo_ble_set_status(g_battery, charging(), shown);

        vTaskDelay(pdMS_TO_TICKS(10));
    }
}
