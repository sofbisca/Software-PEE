/* Minimal usage example (firmware/main/main.c). The button task, not shown,
 * calls ble_link_open_pairing_window() on "hold 10 s while charging". */
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "ble_link.h"

static QueueHandle_t cmd_q;

static void on_command(const uint8_t *d, size_t n)
{
    /* Runs in the BLE host task: just forward to the state machine. */
    uint8_t item[8] = {0};
    for (size_t i = 0; i < n && i < sizeof item; i++) item[i] = d[i];
    xQueueSend(cmd_q, item, 0);
}

static void on_pairing_window(bool open) { /* haptic task: short beep when open */ }

void app_main(void)
{
    cmd_q = xQueueCreate(8, 8);
    ble_link_callbacks_t cb = {
        .on_command = on_command,
        .on_pairing_window = on_pairing_window,
    };
    ble_link_init(&cb);

    /* later, from the state machine: */
    /* ble_link_send_event(RUMO_EVT_SOS, NULL, 0); */
}
