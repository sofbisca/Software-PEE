# Pasta `cana_final`

O `cana_final` é o **projeto do firmware final da cana**. Junta o código Arduino do Bernardo (sensores, motores, botão, bateria, estados) com o módulo BLE partilhado `../components/rumo_ble`. O Arduino corre como componente do ESP-IDF, por isso o código do Bernardo continua a usar `setup()`, `loop()` e as bibliotecas Arduino sem ser reescrito. Os passos da junção estão em `../Integrar_BLE.md`.

## `CMakeLists.txt` (nesta pasta)

Define o projeto:

- diz ao ESP-IDF para procurar componentes também em `../components`, onde está o `rumo_ble`;
- carrega o sistema de compilação do ESP-IDF;
- dá o nome ao projeto, e o ficheiro gerado chama-se `build/rumo_cana.bin`.

## `sdkconfig.defaults`

Tem as definições de base do ESP-IDF:

- o alvo é o ESP32-S3, com 8 MB de flash;
- o Arduino arranca sozinho (`setup()` e `loop()`), com o relógio do FreeRTOS a 1000 Hz, como o Arduino exige;
- o Bluetooth usa a pilha NimBLE (a Bluedroid fica desligada), em modo periférico com segurança LE Secure Connections e o emparelhamento guardado na flash.

## Pasta `main`

- **`main.cpp`** é onde fica o código do Bernardo. Por agora tem só um esboço mínimo, a substituir pelo código dele com os acrescentos do guia de integração.
- **`rumo_ble_glue.h`** tem pequenas funções de ligação entre o código Arduino e o BLE: converte os estados da cana para o protocolo, a tensão da bateria para percentagem (3,0–4,2 V) e as distâncias dos sensores para centímetros.
- **`idf_component.yml`** pede ao ESP-IDF que descarregue o Arduino para ESP32 (`arduino-esp32` 3.1.x), que exige o ESP-IDF 5.3.
- **`CMakeLists.txt`** diz que o ficheiro a compilar é o `main.cpp`. Não tem `REQUIRES` de propósito, para o `main` ver todos os componentes do projeto (Arduino, `rumo_ble` e bibliotecas Adafruit).

## Pasta `components`

Tem as bibliotecas Adafruit de que o código do Bernardo precisa para o sensor de orientação BNO085:

- `Adafruit_BNO08x`;
- `Adafruit_BusIO`.

Cada uma tem só um `CMakeLists.txt` que a transforma em componente ESP-IDF. **É preciso copiar para lá o código das bibliotecas**, como explica o guia de integração.

## Como usar

```powershell
idf.py set-target esp32s3
idf.py build flash monitor
```

# Pasta `cana_final`

O `cana_final` é o **projeto do firmware final da cana**. Junta o código Arduino do Bernardo (sensores, motores, botão, bateria, estados) com o módulo BLE partilhado `../components/rumo_ble`. O Arduino corre como componente do ESP-IDF, por isso o código do Bernardo continua a usar `setup()`, `loop()` e as bibliotecas Arduino sem ser reescrito. Os passos da junção estão em `../Integrar_BLE.md`.

## `CMakeLists.txt` (nesta pasta)

Define o projeto:

- diz ao ESP-IDF para procurar componentes também em `../components`, onde está o `rumo_ble`;
- carrega o sistema de compilação do ESP-IDF;
- dá o nome ao projeto, e o ficheiro gerado chama-se `build/rumo_cana.bin`.

## `sdkconfig.defaults`

Tem as definições de base do ESP-IDF:

- o alvo é o ESP32-S3, com 8 MB de flash;
- o Arduino arranca sozinho (`setup()` e `loop()`), com o relógio do FreeRTOS a 1000 Hz, como o Arduino exige;
- o Bluetooth usa a pilha NimBLE (a Bluedroid fica desligada), em modo periférico com segurança LE Secure Connections e o emparelhamento guardado na flash.

## Pasta `main`

- **`main.cpp`** tem o código final do Bernardo (sensores, motores, botão, bateria, estados) já ligado ao BLE, com as correções da secção 4 do `../Integrar_BLE.md` marcadas com `[FIX n]`. Para testar só o BLE, sem sensores, usar o `ble_teste`.
- **`rumo_ble_glue.h`** tem pequenas funções de ligação entre o código Arduino e o BLE: converte os estados da cana para o protocolo, a tensão da bateria para percentagem (3,0–4,2 V) e as distâncias dos sensores para centímetros.
- **`idf_component.yml`** pede ao ESP-IDF que descarregue o Arduino para ESP32 (`arduino-esp32` 3.1.x), que exige o ESP-IDF 5.3.
- **`CMakeLists.txt`** diz que o ficheiro a compilar é o `main.cpp`. Não tem `REQUIRES` de propósito, para o `main` ver todos os componentes do projeto (Arduino, `rumo_ble` e bibliotecas Adafruit).

## Pasta `components`

Tem as bibliotecas Adafruit de que o código do Bernardo precisa para o sensor de orientação BNO085:

- `Adafruit_BNO08x`;
- `Adafruit_BusIO`.

Cada uma tem só um `CMakeLists.txt` que a transforma em componente ESP-IDF. **É preciso copiar para lá o código das bibliotecas**, como explica o guia de integração.

## Como usar

```powershell
idf.py set-target esp32s3
idf.py build flash monitor
```

