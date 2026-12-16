# Integrar o BLE no firmware da cana 

O módulo BLE é **C puro com `extern "C"`**: funciona tanto em código ESP-IDF
como no código Arduino (.cpp) do Bernardo.

## 1. Como as duas partes se ligam

```
 código do firmware (Arduino, loop)          módulo rumo_ble (tarefa NimBLE)
 ───────────────────────────────────         ───────────────────────────────
 rumo_ble_init()                    ───────▶ arranca BLE, lê bonds/config/fila
 rumo_ble_set_status(%, carga, estado) ────▶ Status (notifica só se mudou)
 rumo_ble_send_event(...)            ──────▶ fila → indicação → ACK
 rumo_ble_send_sensor(frente, topo)  ──────▶ 4 Hz, só se a app pediu
 rumo_ble_open_pairing_window()      ──────▶ janela de 60 s
 while (rumo_ble_poll(&m)) {...}     ◀────── comandos da app, ligação perdida,
                                              config nova, escalamento do SOS
```

O módulo **nunca** chama funções do firmware. Tudo o que tem para dizer sai
por `rumo_ble_poll()`, dentro do `loop()`, por isso não há problemas de
tarefas a mexer nas mesmas variáveis.

## 2. Passo 1 – testar só o BLE (antes de juntar)

1. Instalar ESP-IDF **v5.3.x** (instalador "ESP-IDF Tools" para Windows, ou a
   extensão ESP-IDF do VS Code).
2. Abrir o "ESP-IDF 5.3 PowerShell" e:
   ```
   cd software_example_code\firmware\ble_teste
   idf.py set-target esp32s3
   idf.py build flash monitor
   ```
3. No telemóvel, abrir o **nRF Connect** → Scan → `RUMO-XXXX` → Connect →
   aceitar o emparelhamento (a janela está aberta 60 s depois de cada arranque
   porque `TEST_PAIRING_AT_BOOT = 1`).
4. Testes (o checklist completo está no `README.md` da raiz):
   - subscrever Status e Events (botão das três setas);
   - botão BOOT curto → evento `08 xx xx xx 64` (pedido de bateria);
   - segurar 3 s + esperar 5 s → evento `01 …` (SOS) repetido a cada 5 s até
     escrever `01 <seq> 78 00` em Commands (ACK com prazo de 120 s);
   - escrever `05` (ajuda a caminho) antes de 120 s → sem sirene; sem ele →
     o monitor mostra `siren ON`;
   - afastar o telemóvel / desligar o Bluetooth → `LINK LOST` em ≤ 5 s;
   - gerar eventos sem ligação, reiniciar a placa, voltar a ligar → os eventos
     chegam com idade `FF FF`.

## 3. Passo 2 – juntar ao código do firmware

### 3.1 Porquê "Arduino como componente do ESP-IDF"

O código do firmware usa `Arduino.h`, `HardwareSerial`, `ledcAttach` e
`Adafruit_BNO08x`. Com o núcleo Arduino **como componente** do ESP-IDF,
esse código compila **sem ser reescrito**: `setup()` e `loop()` continuam a
existir, e ao lado corre o NimBLE do ESP-IDF, que é o que o relatório indica
(ESP-IDF + FreeRTOS + NimBLE). Mais tarde pode-se passar módulo a
módulo para ESP-IDF puro sem tocar no BLE.

Alternativa, se o passo 3.2 der problemas: PlatformIO com
`framework = arduino, espidf` (faz o mesmo) — **CHECK**.

### 3.2 Montar o projeto

1. ~~Copiar `código final` para `cana_final/main/main.cpp`~~ **Feito (15/12)**: o `main.cpp` já tem o código do Bernardo com todas as alterações desta secção 3.3 e as correções da secção 4.
2. Bibliotecas Adafruit (instaladas no Arduino IDE → Library Manager →
   "Adafruit BNO08x", que traz também "Adafruit BusIO"):
   - copiar **o conteúdo** de `Documentos/Arduino/libraries/Adafruit_BNO08x`
     para `cana_final/components/Adafruit_BNO08x/` (fica `.../src/*.cpp`);
   - copiar **o conteúdo** de `Documentos/Arduino/libraries/Adafruit_BusIO`
     para `cana_final/components/Adafruit_BusIO/`;
   - **não** apagar os `CMakeLists.txt` que já lá estão.
