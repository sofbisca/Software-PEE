# Protocolo BLE RUMO, versão 1

**Documento de referência único** para a ligação entre a bengala (firmware) e a app do utilizador.
Se o firmware e a app discordarem, vale este documento. Qualquer alteração tem de ser feita aqui primeiro
e depois nos dois lados (`firmware/components/rumo_ble/include/rumo_protocol.h` e `app/lib/rumo_ble/rumo_protocol.dart`).

Base: D2.a (secções 5.2.6, 5.4, 6.2, 8.4) e D3.a (Tabela 3.3, linha "Cane–phone link").

| Item | Valor |
|---|---|
| Versão do protocolo | 1 |
| Versão do módulo BLE do firmware | 1.0.0 |
| Papel da bengala | Periférico BLE (servidor GATT), 1 ligação de cada vez |
| Papel do telemóvel | Central (cliente GATT) |
| Segurança | LE Secure Connections, "Just Works", com bonding; 1 só telemóvel emparelhado |
| Nome anunciado | `RUMO-XXXX` (últimos 4 dígitos hex do endereço BLE), na scan response |

## 1. UUIDs (definitivos)

UUID base gerado aleatoriamente: `b0ebNNNN-0c18-4514-99cd-d3f76b34718f`, onde `NNNN` identifica cada elemento.

| NNNN | Elemento | UUID completo | Propriedades |
|---|---|---|---|
| 0000 | **Serviço RUMO** | `b0eb0000-0c18-4514-99cd-d3f76b34718f` | (anunciado) |
| 0001 | Status | `b0eb0001-0c18-4514-99cd-d3f76b34718f` | Read, Notify |
| 0002 | Events | `b0eb0002-0c18-4514-99cd-d3f76b34718f` | Indicate |
| 0003 | Configuration | `b0eb0003-0c18-4514-99cd-d3f76b34718f` | Read, Write |
| 0004 | Commands | `b0eb0004-0c18-4514-99cd-d3f76b34718f` | Write (com resposta) |
| 0005 | Device info | `b0eb0005-0c18-4514-99cd-d3f76b34718f` | Read |
| 0006 | Sensor data | `b0eb0006-0c18-4514-99cd-d3f76b34718f` | Notify (opcional) |

Todas as características exigem ligação **cifrada** com o telemóvel emparelhado.
Todos os números com mais de 1 byte são **little-endian** (byte menos significativo primeiro).

## 2. Status (4 bytes) – Read, Notify

| Byte | Campo | Valores |
|---|---|---|
| 0 | `battery_pct` | 0–100 |
| 1 | `flags` | bit0 = a carregar; bit1 = sirene ligada; bit2 = janela de emparelhamento aberta |
| 2 | `state` | ver tabela de estados |
| 3 | `link_quality` | 0–100 (calculado a partir do RSSI) |

A bengala notifica o Status sempre que a bateria, as flags ou o estado mudam.
**Antes de se desligar por bateria (SHUTDOWN)**, a bengala notifica o estado, para a app saber que a
perda de ligação é esperada e não deve tratá-la como falha.

| Valor | Estado | Valor | Estado |
|---|---|---|---|
| 0 | ACTIVE | 4 | DROPPED (cana caída) |
| 1 | COMPASS_LOCK | 5 | POSSIBLE_FALL (possível queda do utilizador) |
| 2 | SLEEP | 6 | SOS |
| 3 | CHARGING | 7 | SHUTDOWN (bateria < 3,0 V, vai desligar) |

## 3. Events – Indicate (bengala → app)

Formato (4 a 20 bytes): `[código, seq, idade_lo, idade_hi, dados...]`

- `seq`: número de sequência 1–255 (volta a 1 depois de 255). Identifica o evento no ACK.
- `idade`: segundos desde que o evento aconteceu (importante para eventos guardados sem ligação).
  `0xFFFF` = desconhecida (a bengala reiniciou entretanto).
- Usa-se **indicate** (com confirmação do telemóvel), não notify.
- Os eventos **SOS** e **POSSIBLE_FALL** exigem também um **ACK da aplicação** (comando `ACK_EVENT`),
  enviado depois de a app tratar o alerta. Até lá a bengala reenvia-os a cada 5 s.
  A app tem de reconhecer repetições pelo `seq` e responder com o mesmo ACK sem criar um alerta novo.
- Sem ligação, os eventos ficam numa fila de 8, guardada em flash (sobrevive a um reinício), e são
  enviados quando a ligação volta.

| Código | Evento | Dados | ACK da app |
|---|---|---|---|
| 0x01 | SOS | `[origem]`: 0 = botão, 1 = queda sem resposta, 2 = queda confirmada na app | **Sim** |
| 0x02 | SOS_CANCELLED | – | Não |
| 0x03 | CANE_DROPPED | – | Não |
| 0x04 | CANE_PICKED_UP | – | Não |
| 0x05 | POSSIBLE_FALL | – | **Sim** |
| 0x06 | USER_OK (respondeu "estou bem" na bengala) | – | Não |
| 0x07 | SCENE_REQUEST (duplo toque) | – | Não |
| 0x08 | BATTERY_REQUEST (toque curto) | `[battery_pct]` | Não |
| 0x09 | LOW_BATTERY | `[battery_pct]` | Não |
| 0x0A | SENSOR_FAILURE | `[sensor]`: 0 = frontal, 1 = superior | Não |
| 0x0B | MAGNETIC_DISTURB (Compass Lock suspenso) | – | Não |

