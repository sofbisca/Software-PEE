#pragma once
// Small helpers between Bernardo's firmware and the BLE module.
// Include this file in main.cpp RIGHT AFTER the "enum CaneState" definition
// (section 3 of the firmware), because it uses the CaneState names.
#include "rumo_ble.h"

// CaneState (firmware) -> rumo_state_t (BLE protocol, PROTOCOLO_BLE.md section 2)
inline rumo_state_t rumoState(CaneState s) {
  switch (s) {
    case STATE_COMPASS_LOCK:  return RUMO_STATE_COMPASS_LOCK;
    case STATE_SLEEP:         return RUMO_STATE_SLEEP;
    case STATE_CHARGING:      return RUMO_STATE_CHARGING;
    case STATE_DROPPED:       return RUMO_STATE_DROPPED;
    case STATE_POSSIBLE_FALL: return RUMO_STATE_POSSIBLE_FALL;
    case STATE_SOS:           return RUMO_STATE_SOS;
    case STATE_BOOT:
    case STATE_ACTIVE:
    default:                  return RUMO_STATE_ACTIVE;
  }
}

// Approximate state of charge of one Li-ion cell at rest (3.0 V = 0 %,
// 4.2 V = 100 %). Good enough for "battery at 60 %"; refine on the bench.
inline uint8_t batteryPercent(float v) {
  static const float V[] = {3.00f, 3.45f, 3.68f, 3.74f, 3.80f, 3.87f, 3.95f, 4.05f, 4.20f};
  static const uint8_t P[] = {0, 5, 15, 25, 40, 55, 70, 85, 100};
  if (v <= V[0]) return 0;
  for (int i = 1; i < 9; i++) {
    if (v <= V[i]) return (uint8_t)(P[i - 1] + (v - V[i - 1]) * (P[i] - P[i - 1]) / (V[i] - V[i - 1]));
  }
  return 100;
}

// Filtered distance in mm -> cm for the Sensor data characteristic.
inline uint16_t sensorCm(uint16_t mm, bool ok) {
  return ok ? (uint16_t)((mm + 5) / 10) : RUMO_SENSOR_NO_READING;
}
