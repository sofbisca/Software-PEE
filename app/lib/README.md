# Pasta `lib`

Num projeto Flutter, a pasta `lib` guarda o código Dart da app. Aqui tem só a subpasta **`rumo_ble`**, o módulo da ligação BLE à cana. Para integrar, **copia-se `lib/rumo_ble/` para a pasta `lib` da app do utilizador** e importa-se só o ficheiro `rumo_ble.dart`:

```dart
import 'rumo_ble/rumo_ble.dart';
```

## Pasta `rumo_ble`

O módulo está dividido em camadas. Cada ficheiro usa só os que estão acima dele na tabela:

| Ficheiro | Camada | O que faz |
|---|---|---|
| `rumo_uuids.dart` | Identificadores | UUIDs do serviço RUMO e das 6 características (Status, Events, Config, Commands, DevInfo, Sensor). Têm de ser iguais aos do firmware. |
| `rumo_protocol.dart` | Formato dos dados | Converte bytes em objetos Dart e vice-versa: o estado da cana (bateria, carregamento, sirene, modo), os eventos e os seus códigos, os comandos (ACK, sirene, procurar cana, etc.), a configuração de 16 bytes com validação, os dados dos sensores e a versão do protocolo. |
| `rumo_cane_link.dart` | Ligação BLE | A classe `RumoCaneLink` procura, emparelha, liga, religa automaticamente após uma falha, subscreve o estado e os eventos, ignora eventos repetidos e envia os ACK. Disponibiliza o estado da ligação, o estado da cana, os eventos e os dados dos sensores como *streams*. |
| `rumo_cane_controller.dart` | Lógica da app | A classe `RumoCaneController` decide o que fazer com cada evento e chama as funções da app definidas em `RumoAppHooks`: enviar o SOS (só confirma à cana depois de o alerta sair), falar, mostrar e fechar o ecrã "Está bem?", descrever a cena e avisar os cuidadores se a ligação ficar perdida mais de 2 minutos. |
| `rumo_ble.dart` | Entrada | Exporta os quatro ficheiros acima, para a app importar só um. |

**O que a app tem de fazer:** criar uma classe que implemente `RumoAppHooks`, usando as funções que já existem (envio do SOS para o Firestore, TTS, ecrã de queda, descrição da cena), e iniciar o `RumoCaneController`. O resto da app não muda. Os detalhes estão em `../INTEGRACAO_APP.md`.