Se um SOS for cancelado antes de chegar ao telemóvel, a bengala apaga-o da fila e não envia nada.
O mesmo acontece a um POSSIBLE_FALL quando o utilizador responde na bengala ou levanta a cana.

## 4. Commands – Write com resposta (app → bengala)

Formato: `[comando, argumentos...]`

| Código | Comando | Argumentos | Efeito na bengala |
|---|---|---|---|
| 0x01 | ACK_EVENT | `[seq, prazo_lo, prazo_hi]` | O evento `seq` foi tratado pela app. Para um SOS, `prazo` = segundos até a bengala ligar a sirene sozinha se não chegar HELP_ON_THE_WAY (0 = sem prazo). |
| 0x02 | SIREN_ON | – | Liga a sirene |
| 0x03 | SIREN_OFF | – | Desliga a sirene |
| 0x04 | CANCEL_SOS | – | Cancela o SOS ativo (o utilizador cancelou na app) |
| 0x05 | HELP_ON_THE_WAY | – | Um cuidador confirmou: pára o prazo e a sirene |
| 0x06 | FALL_CONFIRM | – | O utilizador pediu ajuda na app: a bengala passa a SOS (origem 2) |
| 0x07 | FALL_CANCEL | – | O utilizador disse que está bem na app: sai de POSSIBLE_FALL |

A app envia o `ACK_EVENT` **depois** de ter assumido o alerta: escrito no Firestore ou, sem
internet, enviado por SMS. Sugestão para o prazo do SOS: tempo de resposta dos cuidadores + tempo da
notificação final (por omissão 45 s + 45 s), mais uma margem, por exemplo 120 s.

## 5. Configuration (16 bytes) – Read, Write

| Byte | Campo | Unidade | Gama | Omissão |
|---|---|---|---|---|
| 0 | `version` | – | 1 | 1 |
| 1 | `motor_intensity_pct` | % | 10–100 | 80 |
| 2–3 | `front_alert_cm` | cm | 20–450 | 250 |
| 4–5 | `top_alert_cm` | cm | 20–450 | 150 |
| 6–7 | `idle_timeout_s` (→ SLEEP) | s | 30–3600 | 300 |
| 8–9 | `fall_timeout_s` (caída e imóvel → possível queda) | s | 10–300 | 45 |
| 10–11 | `fall_answer_s` ("Está bem?" sem resposta → SOS) | s | 10–120 | 30 |
| 12 | `compass_intensity_pct` | % | 10–100 | 40 |
| 13 | `compass_limit_min` (limite do Compass Lock, FR-C05) | min | 1–10 | 3 |
| 14 | `gesture_flags` | – | bit0 = duplo toque pede descrição de cena; bit1 = toque longo liga o Compass Lock | 0x03 |
| 15 | reservado | – | 0 | 0 |

O SOS (3 s premido) não se pode desligar. Valor fora da gama → a bengala responde com o erro ATT `0x13`
(Value Not Allowed); tamanho errado → `0x0D`. A configuração fica guardada em flash.

## 6. Device info – Read

Texto ASCII: `RUMO-XXXX;fw=1.0.0;proto=1;sn=XXXXXXXXXXXX` (sn = endereço BLE).
A app deve verificar `proto=1`; uma versão futura do protocolo muda este número.

## 7. Sensor data (4 bytes) – Notify, opcional

| Byte | Campo |
|---|---|
| 0–1 | distância frontal, cm (`0xFFFF` = sem leitura) |
| 2–3 | distância superior, cm (`0xFFFF` = sem leitura) |

Só é enviada enquanto a app estiver subscrita a esta característica, a **4 Hz** (dentro dos 2–5 Hz
do D3.a). A app subscreve apenas quando precisa, por exemplo no modo de caminhada da descrição de cena.

## 8. Tempos

| Parâmetro | Valor | Requisito |
|---|---|---|
| Janela de emparelhamento | 60 s (abre com o botão premido 10 s a carregar) | NFR-07 |
| Ligação não cifrada é cortada ao fim de | 10 s | NFR-07 |
| Reenvio de SOS / POSSIBLE_FALL sem ACK | a cada 5 s | FR-C10 |
| Supervision timeout pedido ao telemóvel | 4 s (aviso de perda ≤ 5 s) | FR-C09, KPI 8.4 |
| Anúncio rápido depois de perder a ligação | 100 ms durante 30 s, depois 1 s | FR-A01, KPI 8.4 (religação ≤ 5 s) |
| App avisa por voz ao perder a ligação | logo que a ligação cai | FR-A08 |
| App avisa os cuidadores se a ligação não voltar | por omissão 2 min (configurável) | FR-A08 |
