# Pasta `app`

Esta pasta tem o **código da ligação BLE do lado da app** (Flutter, com o pacote `flutter_blue_plus`), pronto a acrescentar à app do utilizador. O código procura a cana, emparelha, liga e religa automaticamente, recebe os eventos (SOS, possível queda, bateria fraca, etc.), confirma a receção (ACK) e envia comandos e configurações. Não mexe na lógica que a app já tem: quando chega um evento, chama as mesmas funções que os botões de simulação usam hoje. Os passos da integração estão em `INTEGRACAO_APP.md`.

## Pasta `lib/rumo_ble`

É a pasta a copiar para a app:

- **`rumo_ble.dart`** junta os outros quatro ficheiros. Na app basta importar este.
- **`rumo_uuids.dart`** tem os UUIDs do serviço e das características, iguais aos do firmware.
- **`rumo_protocol.dart`** tem o formato dos bytes: estado da cana, eventos, comandos, configuração, dados dos sensores e informação do dispositivo. É o equivalente do `rumo_protocol.h` do firmware e segue o `PROTOCOLO_BLE.md`.
- **`rumo_cane_link.dart`** é a parte BLE propriamente dita:
  - procura, emparelha e esquece a cana;
  - liga e religa sozinho quando a ligação cai;
  - subscreve o estado e os eventos;
  - ignora eventos repetidos e envia os ACK.
- **`rumo_cane_controller.dart`** traduz cada evento da cana para uma ação da app, através de um conjunto de funções (`RumoAppHooks`) que a app implementa com o código que já tem:
  - enviar o SOS;
  - falar (TTS);
  - mostrar o ecrã "Está bem?";
  - descrever a cena;
  - avisar os cuidadores quando a ligação se perde.

## Outros ficheiros

- **`INTEGRACAO_APP.md`** é o guia para o Gustavo. Explica as dependências, as permissões Android, o serviço em primeiro plano, o código a acrescentar e como testar.
- **`exemplo_integracao.dart`** é uma mini-app de teste, com botões e um registo no ecrã, para experimentar a ligação à cana sem a app completa.
- **`test/rumo_protocol_test.dart`** testa os formatos dos bytes com `flutter test`, sem precisar de telemóvel nem de cana.
