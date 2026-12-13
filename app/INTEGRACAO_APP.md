# Integrar a ligação à cana na app do utilizador 

> Estado: **código escrito, ainda não compilado** 
> Primeiro passo: `flutter test` aos formatos 

## 0. O que está nesta pasta

```
app/
├── lib/rumo_ble/
│   ├── rumo_ble.dart              ← importar só este
│   ├── rumo_uuids.dart            ← UUIDs (iguais aos do firmware)
│   ├── rumo_protocol.dart         ← formatos dos bytes (Status, Eventos, Config, Comandos, Sensor)
│   ├── rumo_cane_link.dart        ← BLE: procurar, emparelhar, ligar, religar, ACK, repetidos
│   └── rumo_cane_controller.dart  ← liga os eventos da cana às funções que a app JÁ tem
├── test/rumo_protocol_test.dart   ← testes dos bytes (sem telemóvel nem cana)
└── exemplo_integracao.dart        ← mini-app de teste (botões + registo)
```

A ideia é **não mexer na lógica que já existe**. A app já tem: envio do SOS
para o Firestore com SMS de recurso, TTS em português, ecrã "Está bem?" da
queda, descrição da cena e botões de simulação. O `RumoCaneController`
chama essas funções quando a cana envia um evento — faz o mesmo que os
botões de simulação fazem hoje.

## 1. Copiar e dependências

1. Copiar `lib/rumo_ble/` 
2. `pubspec.yaml`:
   ```yaml
   dependencies:
     flutter_blue_plus: ^1.35.0
   ```
   **CHECK**: na versão 2.x do flutter_blue_plus o `connect()` pede um
   parâmetro `license:`; se for essa a instalada, acrescentar
   `license: License.free` nas duas chamadas a `connect` em
   `rumo_cane_link.dart`.
3. `android/app/build.gradle`: `minSdkVersion 21` (ou superior).

## 2. Permissões Android (`android/app/src/main/AndroidManifest.xml`)

```xml
<!-- Android 12+ -->
<uses-permission android:name="android.permission.BLUETOOTH_SCAN"
                 android:usesPermissionFlags="neverForLocation" />
<uses-permission android:name="android.permission.BLUETOOTH_CONNECT" />
<!-- Android 11 e anteriores -->
<uses-permission android:name="android.permission.BLUETOOTH" android:maxSdkVersion="30" />
<uses-permission android:name="android.permission.BLUETOOTH_ADMIN" android:maxSdkVersion="30" />
<uses-permission android:name="android.permission.ACCESS_FINE_LOCATION" android:maxSdkVersion="30" />
<!-- manter a ligação com a app em segundo plano -->
<uses-permission android:name="android.permission.FOREGROUND_SERVICE" />
<uses-permission android:name="android.permission.FOREGROUND_SERVICE_CONNECTED_DEVICE" />
```

O flutter_blue_plus pede BLUETOOTH_SCAN/CONNECT sozinho na primeira
utilização. A localização (GPS do SOS) a app já pede.

**Segundo plano**: a cana tem de estar ligada com o ecrã desligado. A app
precisa de um *foreground service* com `foregroundServiceType="connectedDevice"`
(por exemplo com o pacote `flutter_foreground_task`) que mantenha o
`RumoCaneLink` vivo. Sem isto o Android fecha a ligação ao fim de alguns
minutos. **Testar com o ecrã desligado durante 30 min.**

## 3. Ligar à app (o essencial)

```dart
import 'rumo_ble/rumo_ble.dart';

// 1) Arranque da app (ou do foreground service):
final prefs = await SharedPreferences.getInstance();
final link = RumoCaneLink(savedDeviceId: prefs.getString('cane_id'));
final cane = RumoCaneController(link, MinhaAppHooks())..attach();
await link.start();                       // sem cana guardada não faz nada

// 2) Ecrã "Emparelhar cana" (a cana com a janela aberta: 10 s no botão a carregar):
final canes = await link.scanForCanes();  // lista de RUMO-XXXX
await link.pair(canes.first.device);
await prefs.setString('cane_id', link.deviceId!);

// 3) Ecrã "Está bem?":   cane.answerFall(ok: true / false)
//    Botão cancelar SOS:  cane.cancelSos()
//    Cuidador respondeu ao alerta (listener do Firestore): cane.caregiverAnswered()
//    Definições da cana:  link.readConfig() / link.writeConfig(cfg)
//    Estado (bateria, etc.): link.status (stream) ou link.lastStatus
```

`MinhaAppHooks` implementa `RumoAppHooks` com as funções que já existem:

| Método | Ligar a |
|---|---|
| `speak(texto)` | serviço de TTS |
| `sendSosAlert(origin, happenedAt)` | a função do botão "simular SOS" (Firestore + GPS; SMS se offline). **Devolver `true` só depois de escrito no Firestore ou enviado o SMS** |
| `sendSosCancelled()` | atualizar o alerta no Firestore para "cancelado" |
| `showFallPrompt()` / `closeFallPrompt()` | o ecrã de verificação de queda que já existe |
| `describeScene(sensor)` | a descrição da cena (câmara); `sensor` traz as distâncias da cana (pode vir `null`) |
| `logEvent(e)` | histórico de eventos (Firestore) |
| `notifyCaregiversLinkLost()` / `...LinkBack()` | notificação aos cuidadores |

## 4. Regras que o código já cumpre (não é preciso fazer nada)

- **ACK só depois de tratar**: o SOS só é confirmado à cana depois de
  `sendSosAlert` devolver `true`, com prazo de 120 s. Se nenhum cuidador
  responder (`caregiverAnswered`) nesse tempo, a cana toca a sirene.
- **Repetidos**: a cana repete SOS/queda a cada 5 s até ao ACK; a app filtra
  pelo número de sequência e só mostra uma vez.
- **ACK perdido**: se a ligação cair entre tratar e confirmar, o ACK é
  reenviado quando a cana repetir o evento.
- **Ligação perdida**: voz de imediato; cuidadores ao fim de 2 min; aviso de
  volta quando religa. Se a cana avisou que ia desligar (bateria < 3,0 V), não
  conta como perda.
- **Sensor**: a app só pede as distâncias (4 Hz) durante a descrição da cena
  e desliga logo a seguir.
- **Versão do protocolo**: se a cana tiver outro `proto=`, a ligação é recusada
  com erro claro.

## 5. Testar

1. `flutter test test/rumo_protocol_test.dart` (no projeto da app, trocar os
   imports `../lib/...` por `package:<nome_da_app>/rumo_ble/...`).
2. Mini-app: projeto Flutter vazio, copiar `lib/rumo_ble/`, copiar
   `exemplo_integracao.dart` para `lib/main.dart`, correr num Android real
   (o emulador não tem Bluetooth).
3. Com a placa a correr `firmware/ble_teste` (ver `firmware/INTEGRACAO_FIRMWARE.md`):
   Scan → tocar na cana → emparelhar → carregar no botão BOOT (bateria),
   2× (cena), 3 s + 5 s (SOS), teclas `d`/`f`/`u` no monitor série
   (caída, possível queda, levantada). Ver o registo na mini-app.

## 6. iOS

O código funciona em iOS, com duas diferenças: não há `createBond()` (o iOS
emparelha sozinho na primeira leitura cifrada) e o `deviceId` é um UUID do
iOS, não o MAC. Acrescentar ao `Info.plist`:
`NSBluetoothAlwaysUsageDescription` e, para segundo plano,
`UIBackgroundModes` → `bluetooth-central`. O relatório diz Android primeiro,
por isso iOS fica para depois.
