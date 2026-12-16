// =====================================================
// RUMO - firmware final da pega (ESP32-S3-DevKitC-1 v1.1)
//
// Base: "código final" do Bernardo (Firmware/sensores, 12/12/2026), com o
// módulo BLE partilhado (components/rumo_ble) integrado como descrito em
// ../../Integrar_BLE.md, secção 3.
//
// Correções em relação ao "código final" (marcadas no código com [FIX n],
// os números são os da tabela da secção 4 do Integrar_BLE.md):
//   [FIX 1]  deteção do carregador no GPIO21 (era 38; na DevKitC-1 v1.1 o
//            GPIO38 é o LED RGB)
//   [FIX 2]  alimentação dos sensores (GPIO14, P-MOSFET, ativo a LOW): ligada
//            no arranque e desligada em SLEEP e CHARGING
//   [FIX 3]  gesto de emparelhamento: botão 10 s com o carregador ligado
//   [FIX 4]  pressão curta / dupla enviam eventos à app (bateria em %)
//   [FIX 5]  sirene só quando pedida (SOS sem ligação, app ou escalamento)
//   [FIX 6]  aviso local "Está bem?" em POSSIBLE FALL (vibração + bips)
//   [FIX 7]  padrão de ligação perdida (3 impulsos longos)
//   [FIX 8]  bateria em %, corte a 3,0 V com deep sleep (acorda no GPIO21)
//   [FIX 9]  tempos e limites de distância vindos da configuração da app
//            (IDLE_TIMEOUT por omissão 300 s; o código tinha 30 s)
//   [FIX 10] Compass Lock com limite de tempo (por omissão 3 min, FR-C05)
//   [FIX 11] game rotation vector, como no relatório (opção de compilação
//            USE_GAME_ROTATION_VECTOR)
//   [FIX 12] com o vetor absoluto, a perturbação magnética suspende o
//            Compass Lock e retoma-o (antes desligava-o de vez)
//   [FIX 13] duty dos motores compensado pela tensão da bateria
//            (impulsos D = 3 V / Vbat; padrões contínuos D = (3 V / Vbat)^2)
//   [FIX 14] BNO085 com relatórios parados em CHARGING
//   [FIX 16] pinos de modo dos A02YYUW (IO18, IO16) mantidos a LOW (saída
//            em tempo real); antes eram TX da UART, que fica a HIGH em
//            repouso e seleciona a saída processada (mais lenta)
//   [FIX 17] a pressão curta depois de um toque longo passava 0 V
//   [FIX 18] o heading de referência do Compass Lock era reposto a cada ciclo
//            (setCompassEnabled chamado em todos os loops), por isso o desvio
//            era sempre zero; agora só é fixado ao ativar
//   O ponto 15 (tudo num único loop) fica como está: funciona, e o BLE já
//   corre na sua própria tarefa.
//
// Tudo o que está marcado com CHECK tem de ser confirmado na bancada.
// =====================================================
#include <Arduino.h>
#include <SPI.h>
#include <math.h>
#include <Adafruit_BNO08x.h>
#include "esp_sleep.h"

// =====================================================
// 1. PINOS (ESP32-S3 - esquema v11, Tabela de interfaces do D3.a)
// =====================================================
#define BATTERY_PIN   1     // ADC1_CH0, divisor 100k/100k
#define BUTTON_PIN    2     // pull-up R21 100k
#define BUZZER_PIN    3

#define MOTOR_FRONT   4
#define MOTOR_TOP     5
#define MOTOR_LEFT    6
#define MOTOR_RIGHT   7

#define BNO_RST       8
#define BNO_INT       9
#define BNO_CS        10
#define BNO_MOSI      11
#define BNO_SCK       12
#define BNO_MISO      13
#define BNO_WAKE      47

#define SENSOR_PWR_EN 14    // [FIX 2] P-MOSFET Q6 da alimentação dos sensores: LOW = ligado

#define TOP_RX        15
#define TOP_MODE      16    // [FIX 16] pino de modo (RX do sensor): LOW = saída em tempo real
#define FRONT_RX      17
#define FRONT_MODE    18    // [FIX 16]

#define CHARGING_PIN  21    // [FIX 1] era 38. Divisor 100k/150k a partir do VIN (RTC GPIO)

// [FIX 11] 1 = game rotation vector (sem magnetómetro, como no relatório);
//          0 = rotation vector absoluto (com magnetómetro e deteção de perturbação)
#define USE_GAME_ROTATION_VECTOR 1

// =====================================================
// 2. CONSTANTES E TEMPOS (DOS CODIGOS INDIVIDUAIS)
// =====================================================
#define SENSOR_BAUD            9600
#define MIN_DISTANCE_MM        200
#define MAX_DISTANCE_MM        4500
#define SENSOR_TIMEOUT_MS      1000
#define SENSOR_WARMUP_MS       2000   // [FIX 2] sem aviso de erro logo a seguir a ligar os sensores
#define FILTER_SIZE            3

#define PWM_FREQUENCY          20000
#define PWM_RESOLUTION         8
#define PWM_FULL               255
#define MOTOR_RATED_V          3.0f   // [FIX 13] tensão nominal dos motores ERM
#define COMPASS_REDUCED_FACTOR 0.25f
#define PULSE_DURATION         100
#define INTERLEAVE_TIME        100

#define BATTERY_DIVIDER_RATIO  2.0f
#define BATTERY_SAMPLES        10
#define BATTERY_LOW_VOLTAGE    3.30f
#define BATTERY_CRITICAL_VOLT  3.10f
#define BATTERY_SHUTDOWN_VOLT  3.00f
#define SHUTDOWN_CONFIRM_MS    10000  // [FIX 8] 10 s seguidos abaixo de 3,0 V antes de desligar
#define CHARGING_DEBOUNCE_MS   500

#define PAIRING_PRESS_TIME     10000  // [FIX 3]
#define LINK_LOST_PATTERN_MS   3000   // [FIX 7]
#define COMPASS_END_PATTERN_MS 600    // [FIX 10]

const float G = 9.80665f;
const float LIMITE_QUEDA_LIVRE = 0.35f;
const float LIMITE_IMPACTO     = 1.80f;
const float LIMITE_HORIZONTAL  = 0.35f;
const float LIMITE_VERTICAL    = 0.85f;
const float LIMITE_MOVIMENTO   = 0.10f;
const float LIMITE_VAR_GRAV    = 0.05f;
const int   EIXO_CANA          = 2; // 0=X, 1=Y, 2=Z  -- CHECK com a IMU montada na pega

const float DEADBAND_DEG       = 3.0f;
const float MAX_CORR_DEG       = 30.0f;
const uint8_t MIN_MAG_ACC      = 2;

const unsigned long DEBOUNCE_TIME       = 40;
const unsigned long DOUBLE_PRESS_TIME   = 350;
const unsigned long COMPASS_PRESS_TIME  = 1000;
const unsigned long SOS_PRESS_TIME      = 3000;
const unsigned long SOS_COUNTDOWN_TIME  = 5000;

HardwareSerial SensorFront(1);
HardwareSerial SensorTop(2);
Adafruit_BNO08x bno(BNO_RST);
sh2_SensorValue_t sensorValue;

// =====================================================
// 3. TIPOS E ESTADOS (FIGURA 6.2 + CODE_STATEMANAGER)
// =====================================================
enum CaneState {
  STATE_BOOT,
  STATE_ACTIVE,
  STATE_COMPASS_LOCK,
  STATE_SLEEP,
  STATE_CHARGING,
  STATE_DROPPED,
  STATE_POSSIBLE_FALL,
  STATE_SOS
};