3. Compilar:
   ```
   cd software_example_code\firmware\cana_final
   idf.py set-target esp32s3
   idf.py build
   ```
   Na primeira vez descarrega o `espressif/arduino-esp32` (~5 min).
   **CHECK**: o núcleo Arduino 3.1.x usa ESP-IDF 5.3; se a versão não
   bater certo, o erro diz qual é preciso — mudar o `idf_component.yml`.
   **CHECK**: com `CONFIG_BT_BLUEDROID_ENABLED=n`, a biblioteca BLE do
   Arduino não é compilada; o projeto não a pode usar (só o `rumo_ble`).

### 3.3 Alterações ao `main.cpp` (código do Bernardo)

Os números de secção são os do próprio ficheiro (`// 3. TIPOS E ESTADOS`, etc.).

**a) Pinos e includes (secção 1)**

```cpp
#define CHARGING_PIN  21   // era 38. D2.a Tabela 6.1: deteção de 5 V no GPIO21 — CHECK no esquema
#define SENSOR_PWR_EN 14   // NOVO: P-MOSFET da alimentação dos sensores (ativo a LOW)
```

Logo a seguir ao `enum CaneState { ... };` (secção 3):

```cpp
#include "rumo_ble_glue.h"
rumo_config_t cfg;           // configuração vinda da app (valores por omissão até lá)
volatile bool g_sirenOn = false;
inline void setSiren(bool on) { g_sirenOn = on; rumo_ble_set_siren(on); }
```

**b) Tempos que passam a vir da configuração**

Apagar `IDLE_TIMEOUT_MS`, `DROPPED_FALL_MS` e `FALL_ANSWER_MS` e pôr:

```cpp
#define IDLE_TIMEOUT_MS  (cfg.idle_timeout_s * 1000UL)   // 300 s (o código tinha 30 s)
#define DROPPED_FALL_MS  (cfg.fall_timeout_s * 1000UL)   // 45 s
#define FALL_ANSWER_MS   (cfg.fall_answer_s  * 1000UL)   // 30 s
```

**c) `UltrasonicModule` – limites da app e acesso às distâncias**

Em `classify()`, trocar os números fixos por frações do limite configurado
(com os valores por omissão dá exatamente os números atuais):

```cpp
AlertLevel classify(uint16_t mm, bool isFront) {
  uint32_t L = (isFront ? cfg.front_alert_cm : cfg.top_alert_cm) * 10UL;   // mm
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
```

Na parte `public:` acrescentar:

```cpp
  bool frontOk() const { return frontData.ok; }
  bool topOk()   const { return topData.ok; }
  uint16_t frontMm() const { return frontData.filteredMm; }
  uint16_t topMm()   const { return topData.filteredMm; }
```

**d) `ActuatorModule` – intensidade da app, sirene e aviso de ligação perdida**

```cpp
  uint8_t toDuty(uint8_t pct) {
    if (pct > 100) pct = 100;
    return (uint8_t)((uint32_t)pct * cfg.motor_intensity_pct * MAX_DUTY / 10000);
  }
```

No `enum SystemMsg` acrescentar `SYS_LINK_LOST`. Em `update()`:

```cpp
    // Buzzer: sirene só quando pedida (SOS offline, app ou escalamento), beacon em DROPPED
    if (g_sirenOn || (state == STATE_DROPPED && beaconActive)) {
      unsigned long bPeriod = g_sirenOn ? 150 : 500;
```

e, na cadeia dos `sysMsg`:

```cpp
      else if (sysMsg == SYS_LINK_LOST) p = (el % 1000 < 600);   // 3 impulsos longos em 3 s
```

**e) `StateManager` – eventos para a app**

