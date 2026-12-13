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


## Resumo do protocolo (detalhes em `PROTOCOLO_BLE.md`)

Serviço `b0eb0000-0c18-4514-99cd-d3f76b34718f`; características `b0ebNNNN-…`:

| NNNN | Nome | Propriedades | Conteúdo |
|---|---|---|---|
| 0001 | Status | Read, Notify | bateria %, flags (carga/sirene/emparelhamento), estado, qualidade da ligação |
| 0002 | Events | Indicate | `[código, seq, idade_s(2), payload]`; SOS e POSSIBLE_FALL exigem ACK da app |
| 0003 | Config | Read, Write | 16 bytes (intensidade, distâncias, tempos, gestos) |
| 0004 | Commands | Write | ACK, sirene on/off, cancelar SOS, ajuda a caminho, resposta à queda |
| 0005 | Device info | Read | `RUMO-XXXX;fw=1.0.0;proto=1;sn=…` |
| 0006 | Sensor data | Notify | distâncias frente/topo em cm, 4 Hz, só enquanto a app subscreve |

Segurança: LE Secure Connections "Just Works" + bonding, um só telemóvel,
novos telemóveis só na janela de 60 s (botão 10 s com o carregador ligado),
nada é lido nem enviado sem a ligação estar cifrada.

## Checklist de bancada (ble_teste + nRF Connect ou mini-app)

| # | Teste | Esperado | Requisito |
|---|---|---|---|
| 1 | Emparelhar durante a janela | `RUMO-XXXX` aparece, emparelha, 2 impulsos | 5.2.6 |
| 2 | Emparelhar outro telemóvel fora da janela | recusado | NFR-07 |
| 3 | Ligar com o nRF sem emparelhar e esperar | desligado aos 10 s, nada legível | NFR-07 |
| 4 | Pressão curta / dupla | evento 08 (com %) / 07 | Tabela 5.3 |
| 5 | SOS (3 s + 5 s) | evento 01 repetido a cada 5 s até ao ACK | FR-C10 |
| 6 | ACK com prazo 120 s, sem "ajuda a caminho" | sirene aos 120 s | FR-A11 |
| 7 | Afastar o telemóvel | "ligação perdida" na cana ≤ 5 s | FR-C09, KPI |
| 8 | Voltar a aproximar | religa ≤ 5 s, eventos guardados chegam | FR-A01, FR-C10, KPI |
| 9 | Eventos sem ligação + reiniciar a placa | chegam depois com idade `FFFF` | FR-C10 |
| 10 | Escrever config inválida | erro 0x13, config mantém-se | – |
| 11 | Subscrever Sensor data | 4 notificações/s; parar ao cancelar | D3.a 3.3 |
| 12 | Ecrã do telemóvel desligado 30 min | ligação mantém-se (foreground service) | NFR-04 |
| 13 | Medir alcance em corredor | ≥ 10 m | KPI 8.4 |


## Equipa de software

| Parte | Quem |
|---|---|
| Firmware da cana (sensores, hápticos, estados, energia) | Bernardo Lopes |
| Ligação BLE cana ↔ app | Sofia Veiga |
| App do utilizador (Flutter, Android primeiro) | Gustavo Jesus |
| Web app dos cuidadores + Firebase | Marco Soares |