#include "rumo_ble_glue.h"   // usa os nomes de CaneState

// Configuração vinda da app (valores por omissão até lá; ver rumo_protocol.h)
rumo_config_t cfg;

// [FIX 9] tempos que passam a vir da configuração
#define IDLE_TIMEOUT_MS   ((unsigned long)cfg.idle_timeout_s * 1000UL)   // 300 s por omissão
#define DROPPED_FALL_MS   ((unsigned long)cfg.fall_timeout_s * 1000UL)   // 45 s
#define FALL_ANSWER_MS    ((unsigned long)cfg.fall_answer_s  * 1000UL)   // 30 s
#define COMPASS_LIMIT_MS  ((unsigned long)cfg.compass_limit_min * 60000UL) // 3 min

// [FIX 5] sirene: só por pedido (SOS sem ligação, comando da app, escalamento)
bool g_sirenOn = false;
inline void setSiren(bool on) {
  if (g_sirenOn != on) Serial.println(on ? "[SIRENE] ON" : "[SIRENE] OFF");
  g_sirenOn = on;
  rumo_ble_set_siren(on);
}

enum AlertLevel {
  ALERT_NONE,
  ALERT_LOW,
  ALERT_MEDIUM,
  ALERT_HIGH,
  ALERT_CRITICAL
};

enum TurnDirection {
  TURN_NONE,
  TURN_LEFT,
  TURN_RIGHT
};

enum SystemMsg {
  SYS_NONE,
  SYS_LOW_BATTERY,
  SYS_SENSOR_ERROR,
  SYS_SOS_COUNTDOWN,
  SYS_LINK_LOST,     // [FIX 7]
  SYS_COMPASS_END    // [FIX 10]
};

// =====================================================
// 4. MODULO OBSTACULOS (BASEADO EM code_deteçao_obstaculos)
// =====================================================
struct UltrasonicSensor {
  uint16_t rawMm = 0;
  uint16_t filteredMm = 0;
  uint16_t samples[FILTER_SIZE] = {0};
  uint8_t sampleIdx = 0;
  uint8_t sampleCount = 0;
  unsigned long lastValidMs = 0;
  bool ok = false;
  AlertLevel alert = ALERT_NONE;
};

class UltrasonicModule {
  UltrasonicSensor frontData;
  UltrasonicSensor topData;
  uint8_t fFrame[4], tFrame[4];
  uint8_t fLen = 0, tLen = 0;
  bool powered = false;
  unsigned long tPowerOn = 0;

  uint16_t median3(const UltrasonicSensor& s) {
    uint16_t v[FILTER_SIZE];
    for (uint8_t i = 0; i < s.sampleCount; i++) v[i] = s.samples[i];
    for (uint8_t i = 0; i < s.sampleCount; i++) {
      for (uint8_t j = i + 1; j < s.sampleCount; j++) {
        if (v[j] < v[i]) { uint16_t tmp = v[i]; v[i] = v[j]; v[j] = tmp; }
      }
    }
    return v[s.sampleCount / 2];
  }

  void parseByte(HardwareSerial& port, UltrasonicSensor& s, uint8_t* frame, uint8_t& len) {
    while (port.available() > 0) {
      uint8_t b = port.read();
      if (len == 0) {
        if (b == 0xFF) { frame[0] = b; len = 1; }
        continue;
      }
      frame[len++] = b;
      if (len == 4) {
        uint8_t sum = (frame[0] + frame[1] + frame[2]) & 0xFF;
        if (sum == frame[3]) {
          uint16_t dist = ((uint16_t)frame[1] << 8) | frame[2];
          if (dist >= MIN_DISTANCE_MM && dist <= MAX_DISTANCE_MM) {
            s.rawMm = dist;
            s.lastValidMs = millis();
            s.samples[s.sampleIdx] = dist;
            s.sampleIdx = (s.sampleIdx + 1) % FILTER_SIZE;
            if (s.sampleCount < FILTER_SIZE) s.sampleCount++;
            s.filteredMm = median3(s);
            s.ok = true;
          }
          len = 0;
        } else {
          int8_t next0xFF = -1;
          for (uint8_t i = 1; i < 4; i++) {
            if (frame[i] == 0xFF) { next0xFF = i; break; }
          }
          if (next0xFF >= 0) {
            uint8_t rem = 4 - next0xFF;
            for (uint8_t i = 0; i < rem; i++) frame[i] = frame[next0xFF + i];
            len = rem;
          } else {
            len = 0;
          }
        }
      }
    }
  }

  // [FIX 9] limites em frações do limite configurado na app; com os valores
  // por omissão (250 cm / 150 cm) dá exatamente os números do código original
  AlertLevel classify(uint16_t mm, bool isFront) {
    uint32_t L = (uint32_t)(isFront ? cfg.front_alert_cm : cfg.top_alert_cm) * 10UL;   // mm
    if (isFront) {
      if (mm > L)            return ALERT_NONE;      // 2500
      if (mm > L * 60 / 100) return ALERT_LOW;       // 1500
      if (mm > L * 32 / 100) return ALERT_MEDIUM;    //  800
      if (mm > L * 16 / 100) return ALERT_HIGH;      //  400
      return ALERT_CRITICAL;
    } else {
      if (mm > L)            return ALERT_NONE;      // 1500
      if (mm > L * 2 / 3)    return ALERT_LOW;       // 1000
      if (mm > L * 2 / 5)    return ALERT_MEDIUM;    //  600
      if (mm > L / 5)        return ALERT_HIGH;      //  300
      return ALERT_CRITICAL;
    }
  }

  void resetSensor(UltrasonicSensor& s) {
    s.sampleCount = 0; s.sampleIdx = 0; s.lastValidMs = 0;
    s.ok = false; s.alert = ALERT_NONE;
  }

public:
  void begin() {
    // [FIX 16] só RX na UART; o RX do sensor é o pino de modo, mantido a LOW
    pinMode(FRONT_MODE, OUTPUT);
    digitalWrite(FRONT_MODE, LOW);
    pinMode(TOP_MODE, OUTPUT);
    digitalWrite(TOP_MODE, LOW);
    SensorFront.begin(SENSOR_BAUD, SERIAL_8N1, FRONT_RX, -1);
    SensorTop.begin(SENSOR_BAUD, SERIAL_8N1, TOP_RX, -1);

    pinMode(SENSOR_PWR_EN, OUTPUT);
    digitalWrite(SENSOR_PWR_EN, HIGH);   // desligado até setPower(true)
    powered = false;
  }

  // [FIX 2] liga/desliga a alimentação dos dois sensores (P-MOSFET, LOW = ligado)
  // CHECK na bancada: arranque suave (C6, R20/R22) e queda do VSYS ao ligar
  void setPower(bool on, unsigned long now) {
    if (on == powered) return;
    powered = on;
    digitalWrite(SENSOR_PWR_EN, on ? LOW : HIGH);
    if (on) tPowerOn = now;
    resetSensor(frontData);
    resetSensor(topData);
    Serial.println(on ? "[SENSORES] Alimentacao ligada" : "[SENSORES] Alimentacao desligada");
  }

