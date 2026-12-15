# 03 — Protocolo DialLink

Um único protocolo para todos os enlaces entre processadores:

| Enlace | Transporte | Taxa |
|---|---|---|
| DialOS ↔ DialCore | UART 921600 8N1 | ~90 KB/s úteis |
| DialOS ↔ C6 (teste de bancada `zprobe-c6-usb-test`) | USB CDC-ACM (S3 host, C6 USB-Serial-JTAG) | USB FS, ~400 KB/s+ |
| PC ↔ qualquer nó | serial (`tools/dialink_cli.py`) | conforme o transporte |

A implementação de referência é portátil (C99, sem alocação dinâmica): `components/dialink`.
O endpoint FreeRTOS fica em `components/dialink_node`. Testes de host com ASan/UBSan estão em
`tests/dialink`. A CLI em Python gera quadros idênticos byte a byte aos da implementação C.

## 1. Quadro

```
fio:   COBS( header[8] | payload[0..1024] | crc32[4] ) 0x00

header[0]  versão (bits 7..4) = 1 | prioridade (bits 3..2) | reservado (1..0)
header[1]  flags
header[2]  seq  u16 LE   (0 = sem sequência, usado por ACK puro)
header[4]  ref  u16 LE   (seq do quadro referenciado: ACK/NAK/resposta)
header[6]  type u16 LE   (byte alto = serviço, byte baixo = mensagem)
crc32      IEEE 802.3 (o mesmo do zlib), LE, calculado sobre header+payload
```

- **COBS** garante que `0x00` só apareça como delimitador. Lixo na linha (o log de boot da ROM, por
  exemplo) é descartado no próximo `0x00`, e o decodificador se ressincroniza sozinho.
- **Overhead:** 8 + 4 + ⌈n/254⌉ + 1 bytes. Para 256 B de payload, isso dá ~5%.
- **Payload máximo:** 1024 B. O receptor anuncia seu limite no HELLO (`max_payload`), e o
  emissor o respeita.

### Flags

| Bit | Nome | Uso |
|---|---|---|
| 0x01 | ACK_REQ | o emissor quer confirmação de enlace |
| 0x02 | ACK | confirma o quadro `ref` (sem payload, prioridade CONTROL) |
| 0x04 | NAK | `ref` chegou, mas foi recusado (fila cheia, tipo desconhecido) |
| 0x08 | RESPONSE | resposta à requisição `ref` |
| 0x10 | ERROR | a resposta carrega um erro (`dl_result_t`) |
| 0x20 | MORE | fragmento: há mais quadros desta mensagem |
| 0x40 | EVENT | evento não solicitado |

### Prioridade

`CONTROL(3) > HIGH(2) > NORMAL(1) > BULK(0)`. Ela orienta as filas de transmissão: ACK e controle
passam à frente de streams.

## 2. Camada de enlace confiável

- **Janela de transmissão:** 8 quadros confiáveis pendentes (`DL_TX_WINDOW`).
- **Retransmissão:** timeout com backoff linear; o número de tentativas é limitado, e quando elas
  acabam o contador `tx_give_ups` é incrementado e o nó avisa a aplicação.
- **Duplicatas:** o receptor guarda os últimos 64 `seq` confiáveis (`DL_RX_HISTORY`). O ACK é enviado
  **antes** da verificação de duplicata, porque o ACK anterior pode ter se perdido.
- **Invariante que evita entregas duplicadas sob perda pesada:** o emissor nunca deixa a distância
  entre o quadro pendente mais antigo e o mais novo passar de `DL_RX_HISTORY/2`, e
  `DL_TX_WINDOW ≤ DL_RX_HISTORY/2` é verificado em tempo de compilação. Sem isso, um quadro antigo
  retransmitido pode sair do histórico do receptor e ser entregue duas vezes (bug encontrado e
  corrigido pelos testes de perda).