Acrescentar os membros:

```cpp
  float lastVoltage = 4.0f;
  bool pairingTriggered = false;
```

| Onde | O que acrescentar |
|---|---|
| `onShortPress(float voltage)` | substituir o corpo por: `pendingSinglePress = false; rumo_ble_send_battery_request(batteryPercent(lastVoltage));` (o `onShortPress(0.0f)` de `onButtonUp` passava 0 V) |
| `onDoublePress()` | `if (cfg.gesture_flags & RUMO_GESTURE_DOUBLE_PRESS_SCENE) rumo_ble_send_event(RUMO_EVT_SCENE_REQUEST, NULL, 0);` |
| `onLongPressCompass()` | no início: `if (!(cfg.gesture_flags & RUMO_GESTURE_LONG_PRESS_COMPASS)) return;` |
| `cancelSos()` | **antes** de `setState(previousState)`: `if (state == STATE_SOS) { rumo_ble_send_event(RUMO_EVT_SOS_CANCELLED, NULL, 0); setSiren(false); }` |
| `onButtonDown()`, bloco `if (state == STATE_POSSIBLE_FALL)` | `rumo_ble_send_event(RUMO_EVT_USER_OK, NULL, 0);` |
| `onButtonDown()`, bloco `if (state == STATE_SOS)` | `rumo_ble_send_event(RUMO_EVT_SOS_CANCELLED, NULL, 0); setSiren(false);` |
| `onButtonDown()`, no início | `pairingTriggered = false;` |
| `updateButton()`, primeira linha | `lastVoltage = voltage;` |
| `updateButton()`, depois do bloco do SOS | ver abaixo (gesto de emparelhamento) |
| `selectState()`, `"[SOS] Alerta SOS disparado"` | `rumo_ble_send_sos(RUMO_SOS_FROM_BUTTON); if (!rumo_ble_is_connected()) setSiren(true);` |
| `selectState()`, entrada em `STATE_DROPPED` | `rumo_ble_send_event(RUMO_EVT_CANE_DROPPED, NULL, 0);` |
| `selectState()`, os dois `consumePickedUpEvent()` | `rumo_ble_send_event(RUMO_EVT_CANE_PICKED_UP, NULL, 0);` |
| `selectState()`, `"POSSIBLE FALL"` | `rumo_ble_send_event(RUMO_EVT_POSSIBLE_FALL, NULL, 0);` |
| `selectState()`, `"[FALL] Sem resposta -> SOS"` | `rumo_ble_send_sos(RUMO_SOS_FROM_FALL_NO_ANSWER); if (!rumo_ble_is_connected()) setSiren(true);` |
| `selectState()`, perturbação magnética | `rumo_ble_send_event(RUMO_EVT_MAGNETIC_DISTURB, NULL, 0);` |

Gesto de emparelhamento (segurar 10 s com o carregador ligado), em
`updateButton()`:

```cpp
    if (btnPressed && state == STATE_CHARGING && !pairingTriggered && (now - tBtnPress >= 10000)) {
      pairingTriggered = true;
      rumo_ble_open_pairing_window();
    }
```

Comandos que vêm da app (métodos públicos novos):

```cpp
  void appCancelSos(unsigned long now) { if (state == STATE_SOS || sosCountdownActive) cancelSos(now); }
  void appFallConfirm() {
    if (state != STATE_POSSIBLE_FALL) return;
    previousState = STATE_ACTIVE; sosSentFlag = true; setState(STATE_SOS);
    rumo_ble_send_sos(RUMO_SOS_FROM_FALL_APP);
  }
  void appFallCancel() { if (state == STATE_POSSIBLE_FALL) { beaconActive = false; setState(STATE_DROPPED); } }
```

**f) `setup()` e `loop()`**