  void update(unsigned long now) {
    parseByte(SensorFront, frontData, fFrame, fLen);
    parseByte(SensorTop, topData, tFrame, tLen);

    if (frontData.lastValidMs == 0 || (now - frontData.lastValidMs) > SENSOR_TIMEOUT_MS) {
      frontData.ok = false;
      frontData.alert = ALERT_NONE;
    } else {
      frontData.ok = true;
      frontData.alert = classify(frontData.filteredMm, true);
    }

    if (topData.lastValidMs == 0 || (now - topData.lastValidMs) > SENSOR_TIMEOUT_MS) {
      topData.ok = false;
      topData.alert = ALERT_NONE;
    } else {
      topData.ok = true;
      topData.alert = classify(topData.filteredMm, false);
    }
  }

  AlertLevel getFrontAlert() const { return frontData.alert; }
  AlertLevel getTopAlert() const { return topData.alert; }
  bool isPowered() const { return powered; }
  // [FIX 2] erro só com os sensores ligados há mais do que o tempo de arranque
  bool warmedUp(unsigned long now) const { return powered && (now - tPowerOn) >= SENSOR_WARMUP_MS; }
  bool hasSensorError(unsigned long now) const { return warmedUp(now) && (!frontData.ok || !topData.ok); }
  bool frontOk() const { return frontData.ok; }
  bool topOk()   const { return topData.ok; }
  uint16_t frontMm() const { return frontData.filteredMm; }
  uint16_t topMm()   const { return topData.filteredMm; }
};

// =====================================================
// 5. MODULO IMU (COMPASS LOCK + QUEDA/IMOBILIDADE)
// =====================================================
class ImuModule {
  enum DropPhase { PHASE_NONE, PHASE_FREEFALL, PHASE_WAIT_IMPACT, PHASE_CONFIRM };

  bool ok = false;
  bool lowPower = false;
  float ax = 0, ay = 0, az = 0;
  float gx = 0, gy = 0, gz = 0;
  float lx = 0, ly = 0, lz = 0;
  float headingDeg = 0.0f;
  uint8_t magAccuracy = 3;

  bool compassEnabled = false;
  float refHeading = 0.0f;
  TurnDirection turnDir = TURN_NONE;
  uint8_t turnIntensity = 0;
  bool magneticDisturbance = false;
  bool disturbanceStartEvent = false;

  DropPhase dropPhase = PHASE_NONE;
  unsigned long tFreefall = 0;
  unsigned long tImpact = 0;
  unsigned long tConfirm = 0;
  float lastGX = 0, lastGY = 0, lastGZ = 0;
  bool gravInit = false;

  bool dropDetectedEvent = false;
  bool pickedUpEvent = false;
  bool motionDetectedEvent = false;

#if USE_GAME_ROTATION_VECTOR
  static const sh2_SensorId_t ORIENT_ID = SH2_GAME_ROTATION_VECTOR;
#else
  static const sh2_SensorId_t ORIENT_ID = SH2_ROTATION_VECTOR;
#endif

  void enableReports() {
    bno.enableReport(SH2_ACCELEROMETER, 10000);
    bno.enableReport(SH2_GRAVITY, 10000);
    bno.enableReport(SH2_LINEAR_ACCELERATION, 10000);
    bno.enableReport(ORIENT_ID, 20000);   // [FIX 11]
  }

  // [FIX 14] intervalo 0 = relatório parado (SH-2). CHECK: corrente em CHARGING
  void disableReports() {
    bno.enableReport(SH2_ACCELEROMETER, 0);
    bno.enableReport(SH2_GRAVITY, 0);
    bno.enableReport(SH2_LINEAR_ACCELERATION, 0);
    bno.enableReport(ORIENT_ID, 0);
  }

  float normalizeDeg(float d) {
    while (d < 0.0f) d += 360.0f;
    while (d >= 360.0f) d -= 360.0f;
    return d;
  }

  float angularError(float refD, float curD) {
    float err = refD - curD;
    while (err > 180.0f) err -= 360.0f;
    while (err < -180.0f) err += 360.0f;
    return err;
  }

  bool isHorizontal() {
    float mg = sqrt(gx * gx + gy * gy + gz * gz);
    if (mg < 7.0f) return false;
    float axis = (EIXO_CANA == 0) ? gx : ((EIXO_CANA == 1) ? gy : gz);
    return (fabs(axis) / mg) < LIMITE_HORIZONTAL;
  }

  bool isVertical() {
    float mg = sqrt(gx * gx + gy * gy + gz * gz);
    if (mg < 7.0f) return false;
    float axis = (EIXO_CANA == 0) ? gx : ((EIXO_CANA == 1) ? gy : gz);
    return (fabs(axis) / mg) > LIMITE_VERTICAL;
  }

public:
  bool begin() {
    pinMode(BNO_WAKE, OUTPUT);
    digitalWrite(BNO_WAKE, HIGH);        // P0 a HIGH antes do reset: seleciona SPI
    SPI.begin(BNO_SCK, BNO_MISO, BNO_MOSI, BNO_CS);
    ok = bno.begin_SPI(BNO_CS, BNO_INT, &SPI);
    if (ok) enableReports();
    return ok;
  }

  // [FIX 14]
  void setLowPower(bool lp) {
    if (!ok || lp == lowPower) return;
    lowPower = lp;
    if (lp) disableReports(); else enableReports();
  }

  void setCompassEnabled(bool enable) {
    if (enable == compassEnabled) return;   // só nas transições (antes o heading de referência era reposto a cada ciclo)
    compassEnabled = enable;
    if (enable) {
      refHeading = normalizeDeg(headingDeg);
      magneticDisturbance = false;
    } else {
      turnDir = TURN_NONE;
      turnIntensity = 0;
      magneticDisturbance = false;
    }
  }

