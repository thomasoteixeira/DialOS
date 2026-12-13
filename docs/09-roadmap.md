# 09 — Roadmap incremental

Cada fase tem um **critério de saída medido**. Uma fase só começa quando as perguntas de que ela
depende foram respondidas na bancada.

## Fase 0: Hardware Diagnostics + OTA (código pronto, aguardando bancada)

Entregue neste repositório:

- [x] DialLink (C portátil) + testes de host com perda/corrupção
- [x] `diag-s3`: display, touch, knob, háptico, bateria, SD, link com o DialCore, USB Host/C6, Wi-Fi, relatório
- [x] **OTA desde o primeiro dia**: WebUI no iPad (upload ou GitHub), anel de progresso no iPad e no Dial,
      rollback automático com autoteste e botão "voltar"
- [x] `dialcore-diag`: link UART, encoder 2, tom I²S, confirmação de OTA
- [x] `zprobe-c6-usb-test`: DialLink sobre USB + ED scan 802.15.4
- [x] CI: testes + 3 firmwares + release por tag
- [x] `tools/dialink_cli.py`

**Para fechar a Fase 0 (bancada):**

1. Fazer o backup dos dois chips e gravar a diag no S3 pelo computador (uma vez).
2. Fazer **um OTA pelo iPad** (upload) e **um OTA pelo GitHub** (tag `v0.1.1`); testar o "voltar".
3. Responder H1–H9 (`01-hardware.md`) e salvar o relatório.
4. Gravar o `dialcore-diag` e confirmar HELLO, knob2 e o tom.
5. Testar o C6 pelo USB (opção A de ligação).

**Critério de saída:** pinos da UART confirmados, 40 ou 80 MHz decidido, OTA testado 3× sem cabo,
relatório anexado ao repositório.

## Fase 1: DialOS base

- BSP `dial_bsp` com os resultados da Fase 0 (sem detecção quando já se sabe a resposta).
- LVGL 9.x fixado, com flush pelas faixas de DMA, tema redondo e fontes pré-renderizadas.
- Launcher (knob = carrossel circular, toque = abrir), modelo de app/instância, event bus e
  gerenciador de recursos.
- Settings + credenciais em `nvs_sec` cifrado (HMAC), bootstrap pelo SD com apagamento.
- `factory` = recovery enxuto; a diag vira app.
- OTA do DialCore via DialLink (nível 3) com confirmação.
- Imagens assinadas (sem Secure Boot).
- **Saída:** boot < 1,5 s, knob → pixel < 25 ms p95, OTA dos níveis 2 e 3 testados.

## Fase 2: Home Assistant (HA Araruama + HA São Paulo)

- Engine HA: WebSocket por servidor, `subscribe_entities` filtrado, reconexão com backoff, cache de estado.
- Runtime declarativo v0 (`04`) + JSON Schema + validação/assinatura no CI.
- Ações seguras com PIN no knob.
- **Saída:** duas instâncias simultâneas, evento → pixel < 100 ms, 24 h sem vazamento de heap.

## Fase 3: ZProbe

- Firmware `zprobe-radio` no C6: sniff por canal, ED contínuo, resumos.
- App nativo ZProbe: espectro 11–26, top dispositivos (PAN/endereço), LQI/RSSI, captura pcap no SD.
- OTA do C6 pelo Dial (nível 4).
- **Saída:** sniff sustentado sem perdas no USB, pcap aberto no Wireshark.

## Fase 4: Rádios do DialCore e experiências

- Áudio: cues no DialCore, feedback sonoro no launcher.
- ESP-NOW / TH-NOW (canal independente do Wi-Fi do S3).
- BLE scan → Dual Survey com o Cardputer (Wi-Fi no S3 + BLE no DialCore + correlação).
- Universal Dial (o Dial como controle remoto de outros dispositivos via DialLink sobre ESP-NOW/TCP).
- Gestão de energia: tela apagada, light sleep, wake pelo knob/toque.

## Fase 5: Multiboot

- Hook no bootloader (boot-once do slot `guest` + knob no boot) **testado em placa de sacrifício**
  antes de qualquer gravação no Dial principal, porque o bootloader não tem OTA.
- Loja simples de firmwares convidados (lista no GitHub Releases).

## Dependências

```
Fase 0 ──► Fase 1 ──► Fase 2
              │  └──► Fase 3 (precisa do USB Host validado na Fase 0)
              └─────► Fase 4 (precisa da UART e do áudio validados na Fase 0)
Fase 1 ──────────────► Fase 5 (precisa de recovery + imagens assinadas)
```