```cpp
void setup() {
  Serial.begin(115200);
  pinMode(SENSOR_PWR_EN, OUTPUT);
  digitalWrite(SENSOR_PWR_EN, LOW);          // liga os sensores — CHECK polaridade no esquema
  ...                                        // (o que já lá está)
  stateMgr.begin(now);
  rumo_ble_init();
  rumo_ble_get_config(&cfg);
}

unsigned long linkLostUntil = 0;

void handleBle(unsigned long now) {
  rumo_ble_msg_t m;
  while (rumo_ble_poll(&m)) {
    switch (m.type) {
      case RUMO_MSG_LINK_LOST:
        linkLostUntil = now + 3000;                                   // FR-C09
        if (stateMgr.getState() == STATE_SOS) setSiren(true);         // SOS sem ligação
        break;
      case RUMO_MSG_PAIRING_OPEN:                                     // bip curto
        digitalWrite(BUZZER_PIN, HIGH); delay(100); digitalWrite(BUZZER_PIN, LOW);
        break;
      case RUMO_MSG_PAIRED:                                           // 2 impulsos curtos
        for (int i = 0; i < 2; i++) { ledcWrite(MOTOR_FRONT, MAX_DUTY); delay(120); ledcWrite(MOTOR_FRONT, 0); delay(120); }
        break;
      case RUMO_MSG_CONFIG_CHANGED: rumo_ble_get_config(&cfg); break;
      case RUMO_MSG_EVENT_DELIVERED: if (m.event == RUMO_EVT_SOS) setSiren(false); break;
      case RUMO_MSG_ESCALATION: setSiren(true); break;                // FR-A11
      case RUMO_MSG_COMMAND:
        switch (m.cmd) {
          case RUMO_CMD_SIREN_ON:        setSiren(true);  break;
          case RUMO_CMD_SIREN_OFF:       setSiren(false); break;
          case RUMO_CMD_HELP_ON_THE_WAY: setSiren(false); break;
          case RUMO_CMD_CANCEL_SOS:      stateMgr.appCancelSos(now); setSiren(false); break;
          case RUMO_CMD_FALL_CONFIRM:    stateMgr.appFallConfirm(); break;
          case RUMO_CMD_FALL_CANCEL:     stateMgr.appFallCancel();  break;
          default: break;
        }
        break;
      default: break;
    }
  }
}

void loop() {
  unsigned long now = millis();
  ...                                        // powerMod / ultraMod / imuMod / stateMgr como está
  handleBle(now);
  st = stateMgr.getState();

  uint8_t pct = batteryPercent(powerMod.getVoltage());
  rumo_ble_set_status(pct, powerMod.isCharging(), rumoState(st));
  rumo_ble_send_sensor(sensorCm(ultraMod.frontMm(), ultraMod.frontOk()),
                       sensorCm(ultraMod.topMm(),   ultraMod.topOk()));

  static bool lowSent = false, frontFail = false, topFail = false;
  if (powerMod.isLowBattery() && !lowSent) { lowSent = true; rumo_ble_send_low_battery(pct); }
  if (powerMod.isCharging()) lowSent = false;
  bool scanning = (st == STATE_ACTIVE || st == STATE_COMPASS_LOCK);
  if (scanning && !ultraMod.frontOk() && !frontFail) { frontFail = true; rumo_ble_send_sensor_failure(0); }
  if (scanning && !ultraMod.topOk()   && !topFail)   { topFail   = true; rumo_ble_send_sensor_failure(1); }
  if (ultraMod.frontOk()) frontFail = false;
  if (ultraMod.topOk())   topFail = false;

  // na cadeia de setSystemMsg, logo a seguir à contagem do SOS:
  //   } else if ((long)(linkLostUntil - now) > 0) {
  //     actuatorMod.setSystemMsg(SYS_LINK_LOST, now);
  ...
}
```

**g) Desligar abaixo de 3,0 V**

`BATTERY_SHUTDOWN_VOLT` existe mas não é usado. Quando `getVoltage() <= 3.0`
e sem carregador: `rumo_ble_shutdown();`, desligar motores, sensores
(`SENSOR_PWR_EN` a HIGH) e entrar em deep sleep acordando pelo GPIO21
(carregador). **A fazer pelo Bernardo** (parte de energia).