  void update(unsigned long now, bool monitoringDrop, bool checkingPickup) {
    dropDetectedEvent = false;
    pickedUpEvent = false;
    motionDetectedEvent = false;
    disturbanceStartEvent = false;

    if (!ok || lowPower) return;
    if (bno.wasReset()) enableReports();

    while (bno.getSensorEvent(&sensorValue)) {
      switch (sensorValue.sensorId) {
        case SH2_ACCELEROMETER:
          ax = sensorValue.un.accelerometer.x;
          ay = sensorValue.un.accelerometer.y;
          az = sensorValue.un.accelerometer.z;
          break;
        case SH2_GRAVITY:
          gx = sensorValue.un.gravity.x;
          gy = sensorValue.un.gravity.y;
          gz = sensorValue.un.gravity.z;
          break;
        case SH2_LINEAR_ACCELERATION:
          lx = sensorValue.un.linearAcceleration.x;
          ly = sensorValue.un.linearAcceleration.y;
          lz = sensorValue.un.linearAcceleration.z;
          break;
#if USE_GAME_ROTATION_VECTOR
        case SH2_GAME_ROTATION_VECTOR: {
          float qw = sensorValue.un.gameRotationVector.real;
          float qx = sensorValue.un.gameRotationVector.i;
          float qy = sensorValue.un.gameRotationVector.j;
          float qz = sensorValue.un.gameRotationVector.k;
          float yaw = atan2(2.0f * (qw * qz + qx * qy), 1.0f - 2.0f * (qy * qy + qz * qz));
          headingDeg = normalizeDeg(yaw * 180.0f / PI);
          magAccuracy = 3;                 // sem magnetómetro: não há perturbação magnética
          break;
        }
#else
        case SH2_ROTATION_VECTOR: {
          float qw = sensorValue.un.rotationVector.real;
          float qx = sensorValue.un.rotationVector.i;
          float qy = sensorValue.un.rotationVector.j;
          float qz = sensorValue.un.rotationVector.k;
          float yaw = atan2(2.0f * (qw * qz + qx * qy), 1.0f - 2.0f * (qy * qy + qz * qz));
          headingDeg = normalizeDeg(yaw * 180.0f / PI);
          magAccuracy = sensorValue.status & 0x03;
          break;
        }
#endif
      }
    }

    float linG = sqrt(lx * lx + ly * ly + lz * lz) / G;
    if (linG >= LIMITE_MOVIMENTO) {
      motionDetectedEvent = true;
    }

    // Compass Lock
    turnDir = TURN_NONE;
    turnIntensity = 0;
    if (compassEnabled) {
      if (magAccuracy < MIN_MAG_ACC) {
        // [FIX 12] suspende (sem correção) e retoma quando a precisão volta;
        // a referência mantém-se
        if (!magneticDisturbance) disturbanceStartEvent = true;
        magneticDisturbance = true;
      } else {
        magneticDisturbance = false;
        float err = angularError(refHeading, headingDeg);
        if (fabs(err) > DEADBAND_DEG) {
          turnDir = (err > 0.0f) ? TURN_LEFT : TURN_RIGHT;
          float f = fabs(err) / MAX_CORR_DEG;
          if (f > 1.0f) f = 1.0f;
          turnIntensity = (uint8_t)(f * 100.0f);
        }
      }
    }

    // Detecao de queda (baseado em code_deteçao_queda)
    float accG = sqrt(ax * ax + ay * ay + az * az) / G;
    if (monitoringDrop) {
      switch (dropPhase) {
        case PHASE_NONE:
          if (accG < LIMITE_QUEDA_LIVRE) {
            tFreefall = now;
            dropPhase = PHASE_FREEFALL;
          }
          break;
        case PHASE_FREEFALL:
          if (accG >= LIMITE_QUEDA_LIVRE) {
            if (now - tFreefall >= 150) {
              tImpact = now;
              dropPhase = PHASE_WAIT_IMPACT;
            } else {
              dropPhase = PHASE_NONE;
            }
          }
          break;
        case PHASE_WAIT_IMPACT:
          if (accG > LIMITE_IMPACTO) {
            tConfirm = now;
            gravInit = false;
            dropPhase = PHASE_CONFIRM;
          } else if (now - tImpact > 3000) {
            dropPhase = PHASE_NONE;
          }
          break;
        case PHASE_CONFIRM:
          if (isVertical()) {
            dropPhase = PHASE_NONE;
          } else if (isHorizontal() && isStill()) {
            if (now - tConfirm >= 2000) {
              dropPhase = PHASE_NONE;
              dropDetectedEvent = true;
            }
          } else {
            tConfirm = now;
          }
          break;
      }
    } else {
      dropPhase = PHASE_NONE;
    }

    if (checkingPickup && isVertical()) {
      pickedUpEvent = true;
      gravInit = false;
    }
  }

  bool isStill() {
    float linG = sqrt(lx * lx + ly * ly + lz * lz) / G;
    float ngX = gx / G, ngY = gy / G, ngZ = gz / G;
    if (!gravInit) {
      lastGX = ngX; lastGY = ngY; lastGZ = ngZ;
      gravInit = true;
      return false;
    }
    bool stable = (fabs(ngX - lastGX) < LIMITE_VAR_GRAV) &&
                  (fabs(ngY - lastGY) < LIMITE_VAR_GRAV) &&
                  (fabs(ngZ - lastGZ) < LIMITE_VAR_GRAV);
    lastGX = ngX; lastGY = ngY; lastGZ = ngZ;
    return (linG < LIMITE_MOVIMENTO) && stable;
  }

  bool consumeDropEvent() { bool e = dropDetectedEvent; dropDetectedEvent = false; return e; }
  bool consumePickedUpEvent() { bool e = pickedUpEvent; pickedUpEvent = false; return e; }
  bool hasMotion() const { return motionDetectedEvent; }
  bool isMagneticDisturbance() const { return magneticDisturbance; }
  bool consumeDisturbanceStart() { bool e = disturbanceStartEvent; disturbanceStartEvent = false; return e; }
  TurnDirection getTurnDir() const { return turnDir; }
  uint8_t getTurnIntensity() const { return turnIntensity; }
};

// =====================================================
// 6. MODULO POWER (BASEADO EM code_power_manager)
// =====================================================
class PowerModule {
  float voltage = 4.0f;
  bool charging = false;
  bool prevChgRaw = false;
  unsigned long tChgChange = 0;
  unsigned long lastRead = 0;
  bool haveReading = false;
  unsigned long tBelowShutdown = 0;
  bool belowShutdown = false;

public:
  void begin() {
    pinMode(CHARGING_PIN, INPUT);        // divisor externo, sem pull interno
    analogReadResolution(12);
    analogSetPinAttenuation(BATTERY_PIN, ADC_11db);
    prevChgRaw = (digitalRead(CHARGING_PIN) == HIGH);
    charging = prevChgRaw;
    tChgChange = millis();
  }

  void update(unsigned long now) {
    bool rawChg = (digitalRead(CHARGING_PIN) == HIGH);
    if (rawChg != prevChgRaw) {
      prevChgRaw = rawChg;
      tChgChange = now;
    }
    if ((now - tChgChange) >= CHARGING_DEBOUNCE_MS) {
      charging = rawChg;
    }

    if (!haveReading || now - lastRead >= 1000) {
      lastRead = now;
      haveReading = true;
      uint32_t sum = 0;
      for (int i = 0; i < BATTERY_SAMPLES; i++) {
        sum += analogReadMilliVolts(BATTERY_PIN);
        delay(2);
      }
      voltage = ((float)sum / BATTERY_SAMPLES / 1000.0f) * BATTERY_DIVIDER_RATIO;   // CHECK: calibrar o ADC na bancada

      // [FIX 8] abaixo de 3,0 V durante 10 s seguidos, sem carregador
      if (!charging && voltage <= BATTERY_SHUTDOWN_VOLT) {
        if (!belowShutdown) { belowShutdown = true; tBelowShutdown = now; }
      } else {
        belowShutdown = false;
      }
    }
  }

  bool isCharging() const { return charging; }
  float getVoltage() const { return voltage; }
  uint8_t getPercent() const { return batteryPercent(voltage); }
  bool isLowBattery() const { return (!charging && voltage <= BATTERY_LOW_VOLTAGE); }
  bool shutdownNeeded(unsigned long now) const {
    return belowShutdown && !charging && (now - tBelowShutdown) >= SHUTDOWN_CONFIRM_MS;
  }
};

// =====================================================
// 7. MODULO HAPTIC + BUZZER (BASEADO EM code_haptic_manager)
// =====================================================
class ActuatorModule {
  unsigned long tInterleave = 0;
  bool frontSlot = true;
  unsigned long tSysMsg = 0;
  SystemMsg sysMsg = SYS_NONE;
  unsigned long tBuzzer = 0;
  bool buzzerOn = false;
  unsigned long tFallPrompt = 0;
  bool fallPromptRunning = false;
  uint8_t maxPulse = 180;   // duty máximo para impulsos
  uint8_t maxCont  = 127;   // duty máximo para padrões contínuos

