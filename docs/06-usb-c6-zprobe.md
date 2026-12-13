# 06 — USB Host com o XIAO ESP32-C6 (ZProbe)

## Por que USB, e não um rádio compartilhado ou o CN1

- O CN1 está ocupado pela sub-placa (ver `01`), e não queremos solda interna.
- O C6 faz sniffing 802.15.4. Se ele também usasse Wi-Fi/ESP-NOW para falar com o Dial, o rádio teria que
  sair do canal Zigbee, e o sniffer perderia quadros. **Um fio libera o rádio só para o 802.15.4.**
- O S3 tem USB OTG. Com o C6 como dispositivo USB-Serial-JTAG (CDC-ACM), o S3 é o host, e o DialLink roda
  por cima, sem driver especial.

## Ligação física

```
Dial USB-C (orientação do S3)  ──D+/D−/GND──  XIAO ESP32-C6 USB-C
                                               └── alimentação própria (bateria do XIAO ou 5V externo)
```

| Opção | Como | Observação |
|---|---|---|
| A (recomendada) | Cabo USB-C ↔ USB-C **com VBUS cortado** (ou adaptador "data-only"), e o XIAO na sua bateria LiPo (pads BAT) | Sem *backfeed*, sem risco à placa do Dial |
| B | Adaptador OTG com entrada de energia (pass-through) alimentando os **dois** | O Dial carrega enquanto o C6 funciona; confira se o adaptador não liga VBUS de volta no Dial sem controle |
| C | Hub USB alimentado | Mais volume, mas resolve vários dispositivos |

Cuidados:

1. **Não há 5V no Dial na bateria** (sem boost). O Dial não pode alimentar o C6.
2. **Orientação do USB-C:** só um lado enumera o S3. Do outro lado está o CH340 (DialCore). Marque o cabo.
3. **Backfeed:** se o C6 for alimentado por 5V e o cabo levar VBUS, o carregador do Dial recebe 5V do
   C6. Isso funciona, mas não foi caracterizado. Prefira a opção A até medir.
4. **Ao ligar o USB Host, o console USB-Serial-JTAG do S3 deixa de existir** (o mesmo PHY). Os logs passam
   para a WebUI (`/api/report`) e o SD. Por isso, na diag o host é **opcional e ligado por toque** na página USB.

## Software

- **S3:** `espressif/usb` (USB Host lib) + `espressif/usb_host_cdc_acm`, que vêm do Component Registry no
  ESP-IDF v6. `usbc6.c` instala o host, abre primeiro `303A:1001` (USB-Serial-JTAG) e, se não achar, qualquer
  CDC-ACM. Ele liga DTR=1 / RTS=0 (**RTS=1 reseta o C6**). O DialLink roda sobre um stream buffer.
- **C6 (Fase 0):** `firmware/zprobe-c6-usb-test` atende DialLink no USB-Serial-JTAG, responde
  HELLO/PING/ECHO/STREAM e faz **ED scan** dos canais 11–26 (`ZB_ED_SCAN`).
- **Detecção de desconexão:** o evento `CDC_ACM_HOST_DEVICE_DISCONNECTED` fecha o handle; a tarefa de
  conexão tenta de novo a cada 200 ms. Hot-plug funciona sem reboot.

## Capacidade

| Item | Valor |
|---|---|
| 802.15.4 no ar | 250 kbit/s = ~31 KB/s no máximo teórico por canal |
| USB FS CDC (bulk 64 B) | centenas de KB/s, muito acima do necessário |
| Por quadro capturado | 9 B de cabeçalho `dl_zb_frame_hdr_t` + PSDU (≤ 127 B) + ~13 B de DialLink |

Conclusão: o USB nunca é gargalo do sniffer. O gargalo é o processamento/armazenamento no S3. Por isso, há
`ZB_SUMMARY` (agregado por janela) para a UI, e quadros brutos só quando gravando em pcap no SD.

## Atualizar o C6 a partir do Dial (nível 4 de OTA)

Duas vias, em ordem de preferência:

1. **DialLink OTA** (`OTA_BEGIN/DATA/END/CONFIRM`) para o firmware ZProbe em execução, com A/B no C6.
2. **esp-serial-flasher via USB Host**: o S3 controla DTR/RTS do USB-Serial-JTAG do C6 para entrar no
   bootloader ROM e grava a flash. Isso serve de recuperação, mesmo com o firmware do C6 quebrado.

## Testes da Fase 0 (página USB da diag)

1. Ligar o host (toque) → `host up, no device`.
2. Conectar o C6 → `CDC open` → HELLO recebido → PASS com VID:PID e o firmware do C6.
3. Toque de novo → stream de teste (2000 quadros de 256 B, sem ACK) com verificação de padrão: o USB não perde dados, então lacunas = 0 e corrupção = 0 são exigidos.
4. Desconectar e reconectar o cabo: precisa reconectar sozinho.

Na bancada (PC), o mesmo C6 pode ser testado com:

```bash
python tools/dialink_cli.py -p /dev/ttyACM0 edscan --dwell 50 --passes 2
```
