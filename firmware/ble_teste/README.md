# Pasta `ble_teste`

O `ble_teste` é um projeto ESP-IDF pequeno que serve para **testar só a ligação BLE**, com a placa ESP32-S3 e a app nRF Connect (ou a mini-app de teste em `app/`), antes de juntar o código dos sensores e motores. Usa o módulo partilhado `../components/rumo_ble` e não inclui o código do Bernardo.

## `CMakeLists.txt` (nesta pasta)

Define o projeto:

- diz ao ESP-IDF para procurar componentes também em `../components`, onde está o `rumo_ble`;
- carrega o sistema de compilação do ESP-IDF (é preciso abrir o terminal do ESP-IDF, que define o `IDF_PATH`);
- dá o nome ao projeto, e o ficheiro gerado chama-se `build/rumo_ble_teste.bin`.

## `sdkconfig.defaults`

Tem as definições de base do ESP-IDF para este teste:

- o alvo é o ESP32-S3;
- o Bluetooth usa a pilha NimBLE, e a cana só anuncia e aceita ligações (periférico), com uma ligação de cada vez;
- a segurança usa LE Secure Connections, com o emparelhamento guardado na memória flash.

## Pasta `main`

- **`main_teste.c`** é o programa de teste. Simula a cana:
  - o botão BOOT (GPIO0) faz os gestos: toque curto, duplo toque, 1 s para o Compass, 3 s para o SOS;
  - segurar o botão 10 s com o GPIO21 (carregador) ativo abre o emparelhamento;
  - as teclas no terminal série simulam eventos (queda, SOS, bateria fraca, etc.);
  - a bateria e os sensores são simulados.

  Mostra no terminal tudo o que recebe da app.
- **`CMakeLists.txt`** diz que o ficheiro a compilar é o `main_teste.c` e que este usa o `rumo_ble`, o acesso aos pinos (`driver`) e os temporizadores (`esp_timer`).

## Como usar

```powershell
idf.py set-target esp32s3
idf.py build flash monitor
```

Os testes a fazer estão na checklist do `README.md` principal.