  // [FIX 13] D = 3 V / Vbat para impulsos e D = (3 V / Vbat)^2 para padrões
  // contínuos (aquecimento do motor igual ao de 3 V contínuos)
  void updateDutyLimits(float vbat) {
    if (vbat < 2.5f) vbat = 2.5f;            // leitura inválida: não passar de 100 %
    float k = MOTOR_RATED_V / vbat;
    if (k > 1.0f) k = 1.0f;
    maxPulse = (uint8_t)(PWM_FULL * k);
    maxCont  = (uint8_t)(PWM_FULL * k * k);
  }

  // [FIX 9] intensidade global configurada na app (por omissão 80 %)
  uint8_t toDuty(uint8_t pct, bool continuous = false) {
    if (pct > 100) pct = 100;
    uint32_t maxD = continuous ? maxCont : maxPulse;
    return (uint8_t)((uint32_t)pct * cfg.motor_intensity_pct * maxD / 10000UL);
  }

  unsigned long periodMs(AlertLevel lvl) {
    switch (lvl) {
      case ALERT_LOW:      return 1000;
      case ALERT_MEDIUM:   return 400;
      case ALERT_HIGH:     return 200;
      case ALERT_CRITICAL: return 0;
      default:             return 0;
    }
  }

  uint8_t intensityFor(AlertLevel lvl) {
    switch (lvl) {
      case ALERT_LOW:      return 45;
      case ALERT_MEDIUM:   return 60;
      case ALERT_HIGH:     return 80;
      case ALERT_CRITICAL: return 100;
      default:             return 0;
    }
  }

  bool activePulse(AlertLevel lvl, unsigned long now) {
    if (lvl == ALERT_NONE) return false;
    if (lvl == ALERT_CRITICAL) return true;
    unsigned long p = periodMs(lvl);
    return (p > 0) && ((now % p) < PULSE_DURATION);
  }

  uint8_t obstacleDuty(AlertLevel lvl) {
    return toDuty(intensityFor(lvl), lvl == ALERT_CRITICAL);   // crítico = vibração contínua
  }

  void writeBuzzer(bool on) {
    buzzerOn = on;
    digitalWrite(BUZZER_PIN, on ? HIGH : LOW);
  }

public:
  void begin() {
    pinMode(BUZZER_PIN, OUTPUT);
    digitalWrite(BUZZER_PIN, LOW);
    ledcAttach(MOTOR_FRONT, PWM_FREQUENCY, PWM_RESOLUTION);
    ledcAttach(MOTOR_TOP, PWM_FREQUENCY, PWM_RESOLUTION);
    ledcAttach(MOTOR_LEFT, PWM_FREQUENCY, PWM_RESOLUTION);
    ledcAttach(MOTOR_RIGHT, PWM_FREQUENCY, PWM_RESOLUTION);
    stopAll();
  }

  void stopAll() {
    ledcWrite(MOTOR_FRONT, 0);
    ledcWrite(MOTOR_TOP, 0);
    ledcWrite(MOTOR_LEFT, 0);
    ledcWrite(MOTOR_RIGHT, 0);
    writeBuzzer(false);
  }

  void setSystemMsg(SystemMsg m, unsigned long now) {
    if (sysMsg != m) {
      sysMsg = m;
      tSysMsg = now;
    }
  }

  // Padrões curtos de confirmação (bloqueiam no máximo ~0,5 s; usados só em
  // eventos raros: emparelhamento aberto / concluído)
  void beep(unsigned long ms) {
    digitalWrite(BUZZER_PIN, HIGH); delay(ms); digitalWrite(BUZZER_PIN, LOW);
  }
  void shortPulses(uint8_t n) {
    for (uint8_t i = 0; i < n; i++) {
      ledcWrite(MOTOR_FRONT, maxPulse); delay(120);
      ledcWrite(MOTOR_FRONT, 0);        delay(120);
    }
  }

  void update(unsigned long now, CaneState state, AlertLevel fAlert, AlertLevel tAlert,
              TurnDirection cDir, uint8_t cInt, bool beaconActive, float vbat) {
    updateDutyLimits(vbat);

    // A sirene pedida tem prioridade sobre tudo, mesmo em CHARGING ou SLEEP
    bool sirenNow = g_sirenOn;

    if (!sirenNow && (state == STATE_CHARGING || state == STATE_SLEEP || state == STATE_BOOT)) {
      stopAll();
      fallPromptRunning = false;
      return;
    }

    // Buzzer: [FIX 5] sirene só quando pedida; beacon em DROPPED;
    // [FIX 6] bips do aviso "Está bem?" em POSSIBLE FALL
    if (sirenNow || (state == STATE_DROPPED && beaconActive)) {
      unsigned long bPeriod = sirenNow ? 150 : 500;
      if (now - tBuzzer >= bPeriod) {
        tBuzzer = now;
        writeBuzzer(!buzzerOn);
      }
    } else if (state == STATE_POSSIBLE_FALL) {
      if (!fallPromptRunning) { fallPromptRunning = true; tFallPrompt = now; }
      unsigned long el = (now - tFallPrompt) % 2000;
      writeBuzzer(el < 100 || (el >= 200 && el < 300));     // dois bips a cada 2 s
    } else {
      writeBuzzer(false);
    }
    if (state != STATE_POSSIBLE_FALL) fallPromptRunning = false;

    uint8_t dF = 0, dT = 0, dL = 0, dR = 0;
    bool obsAllowed = (state == STATE_ACTIVE || state == STATE_COMPASS_LOCK);
    bool fOn = obsAllowed && (fAlert != ALERT_NONE);
    bool tOn = obsAllowed && (tAlert != ALERT_NONE);

    if (state == STATE_POSSIBLE_FALL) {
      // [FIX 6] "Está bem?": os quatro motores, 400 ms a cada 2 s
      unsigned long el = (now - tFallPrompt) % 2000;
      uint8_t d = (el < 400) ? toDuty(80) : 0;
      dF = dT = dL = dR = d;
    } else if (fOn || tOn) {
      if (fOn && tOn) {
        if (now - tInterleave >= INTERLEAVE_TIME) {
          tInterleave = now;
          frontSlot = !frontSlot;
        }
        if (frontSlot) {
          if (activePulse(fAlert, now)) dF = obstacleDuty(fAlert);
        } else {
          if (activePulse(tAlert, now)) dT = obstacleDuty(tAlert);
        }
      } else if (fOn) {
        if (activePulse(fAlert, now)) dF = obstacleDuty(fAlert);
      } else {
        if (activePulse(tAlert, now)) dT = obstacleDuty(tAlert);
      }

      if (state == STATE_COMPASS_LOCK) {
        uint8_t red = (uint8_t)(cInt * COMPASS_REDUCED_FACTOR);
        if (cDir == TURN_LEFT)  dL = toDuty(red, true);
        if (cDir == TURN_RIGHT) dR = toDuty(red, true);
      }
    } else if (sysMsg != SYS_NONE) {
      unsigned long el = now - tSysMsg;
      bool p = false;
      if (sysMsg == SYS_SOS_COUNTDOWN) p = (el % 300 < 150);
      else if (sysMsg == SYS_LOW_BATTERY) p = (el % 2000 < 500);
      else if (sysMsg == SYS_LINK_LOST) p = (el % 1000 < 600);                 // [FIX 7] 3 impulsos longos em 3 s
      else if (sysMsg == SYS_COMPASS_END) p = (el < 150) || (el >= 300 && el < 450);   // [FIX 10] 2 impulsos curtos
      else if (sysMsg == SYS_SENSOR_ERROR) {
        p = (el % 1500 < 120) || (el % 1500 >= 250 && el % 1500 < 370) || (el % 1500 >= 500 && el % 1500 < 620);
      }
      uint8_t sd = p ? toDuty(75) : 0;
      dF = dT = dL = dR = sd;
    } else if (state == STATE_COMPASS_LOCK) {
      if (cDir == TURN_LEFT)  dL = toDuty(cInt, true);
      if (cDir == TURN_RIGHT) dR = toDuty(cInt, true);
    }

    if (state == STATE_CHARGING || state == STATE_SLEEP || state == STATE_BOOT) {
      dF = dT = dL = dR = 0;            // só a sirene, se tiver sido pedida
    }

    ledcWrite(MOTOR_FRONT, dF);
    ledcWrite(MOTOR_TOP, dT);
    ledcWrite(MOTOR_LEFT, dL);
    ledcWrite(MOTOR_RIGHT, dR);
  }
};

