# RUMO 
## Pastas

| Pastas | O quê | 
|---|---|
| `PROTOCOLO_BLE.md` | **A especificação** (UUIDs, bytes, tempos, regras). Fonte única de verdade. | 
| `firmware` | código firmware |  
| `app` | código BLE da app |  

| firmware | O quê | Para quê |
|---|---|---|
| `firmware/components/rumo_ble/` | Módulo BLE da cana (ESP-IDF + NimBLE, C) | utilização para código firmware final, não editar |
| `firmware/ble_teste/` | Projeto ESP-IDF para testar só o BLE com a placa e o nRF Connect | edição e utilização firmaware |
| `firmware/cana_final/` | Projeto final: código Arduino do Bernardo + BLE | edição e utilização firmaware |
| `firmware/INTEGRACAO_FIRMWARE.md` | Como juntar + lista de problemas no código do Bernardo | fazer integração BLE no firmware |

| app | O quê | Para quê |
|---|---|---|
| `app/lib/rumo_ble/` | Módulo Flutter (flutter_blue_plus) | edição e utilzação para app |
| `app/INTEGRACAO_APP.md` | Como juntar à app atual | fazer integração BLE na app |


## Equipa de software

| Parte | Quem |
|---|---|
| Firmware da cana (sensores, hápticos, estados, energia) | Bernardo Lopes |
| Ligação BLE cana ↔ app | Sofia Veiga |
| App do utilizador (Flutter, Android primeiro) | Gustavo Jesus |
| Web app dos cuidadores + Firebase | Marco Soares |
