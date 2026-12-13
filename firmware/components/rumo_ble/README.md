# Pasta `rumo_ble`

O `rumo_ble` é o módulo da ligação BLE entre a cana e a app, para o ESP32-S3 (ESP-IDF + NimBLE). O código está no `rumo_ble.c`: anuncia a cana, faz o emparelhamento seguro, envia os eventos com confirmação de receção e reenvio, guarda os eventos quando não há ligação e recebe comandos e configurações da app.

## `CMakeLists.txt`

Este ficheiro diz ao ESP-IDF como compilar o módulo. Indica:

- o ficheiro de código (`rumo_ble.c`);
- a pasta dos cabeçalhos (`include`);
- as partes do ESP-IDF de que o módulo precisa:
  - o Bluetooth (`bt`);
  - a memória não volátil (`nvs_flash`), onde ficam o emparelhamento, a configuração e os eventos pendentes;
  - os temporizadores (`esp_timer`).

Graças a ele, os projetos `ble_teste` e `cana_final` encontram o módulo e compilam-no sem mais configuração.

## Pasta `include`

Tem os dois cabeçalhos que o resto do firmware vê:

- **`rumo_ble.h`**: define as funções que o firmware da cana pode chamar, como `rumo_ble_init()`, `rumo_ble_send_sos()`, `rumo_ble_set_status()` e `rumo_ble_poll()`, e os tipos de mensagens que o módulo devolve (ligado, ligação perdida, comando recebido, etc.). É o único ficheiro que quem integra o BLE precisa de conhecer.
- **`rumo_protocol.h`**: define o protocolo: os UUIDs do serviço e das características, os códigos dos eventos e comandos e o formato dos bytes. Segue o `PROTOCOLO_BLE.md`, e a app tem o equivalente no `rumo_protocol.dart`.