// =====================================================
// 8. STATE MANAGER (SELECIONA O ESTADO DA FIGURA 6.2)
// =====================================================
class StateManager {
  CaneState state = STATE_BOOT;
  CaneState previousState = STATE_ACTIVE;

  // Botao (baseado no teu code_state_manager)
  bool lastRawBtn = HIGH;
  bool stableBtn = HIGH;
  unsigned long tDebounce = 0;
  unsigned long tBtnPress = 0;
  bool btnPressed = false;
  bool sosAlreadyTriggered = false;
  bool pendingSinglePress = false;
  bool secondPressCandidate = false;
  unsigned long tSingleDeadline = 0;
  bool pairingTriggered = false;   // [FIX 3]
  float lastVoltage = 4.0f;        // [FIX 17]

  // Flags de estado e temporizadores
  bool compassMode = false;
  unsigned long tCompassStart = 0; // [FIX 10]
  bool compassEndEvent = false;    // [FIX 10]
  bool beaconActive = false;
  bool sosCountdownActive = false;
  bool sosSentFlag = false;
  unsigned long tSosCountdownStart = 0;
  uint8_t lastShownSec = 255;

  unsigned long tLastMotion = 0;
  unsigned long tDroppedSince = 0;
  unsigned long tFallPromptSince = 0;

  void setState(CaneState next) {
    if (next == state) return;
    state = next;
    Serial.print("[STATE MANAGER] Estado atual: ");
    switch (state) {
      case STATE_BOOT:          Serial.println("BOOT"); break;
      case STATE_ACTIVE:        Serial.println("ACTIVE"); break;
      case STATE_COMPASS_LOCK:  Serial.println("COMPASS LOCK"); break;
      case STATE_SLEEP:         Serial.println("SLEEP"); break;
      case STATE_CHARGING:      Serial.println("CHARGING"); break;
      case STATE_DROPPED:       Serial.println("DROPPED"); break;
      case STATE_POSSIBLE_FALL: Serial.println("POSSIBLE FALL"); break;
      case STATE_SOS:           Serial.println("SOS"); break;
    }
  }

  // SOS enviado (botão ou queda sem resposta): evento para a app e, sem
  // ligação, sirene local (FR-C10)
  void raiseSos(uint8_t origin) {
    rumo_ble_send_sos(origin);
    if (!rumo_ble_is_connected()) setSiren(true);
  }

  void startSosCountdown(unsigned long now) {
    if (state == STATE_CHARGING) return;
    if (!sosCountdownActive && state != STATE_SOS) {
      previousState = (state == STATE_BOOT || state == STATE_SLEEP) ? STATE_ACTIVE : state;
    }
    sosCountdownActive = true;
    sosSentFlag = false;
    tSosCountdownStart = now;
    lastShownSec = 255;
    Serial.println("[SOS] Contagem de 5s iniciada");
  }

  void cancelSos(unsigned long now) {
    sosCountdownActive = false;
    sosSentFlag = false;
    if (state == STATE_SOS) {
      rumo_ble_send_event(RUMO_EVT_SOS_CANCELLED, NULL, 0);
      setSiren(false);
      setState(previousState);
    }
    tLastMotion = now;
    Serial.println("[SOS] Cancelado");
  }

  // [FIX 4] [FIX 17] pede à app que diga o nível da bateria
  void onShortPress() {
    pendingSinglePress = false;
    uint8_t pct = batteryPercent(lastVoltage);
    Serial.printf("[BTN] Pressao curta -> Bateria: %.2f V (%u %%)\n", lastVoltage, pct);
    rumo_ble_send_battery_request(pct);
  }

  // [FIX 4] pede à app a descrição do ambiente
  void onDoublePress() {
    pendingSinglePress = false;
    secondPressCandidate = false;
    Serial.println("[BTN] Pressao dupla -> Pedir descricao do ambiente");
    if (cfg.gesture_flags & RUMO_GESTURE_DOUBLE_PRESS_SCENE) {
      rumo_ble_send_event(RUMO_EVT_SCENE_REQUEST, NULL, 0);
    }
  }

  void onLongPressCompass(unsigned long now) {
    if (state == STATE_CHARGING || state == STATE_SLEEP) return;
    if (!(cfg.gesture_flags & RUMO_GESTURE_LONG_PRESS_COMPASS)) return;
    compassMode = !compassMode;
    if (compassMode) tCompassStart = now;
    Serial.println(compassMode ? "[COMPASS] Ativado" : "[COMPASS] Desativado");
  }

  void onButtonDown(unsigned long now, ImuModule& imu) {
    tLastMotion = now;
    pairingTriggered = false;

    if (state == STATE_SLEEP) {
      setState(STATE_ACTIVE);
      return;
    }

    if (state == STATE_POSSIBLE_FALL) {
      // "user OK (button)" -> volta a DROPPED com beacon desligado
      beaconActive = false;
      rumo_ble_send_event(RUMO_EVT_USER_OK, NULL, 0);
      setState(STATE_DROPPED);
      tDroppedSince = now;
      Serial.println("[FALL] User OK -> DROPPED (beacon desligado)");
      return;
    }

    if (state == STATE_DROPPED && beaconActive) {
      beaconActive = false;
      Serial.println("[DROPPED] Beacon parado pelo botao");
      return;
    }

    if (sosCountdownActive) {
      cancelSos(now);
      return;
    }

    if (state == STATE_SOS) {
      cancelSos(now);           // envia SOS_CANCELLED e desliga a sirene
      return;
    }

    btnPressed = true;
    tBtnPress = now;
    secondPressCandidate = pendingSinglePress;
    (void)imu;
  }

  void onButtonUp(unsigned long now) {
    if (!btnPressed) return;
    btnPressed = false;

    if (sosAlreadyTriggered || pairingTriggered) {
      sosAlreadyTriggered = false;
      pairingTriggered = false;
      secondPressCandidate = false;
      return;
    }

    unsigned long dur = now - tBtnPress;
    if (dur >= COMPASS_PRESS_TIME) {
      if (pendingSinglePress) onShortPress();
      secondPressCandidate = false;
      onLongPressCompass(now);
      return;
    }

    if (secondPressCandidate) {
      onDoublePress();
    } else {
      pendingSinglePress = true;
      tSingleDeadline = now + DOUBLE_PRESS_TIME;
    }
  }