## 4. Coisas que faltam ou não batem certo no código de firmware

Encontradas ao ler o `código final.txt` (12/12) contra o D2.a / D3.a:

| # | Problema | Onde | Gravidade | Estado |
|---|---|---|---|---|
| 1 | `CHARGING_PIN` é 38, o relatório diz GPIO21 (divisor 100k/150k) | secção 1 | **Alta** – a deteção de carga não funciona na placa real | Corrigido |
| 2 | O interruptor da alimentação dos sensores (GPIO14, P-MOSFET) nunca é ligado → sensores sem alimentação; também não é desligado em SLEEP/CHARGING | `setup()` | **Alta** | Corrigido |
| 3 | Não há gesto de emparelhamento (10 s com carregador) | `updateButton` | **Alta** para o BLE (snippet acima) | Corrigido |
| 4 | Pressão curta/dupla só fazem `Serial.print` (não pedem bateria/descrição à app) | `onShortPress`, `onDoublePress` | Média (snippet acima) | Corrigido |
| 5 | A sirene toca sempre em SOS; deve tocar só sem ligação, por comando da app ou por escalamento | `ActuatorModule::update` | Média (snippet acima) | Corrigido |
| 6 | POSSIBLE FALL não tem o aviso local "Está bem?" (vibração + bips durante 30 s) | `selectState` | Média | Corrigido |
| 7 | Não há padrão de "ligação perdida" (3 impulsos longos) | `ActuatorModule` | Média (snippet acima) | Corrigido |
| 8 | Bateria só em volts (3,30 V); não há percentagem; o corte a 3,0 V não está implementado; SLEEP não reduz consumo | `PowerModule` | Média | Corrigido |
| 9 | `IDLE_TIMEOUT_MS` = 30 s (relatório: 300 s); limites de distância fixos (deviam vir da configuração) | constantes, `classify` | Baixa (snippet acima) | Corrigido |
| 10 | Compass Lock sem limite de 3 min (FR-C05) | `selectState` | Média | Corrigido |
| 11 | Usa o vetor de rotação absoluto (com magnetómetro); a Tabela 3.2 do D3.a diz *game rotation vector* | `ImuModule` | Baixa – alinhar código **ou** relatório | Corrigido |
| 12 | Perturbação magnética desliga o Compass Lock de vez (devia suspender e retomar) | `selectState` | Baixa | Corrigido |
| 13 | Duty dos motores não compensa a tensão da bateria (D = 3 V / VBAT) | `toDuty` | Baixa | Corrigido |
| 14 | Em CHARGING o BNO085 não passa a baixo consumo | `ImuModule` | Baixa | Corrigido |
| 15 | Tudo num único `loop()`; o relatório descreve tarefas FreeRTOS | arquitetura | Baixa para já (funciona; o BLE já corre na sua tarefa) | Mantido (funciona; o BLE corre na sua tarefa) |
| 16 | Os pinos de modo dos A02YYUW (IO18, IO16) eram TX das UART: em repouso ficam a HIGH e escolhem a saída processada (mais lenta), não a de tempo real | `setup()` | Média – latência | Corrigido |
| 17 | A pressão curta depois de um toque longo passava 0 V (`onShortPress(0.0f)`) | `onButtonUp` | Baixa | Corrigido |
| 18 | `setCompassEnabled()` era chamado em todos os ciclos e repunha o heading de referência, por isso o Compass Lock nunca corrigia | `StateManager::update` | **Alta** para o FR-C05 | Corrigido |

As correções estão em `cana_final/main/main.cpp` (15/12/2026), marcadas no código com `[FIX n]`. Os pontos 1, 2 e 16 também foram corrigidos nos códigos de teste individuais (`sensores/code_power_manager`, `sensores/code_deteçao_obstaculos`, `sensores/como_testar`). O que está marcado com **CHECK** no código tem de ser confirmado na bancada.

Os pontos 1–3 têm de estar resolvidos antes de testar a cana completa.
