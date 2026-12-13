// PLACEHOLDER.
// Replace this file with Bernardo's final firmware ("código final.txt" in the
// Software-PEE repository, Firmware/sensores/), renamed to main.cpp, and apply
// the changes listed in ../../INTEGRACAO_FIRMWARE.md (section 3).
//
// The minimal sketch below only proves that the project builds and that the
// BLE module runs next to the Arduino core.
#include <Arduino.h>
#include "rumo_ble.h"

void setup() {
  Serial.begin(115200);
  rumo_ble_init();
  rumo_ble_open_pairing_window();   // test only: lets a phone pair after boot
}

void loop() {
  rumo_ble_msg_t m;
  while (rumo_ble_poll(&m)) {
    Serial.printf("[BLE] message %d\n", (int)m.type);
  }
  rumo_ble_set_status(100, false, RUMO_STATE_ACTIVE);
  delay(10);
}