  void updateButton(unsigned long now, ImuModule& imu, float voltage) {
    lastVoltage = voltage;
    bool raw = digitalRead(BUTTON_PIN);
    if (raw != lastRawBtn) {
      lastRawBtn = raw;
      tDebounce = now;
    }
    if ((now - tDebounce) >= DEBOUNCE_TIME && raw != stableBtn) {
      stableBtn = raw;
      if (stableBtn == LOW) onButtonDown(now, imu);
      else onButtonUp(now);
    }

    // [FIX 3] emparelhamento: segurar 10 s com o carregador ligado
    if (btnPressed && state == STATE_CHARGING && !pairingTriggered && (now - tBtnPress >= PAIRING_PRESS_TIME)) {
      pairingTriggered = true;
      pendingSinglePress = false;
      secondPressCandidate = false;
      Serial.println("[BLE] Janela de emparelhamento aberta (60 s)");
      rumo_ble_open_pairing_window();
    }

    if (btnPressed && state != STATE_CHARGING && !sosAlreadyTriggered && (now - tBtnPress >= SOS_PRESS_TIME)) {
      sosAlreadyTriggered = true;
      pendingSinglePress = false;
      secondPressCandidate = false;
      startSosCountdown(now);
    }

    if (pendingSinglePress && !secondPressCandidate && (long)(now - tSingleDeadline) >= 0) {
      onShortPress();
    }
  }

  // Seleciona o estado central conforme a Figure 6.2
  void selectState(unsigned long now, const PowerModule& pwr, ImuModule& imu) {
    // 1. CHARGING tem prioridade (5 V detetado / removido)
    if (pwr.isCharging()) {
      if (state != STATE_CHARGING && state != STATE_SOS) {
        previousState = (state == STATE_BOOT || state == STATE_SLEEP) ? STATE_ACTIVE : state;
      }
      compassMode = false;
      sosCountdownActive = false;
      setState(STATE_CHARGING);
      return;
    } else if (state == STATE_CHARGING) {
      tLastMotion = now;
      setState(previousState);
    }

    // 2. SOS (hold 3s + contagem 5s, ou escalado de POSSIBLE FALL)
    if (sosCountdownActive) {
      unsigned long el = now - tSosCountdownStart;
      if (el >= SOS_COUNTDOWN_TIME) {
        sosCountdownActive = false;
        sosSentFlag = true;
        setState(STATE_SOS);
        Serial.println("[SOS] Alerta SOS disparado");
        raiseSos(RUMO_SOS_FROM_BUTTON);
      } else {
        uint8_t rem = 5 - (el / 1000);
        if (rem != lastShownSec) {
          lastShownSec = rem;
          Serial.print("[SOS] Contagem: ");
          Serial.println(rem);
        }
      }
      return;
    }

    if (state == STATE_SOS) {
      return;
    }

    // 3. Movimento / inatividade (SLEEP)
    if (imu.hasMotion()) {
      tLastMotion = now;
      if (state == STATE_SLEEP) {
        setState(STATE_ACTIVE);
      }
    }

    // 4. Queda / DROPPED / POSSIBLE FALL
    if (state == STATE_ACTIVE || state == STATE_COMPASS_LOCK) {
      if (imu.consumeDropEvent()) {
        previousState = state;
        compassMode = false;
        beaconActive = true;
        tDroppedSince = now;
        setState(STATE_DROPPED);
        rumo_ble_send_event(RUMO_EVT_CANE_DROPPED, NULL, 0);
        return;
      }
    } else if (state == STATE_DROPPED) {
      if (imu.consumePickedUpEvent()) {
        beaconActive = false;
        tLastMotion = now;
        setState(previousState == STATE_COMPASS_LOCK ? STATE_ACTIVE : previousState);
        rumo_ble_send_event(RUMO_EVT_CANE_PICKED_UP, NULL, 0);
        return;
      }
      if (imu.isStill() && (now - tDroppedSince >= DROPPED_FALL_MS)) {
        tFallPromptSince = now;
        setState(STATE_POSSIBLE_FALL);
        rumo_ble_send_event(RUMO_EVT_POSSIBLE_FALL, NULL, 0);
        Serial.println("[FALL] Cana parada -> POSSIBLE FALL");
        return;
      }
    } else if (state == STATE_POSSIBLE_FALL) {
      if (imu.consumePickedUpEvent()) {
        beaconActive = false;
        tLastMotion = now;
        setState(previousState == STATE_COMPASS_LOCK ? STATE_ACTIVE : previousState);
        rumo_ble_send_event(RUMO_EVT_CANE_PICKED_UP, NULL, 0);
        return;
      }
      if ((now - tFallPromptSince) >= FALL_ANSWER_MS) {
        previousState = STATE_ACTIVE;
        sosSentFlag = true;
        setState(STATE_SOS);
        Serial.println("[FALL] Sem resposta -> SOS");
        raiseSos(RUMO_SOS_FROM_FALL_NO_ANSWER);
        return;
      }
    }

    // 5. Compass Lock: perturbação magnética [FIX 12] e limite de tempo [FIX 10]
    if (state == STATE_COMPASS_LOCK) {
      if (imu.consumeDisturbanceStart()) {
        Serial.println("[COMPASS] Perturbacao magnetica -> suspenso");
        rumo_ble_send_event(RUMO_EVT_MAGNETIC_DISTURB, NULL, 0);
      }
      if ((now - tCompassStart) >= COMPASS_LIMIT_MS) {
        compassMode = false;
        compassEndEvent = true;
        Serial.println("[COMPASS] Limite de tempo -> desativado");
      }
    }

    // 6. Estado normal: SLEEP, COMPASS LOCK ou ACTIVE
    if (state == STATE_ACTIVE || state == STATE_COMPASS_LOCK) {
      if ((now - tLastMotion) >= IDLE_TIMEOUT_MS) {
        compassMode = false;
        setState(STATE_SLEEP);
        return;
      }
      setState(compassMode ? STATE_COMPASS_LOCK : STATE_ACTIVE);
    } else if (state == STATE_BOOT) {
      setState(STATE_ACTIVE);
    }
  }

public:
  void begin(unsigned long now) {
    pinMode(BUTTON_PIN, INPUT_PULLUP);
    lastRawBtn = digitalRead(BUTTON_PIN);
    stableBtn = lastRawBtn;
    tLastMotion = now;
    setState(STATE_BOOT);
  }

  void update(unsigned long now, PowerModule& pwr, ImuModule& imu) {
    updateButton(now, imu, pwr.getVoltage());
    selectState(now, pwr, imu);
    imu.setCompassEnabled(state == STATE_COMPASS_LOCK);
  }

  // Comandos que vêm da app
  void appCancelSos(unsigned long now) { if (state == STATE_SOS || sosCountdownActive) cancelSos(now); }
  void appFallConfirm() {
    if (state != STATE_POSSIBLE_FALL) return;
    previousState = STATE_ACTIVE;
    sosSentFlag = true;
    setState(STATE_SOS);
    rumo_ble_send_sos(RUMO_SOS_FROM_FALL_APP);   // há ligação: a app trata do alerta
  }
  void appFallCancel(unsigned long now) {
    if (state != STATE_POSSIBLE_FALL) return;
    beaconActive = false;
    tDroppedSince = now;
    setState(STATE_DROPPED);
  }

  bool consumeCompassEnd() { bool e = compassEndEvent; compassEndEvent = false; return e; }
  CaneState getState() const { return state; }
  bool isBeaconActive() const { return beaconActive; }
  bool isSosCountdownActive() const { return sosCountdownActive; }
  bool isSosSent() const { return sosSentFlag; }
};

