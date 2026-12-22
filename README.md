# DialOS

Plataforma de apps para o **Waveshare ESP32-S3-Knob-Touch-LCD-1.8** ("Dial"): launcher, apps nativos,
engines compartilhadas, apps declarativos, OTA em quatro níveis (multiboot fora do roadmap por ora).

| Chip | Firmware | Papel |
|---|---|---|
| ESP32-S3R8 (16 MB flash, 8 MB PSRAM) | **DialOS** | UI, Wi-Fi, apps, engines, OTA |
| ESP32-U4WDH (4 MB) | **DialCore** | áudio, encoder 2, BLE/BT, ESP-NOW |
| XIAO ESP32-C6 (externo, ESP-NOW ou USB) | `c6-probe` do [zigbee-probe](https://github.com/thomasoteixeira/zigbee-probe) | 802.15.4 / Zigbee: o mesmo C6 do Cardputer |

> **Estado:** Fase 0 concluída em bancada (Dial #1: tela, toque, knob, háptico, microSD, Wi-Fi,
> UART S3↔DialCore em TX38/RX48 e OTA pelo GitHub). **Fase 1 (v0.2.0):** primeiro DialOS de verdade,
> com LVGL 9, launcher no knob, apps Sistema/Ajustes/DialCore e OTA na tela.

## Estrutura

```
components/dial_bsp       BSP do Dial (tela, toque, knob, háptico, energia, microSD)
components/dial_ui        LVGL 9: driver da tela, toque, knob, tema, fontes
components/dialink        protocolo DialLink (C portátil, sem malloc)
components/dialink_node   endpoint FreeRTOS (HELLO, heartbeat, ping, stream)
firmware/dialos-s3        DialOS (S3): launcher, apps, Wi-Fi, OTA web e na tela
firmware/diag-s3          DialOS Hardware Diagnostics + OTA web (S3), também o recovery
firmware/dialcore-diag    diagnóstico do DialCore (ESP32)
firmware/zprobe-c6-usb-test  C6: DialLink por USB + ED scan
partitions/               tabela de partições do S3 (16 MB)
tests/                    testes de host (DialLink)
tools/dialink_cli.py      ferramenta de bancada (pyserial)
docs/                     documentação (PT-BR)
```

## Documentação

| | |
|---|---|
| [00 Análise crítica](docs/00-analise-critica.md) | o que o briefing acerta, as premissas derrubadas e os riscos |
| [01 Hardware](docs/01-hardware.md) | pinos, fontes, perguntas abertas, **backup** |
| [02 Arquitetura](docs/02-arquitetura.md) | DialOS/DialCore, camadas, modelo de app, recursos |
| [03 DialLink](docs/03-protocolo-dialink.md) | protocolo entre processadores |
| [04 Runtime declarativo](docs/04-runtime-declarativo.md) | apps sem recompilar |
| [05 Armazenamento, OTA, multiboot](docs/05-armazenamento-ota-multiboot.md) | partições, credenciais, 4 níveis de OTA |
| [06 ZProbe](docs/06-usb-c6-zprobe.md) | o ZigProbe do Cardputer no Dial (ESP-NOW e USB) |
| [07 Performance e testes](docs/07-performance-testes.md) | metas, diag, benchmarks |
| [08 CI e iPad](docs/08-ci-ipad.md) | pipeline, release → OTA, primeira gravação |
| [09 Roadmap](docs/09-roadmap.md) | fases e critérios de saída |
| [10 Casa 2](docs/10-casa-anel.md) | app Casa em anéis: spec da POC aprovada, na fila |

## Começo rápido

1. **Backup** dos dois chips e a primeira gravação (com um computador, uma vez): [08 §3](docs/08-ci-ipad.md).
2. No iPad, abra `http://dialos.local`. A partir daí, cada atualização é um toque em **"Atualizar do GitHub"**
   ou o upload de um `.bin`, com rollback automático.
3. Para publicar uma versão, suba o arquivo `VERSION`. O CI compila e publica o release `vX.Y.Z` com
   `dialos-s3.bin`, `dialos-diag-s3.bin` e os `-full.bin`.

### Instalar o DialOS a partir da diag (uma vez)

1. No iPad, baixe `dialos-s3.bin` do release mais recente (Arquivos).
2. Abra `http://dialos.local` (a diag), toque na área de upload e escolha `dialos-s3.bin`.
3. O Dial reinicia no DialOS. Ele só se confirma depois de desenhar a tela e ficar acessível na rede;
   se não, volta sozinho para a versão anterior.
4. Daí em diante: **Sistema → Atualizar do GitHub** no próprio Dial, ou o mesmo botão na WebUI.