- Quadros sem ACK_REQ (telemetria, stream de teste, logs) são do tipo "dispara e esquece".

**Resultados dos testes de host** (`tests/dialink`): com perda/corrupção de 0/0, 10/0, 30/5 e 40/10 %,
todas as mensagens confiáveis foram entregues **exatamente uma vez**, e quadros corrompidos foram
sempre rejeitados pelo CRC.

## 3. Serviços e mensagens

| Serviço | ID | Onde |
|---|---|---|
| SYS | 0x00 | todos (obrigatório) |
| LOG | 0x01 | todos |
| TEST | 0x02 | todos (diagnóstico) |
| OTA | 0x03 | DialCore, C6 |
| INPUT | 0x04 | DialCore (encoder 2) |
| AUDIO | 0x05 | DialCore |
| ESPNOW | 0x06 | DialCore |
| BLE | 0x07 | DialCore |
| BT | 0x08 | DialCore |
| WIFI | 0x09 | coprocessadores |
| ZB | 0x10 | C6 |
| UI | 0x20 | reservado |

### SYS

| Tipo | Mensagem | Payload |
|---|---|---|
| 0x0001 | HELLO | `dl_hello_t` (56 B), nos dois sentidos |
| 0x0002 | GET_INFO | → `dl_hello_t` |
| 0x0003 | GET_CAPS | → `dl_cap_t[]` |
| 0x0004 | GET_STATUS | → `dl_status_t` (16 B) |
| 0x0005 | HEARTBEAT | evento `dl_status_t` (a cada período, 1 s por padrão, com o par vivo) |
| 0x0006/7 | START/STOP_SERVICE | `u8 service` → `dl_result_t` |
| 0x0008 | CANCEL | `u16 seq` |
| 0x0009 | REBOOT | `u8 modo` (0 normal, 1 slot anterior) |
| 0x000A | GET_STATS | contadores de enlace |
| 0x000B | TIME_SYNC | `u64 unix_us` (S3 → par) |
| 0x000C | POWER | `u8` 0 normal, 1 baixo consumo (S3 → DialCore) → RESULT; ocupado (rádio, OTA) = -16 |
| 0x007F | RESULT | `dl_result_t` (código i16 + mensagem de 32 B) |

`dl_hello_t`: versão do protocolo, papel (DialOS/DialCore/ZProbe/…), chip, revisão, **boot_id
aleatório** (detecta reboot do par), uptime, MAC, `max_payload`, nome e versão do firmware, bitmap
de serviços.

**Descoberta:** a cada período de heartbeat (1 s por padrão), cada nó envia HELLO enquanto não ouve o par,
e HEARTBEAT depois disso. Três períodos sem nenhum quadro recebido = par perdido (o enlace é reiniciado). `boot_id` diferente = o par reiniciou: as sessões de serviço são
refeitas.

### TEST

PING (`u32` → eco, mede RTT), ECHO (bytes → os mesmos bytes), STREAM_START (`dl_stream_cfg_t`: taxa,
tamanho, contagem, confiável), STREAM_DATA (contador + padrão determinístico `counter*31+i`),
STREAM_STOP, GET_COUNTERS.

### OTA (DialCore e C6)

`BEGIN(tamanho, sha256, versão)` → `DATA(u32 offset + bytes)`… → `END` (verifica o SHA-256 e define
o boot) → o par reinicia → o novo firmware manda HELLO com a nova versão → o S3 roda os testes de
saúde → **`CONFIRM`** → o par marca a imagem como válida. Sem CONFIRM, o próximo reset volta à
imagem anterior.

> **ZProbe:** o app ZProbe fala o protocolo do `c6-probe` (linhas `*XX` / ESP-NOW `ZF2`), o mesmo do
> Cardputer (ver `06`). O DialLink entra só como transporte S3↔DialCore do relay ESP-NOW (`ESPNOW_*`).
> O serviço `ZB` abaixo fica reservado para o firmware de teste e para um futuro protocolo binário.