// =====================================================
// 9. INSTANCIAS GLOBAIS
// =====================================================
PowerModule powerMod;
ImuModule imuMod;
UltrasonicModule ultraMod;
ActuatorModule actuatorMod;
StateManager stateMgr;

unsigned long linkLostUntil = 0;     // [FIX 7]
unsigned long compassEndUntil = 0;   // [FIX 10]

// =====================================================
// 10. BLE (mensagens do módulo rumo_ble, lidas dentro do loop)
// =====================================================
void handleBle(unsigned long now) {
  rumo_ble_msg_t m;
  while (rumo_ble_poll(&m)) {
    switch (m.type) {
      case RUMO_MSG_LINK_LOST:
        Serial.printf("[BLE] Ligacao perdida (motivo %d)\n", m.reason);
        linkLostUntil = now + LINK_LOST_PATTERN_MS;                    // FR-C09
        if (stateMgr.getState() == STATE_SOS) setSiren(true);          // SOS sem ligação
        break;
      case RUMO_MSG_CONNECTED:
        Serial.println("[BLE] Telemovel ligado");
        break;
      case RUMO_MSG_PAIRING_OPEN:
        actuatorMod.beep(100);                                         // bip curto
        break;
      case RUMO_MSG_PAIRED:
        Serial.println("[BLE] Telemovel emparelhado");
        actuatorMod.shortPulses(2);                                    // 2 impulsos curtos
        break;
      case RUMO_MSG_CONFIG_CHANGED:
        rumo_ble_get_config(&cfg);
        Serial.println("[BLE] Configuracao nova");
        break;
      case RUMO_MSG_EVENT_DELIVERED:
        // A app tratou o SOS: a partir daqui a sirene só toca por comando ou escalamento
        if (m.event == RUMO_EVT_SOS) setSiren(false);
        break;
      case RUMO_MSG_ESCALATION:
        setSiren(true);                                                // FR-A11
        break;
      case RUMO_MSG_COMMAND:
        switch (m.cmd) {
          case RUMO_CMD_SIREN_ON:        setSiren(true);  break;
          case RUMO_CMD_SIREN_OFF:       setSiren(false); break;
          case RUMO_CMD_HELP_ON_THE_WAY: setSiren(false); break;
          case RUMO_CMD_CANCEL_SOS:      stateMgr.appCancelSos(now); setSiren(false); break;
          case RUMO_CMD_FALL_CONFIRM:    stateMgr.appFallConfirm(); break;
          case RUMO_CMD_FALL_CANCEL:     stateMgr.appFallCancel(now); break;
          default: break;
        }
        break;
      default:
        break;
    }
  }
}

// [FIX 8] corte por bateria descarregada: avisa a app, desliga tudo e entra
// em deep sleep; acorda quando o carregador é ligado (GPIO21 a HIGH)
void shutdownLowBattery() {
  Serial.println("[POWER] Bateria abaixo de 3,0 V -> deep sleep");
  rumo_ble_shutdown();
  actuatorMod.stopAll();
  ultraMod.setPower(false, millis());
  imuMod.setLowPower(true);
  setSiren(false);
  Serial.flush();
  esp_sleep_enable_ext0_wakeup((gpio_num_t)CHARGING_PIN, 1);   // CHECK: nível do divisor com o carregador ligado
  esp_deep_sleep_start();
}

void setup() {
  Serial.begin(115200);
  unsigned long now = millis();

  powerMod.begin();
  actuatorMod.begin();
  ultraMod.begin();          // [FIX 2] [FIX 16] UART só com RX, pinos de modo a LOW, sensores desligados

  if (!imuMod.begin()) {
    Serial.println("[WARN] BNO085 nao encontrado");
  }

  rumo_ble_init();           // arranca o BLE e lê bonds, configuração e fila de eventos
  rumo_ble_get_config(&cfg);

  stateMgr.begin(now);
}

void loop() {
  unsigned long now = millis();

  powerMod.update(now);
  if (powerMod.shutdownNeeded(now)) shutdownLowBattery();   // [FIX 8]

  CaneState st = stateMgr.getState();

  // [FIX 2] sensores desligados em SLEEP e CHARGING
  ultraMod.setPower(!(st == STATE_SLEEP || st == STATE_CHARGING), now);
  ultraMod.update(now);

  // [FIX 14] IMU em baixo consumo durante a carga
  imuMod.setLowPower(st == STATE_CHARGING);

  bool monitorDrop = (st == STATE_ACTIVE || st == STATE_COMPASS_LOCK);
  bool checkPickup = (st == STATE_DROPPED || st == STATE_POSSIBLE_FALL);

  imuMod.update(now, monitorDrop, checkPickup);
  stateMgr.update(now, powerMod, imuMod);
  handleBle(now);

  st = stateMgr.getState();
  if (stateMgr.consumeCompassEnd()) compassEndUntil = now + COMPASS_END_PATTERN_MS;

  // Estado para a app (o módulo só notifica quando muda)
  uint8_t pct = powerMod.getPercent();
  rumo_ble_set_status(pct, powerMod.isCharging(), rumoState(st));
  rumo_ble_send_sensor(sensorCm(ultraMod.frontMm(), ultraMod.frontOk()),
                       sensorCm(ultraMod.topMm(),   ultraMod.topOk()));   // 4 Hz, só se a app pediu

  // Eventos de bateria fraca e falha de sensor (uma vez por ocorrência)
  static bool lowSent = false, frontFail = false, topFail = false;
  if (powerMod.isLowBattery() && !lowSent) { lowSent = true; rumo_ble_send_low_battery(pct); }
  if (powerMod.isCharging()) lowSent = false;
  bool scanning = (st == STATE_ACTIVE || st == STATE_COMPASS_LOCK) && ultraMod.warmedUp(now);
  if (scanning && !ultraMod.frontOk() && !frontFail) { frontFail = true; rumo_ble_send_sensor_failure(0); }
  if (scanning && !ultraMod.topOk()   && !topFail)   { topFail   = true; rumo_ble_send_sensor_failure(1); }
  if (ultraMod.frontOk()) frontFail = false;
  if (ultraMod.topOk())   topFail = false;

  // Mensagens de sistema (por ordem de prioridade)
  if (stateMgr.isSosCountdownActive()) {
    actuatorMod.setSystemMsg(SYS_SOS_COUNTDOWN, now);
  } else if ((long)(linkLostUntil - now) > 0) {
    actuatorMod.setSystemMsg(SYS_LINK_LOST, now);
  } else if ((long)(compassEndUntil - now) > 0) {
    actuatorMod.setSystemMsg(SYS_COMPASS_END, now);
  } else if (powerMod.isLowBattery()) {
    actuatorMod.setSystemMsg(SYS_LOW_BATTERY, now);
  } else if (ultraMod.hasSensorError(now) && (st == STATE_ACTIVE || st == STATE_COMPASS_LOCK)) {
    actuatorMod.setSystemMsg(SYS_SENSOR_ERROR, now);
  } else {
    actuatorMod.setSystemMsg(SYS_NONE, now);
  }

  actuatorMod.update(
    now,
    st,
    ultraMod.getFrontAlert(),
    ultraMod.getTopAlert(),
    imuMod.getTurnDir(),
    imuMod.getTurnIntensity(),
    stateMgr.isBeaconActive(),
    powerMod.getVoltage()
  );
}