### INPUT / AUDIO / BLE / ZB

| Tipo | Mensagem | Payload |
|---|---|---|
| 0x0401 | INPUT_KNOB2 | evento: `i8 passos`, `u32 t_us` |
| 0x0501 | AUDIO_TONE | `dl_tone_t` (freq, duração, volume) |
| 0x0502 | AUDIO_MUTE | `u8` |
| 0x0503 | AUDIO_CUE | `u16 id` (som armazenado no DialCore) |
| 0x0701 | BLE_SCAN | `dl_ble_scan_t` (`u16 ms`) → RESULT na hora; scan passivo (só escuta) |
| 0x0702 | BLE_SUMMARY | evento `dl_ble_sum_t` (14 B): aparelhos, perto (≥ -70 dBm), anúncios, melhor e mediana do RSSI |
| 0x0703 | BLE_HID_ENABLE | `u8 on` → RESULT (desk companion: anuncia "Dial" como HID) |
| 0x0704 | BLE_HID_STATE | evento `dl_hid_state_t`: desligado / esperando / conectado / pronto, nº de pareados |
| 0x0705 | BLE_HID_MOUSE | `dl_hid_mouse_t` (botões, x, y, roda, pan), sem resposta |
| 0x0706 | BLE_HID_KEY | `dl_hid_key_t` (modificadores, tecla, segurar modificadores), sem resposta |
| 0x0707 | BLE_HID_CONSUMER | `u16` uso de mídia (volume, play, faixa), aperta e solta |
| 0x0708 | BLE_HID_FORGET | → RESULT: apaga os pareamentos |
| 0x0709 | BLE_MEDIA | evento `dl_media_t`: tocando agora no iPad/iPhone (AMS): estado, volume, tempo, app, artista e título |
| 0x070A | BLE_NOTIF | evento `dl_notif_t`: notificação do iPad/iPhone (ANCS): nova, alterada ou removida, com categoria, app, título e texto |
| 0x070B | BLE_NOTIF_ACT | `dl_notif_act_t` (uid, positiva): aceitar/abrir ou recusar/limpar, sem resposta |
| 0x1001 | ZB_SET_CHANNEL | `u8` 11..26 |
| 0x1002 | ZB_ED_SCAN | `dl_zb_ed_req_t` → `dl_zb_ed_result_t[]` |
| 0x1003/4 | ZB_SNIFF_START/STOP | `u8 canal` |
| 0x1005 | ZB_FRAME | evento: `dl_zb_frame_hdr_t` (9 B) + PSDU |
| 0x1006 | ZB_SUMMARY | evento agregado `dl_zb_summary_t` (15 B) |

## 4. Versionamento

- O campo de versão do cabeçalho muda **apenas** com mudanças incompatíveis no framing.
- Os serviços evoluem por **mensagens novas**, sem mudar o significado das antigas. Campos novos
  entram no fim das structs, e o receptor aceita payloads maiores, ignorando o que sobra.
- `dl_cap_t.version` informa a versão da API de cada serviço.

## 5. Ferramenta de bancada

```bash
pip install pyserial
python tools/dialink_cli.py selftest
python tools/dialink_cli.py -p /dev/ttyACM0 hello
python tools/dialink_cli.py -p /dev/ttyACM0 ping -n 500
python tools/dialink_cli.py -p /dev/ttyACM0 stream --len 512 --count 5000
python tools/dialink_cli.py -p /dev/ttyACM0 edscan --dwell 50 --passes 2
python tools/dialink_cli.py -p /dev/ttyUSB0 tone --freq 880 --ms 300
```

Com o DialCore, a CLI fala pelo CH340 (UART0). O `dialcore-diag` atende DialLink na UART1 (com o S3).
Para testar o DialCore direto do PC, use a página LINK da diag do S3, ou ligue o modo de bancada
(Fase 1) que espelha o DialLink na UART0.
