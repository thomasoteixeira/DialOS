# 06 — ZProbe no DialOS (o ZigProbe do Cardputer, versão Dial)

## Decisão

O ZProbe do DialOS **é o mesmo app do Cardputer** (`thomasoteixeira/zigbee-probe`, "TH Zigbee Field
Analyzer"), portado para o Dial. Isso significa:

- **Mesmo firmware no C6:** o `c6-probe` (ZigProbe). Um mesmo XIAO C6 serve ao Cardputer e ao Dial, sem
  regravar nada.
- **Mesmo protocolo:** linhas de texto com checksum `*XX` (`H`, `D`, `C`, `B`, `R`, `O`, `E`, `I`, `P`, `S`, `N`)
  e pacotes ESP-NOW `ZF2` (`L` linhas, `C` comando, `A` confirmação), com o mesmo encontro no canal Wi-Fi 1
  e a ida para o canal monitorado (13 para o Zigbee 25).
- **Mesmos arquivos no SD** (`/zigbee/points.txt`, `devices.csv`, `config.txt`, `walk_summary.csv`,
  `walk_detail.csv`, `survey.csv`, …): medições feitas no Cardputer e no Dial são comparáveis e se somam
  (baseline num, "depois" no outro).
- **Mesmas regras de análise:** nota do ponto (60 + 40), interferência 0–100, airtime por origem e
  destaque dos mmWave.
- **Funciona com ESP-NOW** (sem fio, como o Cardputer) e com **cabo USB**.

O protocolo DialLink **não** é usado entre o Dial e o C6 do ZProbe. O DialLink continua sendo o protocolo
S3↔DialCore. O `zprobe-c6-usb-test` deste repositório fica só como teste de bancada do USB Host.

## Transportes no Dial

| Transporte | Como | Estado |
|---|---|---|
| **ESP-NOW pelo DialCore** (preferido) | o rádio do ESP32 clássico fala `ZF2` com o C6 e repassa os pacotes ao S3 por DialLink; pode ir ao canal 13 como o Cardputer, e **o monitor de Wi-Fi do canal sobreposto também roda no DialCore** | **feito na v0.12.0** (falta testar no hardware) |
| **ESP-NOW no S3** (fallback) | o S3 fala `ZF2` direto. Conectado a um AP, ele fica preso ao canal do AP: manda `WCH <canal do AP>` ao C6, e o monitor do canal 13 não fica disponível. Em AP próprio/desconectado, ele pode usar o 13 | a fazer |
| **USB** (S3 USB Host) | o `c6-probe` já espelha todas as linhas do cabo (inclusive `D`/`C`/`B` por quadro) no USB-Serial-JTAG quando há um host. **Hoje só recebe:** comandos (`CH`, `SURVEY`, `BEACON`, `ED`…) chegam ao C6 só pela UART D6/D7 ou por ESP-NOW | escuta pronta na diag; comandos dependem de um patch pequeno no `c6-probe` (abaixo) |
| UART D6/D7 | o Dial não tem pinos livres sem solda | — |

Por que o DialCore é o lugar certo para o ESP-NOW: o S3 fica no Wi-Fi da casa (HA, OTA), e o canal
dele é o do AP. O Cardputer usa um rádio inteiro para ESP-NOW + monitor no canal 13. No Dial, quem tem um
rádio inteiro livre é o DialCore. Com ele, o comportamento é idêntico ao do Cardputer, e o S3 nunca muda
de canal.

### Relay ESP-NOW no DialCore (serviço DialLink `ESPNOW`, genérico)

O DialCore é um rádio "burro": a lógica `ZF2` (sequência, reenvio de comandos a cada 70 ms, `KA` a cada
3 s, busca alternando 1↔13) roda no S3, no app ZProbe.

| Tipo | Mensagem | Payload |
|---|---|---|
| 0x0601 | `ESPNOW_START` | `dl_espnow_start_t`: canal, filtro de magic (`ZF2`) → result |
| 0x0602 | `ESPNOW_STOP` | rádio desligado → result |
| 0x0603 | `ESPNOW_SET_CHANNEL` | `u8` canal Wi-Fi 1..13 |
| 0x0604 | `ESPNOW_TX` | MAC destino (FF… = broadcast) + bytes; sem resposta |
| 0x0605 | `ESPNOW_RX` (evento) | `dl_espnow_rx_t` (MAC origem, RSSI, canal) + bytes |
| 0x0606 / 0x0607 | `WIFI_MON_START` / `STOP` | MAC a ignorar (o do C6) |
| 0x0608 | `WIFI_MON_SUMMARY` (evento, 1 s) | `dl_wifi_mon_t`: pacotes/s, bytes/s, RSSI máximo, pacotes do C6, contadores do relay |

O rádio do DialCore só liga com o app ZProbe aberto (Wi-Fi em RX gasta ~100 mA) e desliga ao sair,
quando o DialOS reinicia ou quando o enlace cai.

Banda: os resumos `R`/`O` saem 1×/s por dispositivo (~73 dispositivos × ~60 B ≈ 4–5 KB/s). Isso cabe com
folga na UART de 921600 (~90 KB/s).

### Patch proposto no `c6-probe` (repositório zigbee-probe)

Para o USB virar um transporte completo, o `cmd_task` do `c6-probe` também lê linhas do
USB-Serial-JTAG (além da UART e da fila ESP-NOW), com o mesmo tratamento do cabo (o primeiro comando
desliga o ESP-NOW). São ~15 linhas, e o Cardputer não é afetado. Com isso, o Dial controla o C6 pelo cabo
USB e também grava o C6 por ele (ROM pelo USB-Serial-JTAG, via esp-serial-flasher no USB Host).

## Como está no Dial (v0.12.0)

- **Núcleo** `components/zprobe` (`zp_core.c`, C puro): parser das linhas com `*XX`, tabela de
  dispositivos, nota do ponto (60 + 40), interferência, airtime/mmWave e as mesmas colunas dos CSVs. Os
  testes de host (`tests/zprobe`) rodam no CI com linhas reais do `c6-probe`. Fica pronto para virar o
  `core/` do zigbee-probe (é uma cópia).
- **Motor** `zp.c`: ZF2 (reenvio a cada 70 ms até o `A`, KA a cada 3 s), encontro no canal 1 e ida para
  o 13, alternando 1↔13 a cada 2 s na busca (igual ao `enowLinkTick`), conflito monitor × ESP-NOW,
  medição de 30 s (4 BEACON + 4 `ED 40`). Na primeira conversa manda `CH <canal>`, `ENOW WIN 2000 150`
  e `APP`, como o Cardputer.
- **Arquivos** em `/zigbee` no microSD (sem cartão, na memória interna `/sys/zigbee`). Se faltar
  `devices.csv`, `points.txt` ou `config.txt`, o Dial baixa os do repositório zigbee-probe. O canal vem
  do `config.txt` (`channel=`); sem ele, canal 25 (o Dial ainda não faz o SCAN automático). As medições
  do Dial saem no `walk_summary.csv` com `transport` = `dial`.
- **App ZProbe**: Ao vivo, Medir ponto (lista do `points.txt` com antes/depois, anel de 30 s,
  resultado com nota, interferência, melhor router e quem gera tráfego), Fase (toque duas vezes) e
  Link (perda de pacotes e Wi-Fi do canal). A tela fica acesa durante a medição.
- Ainda não: Interferência (survey 11–26), Router, SCAN do canal, notas digitadas (WebUI).

## Código compartilhado

Hoje a lógica está no `cardputer/src/main.cpp` (Arduino). A proposta é extrair no próprio repositório
zigbee-probe um núcleo portátil, sem Arduino, usado pelos dois apps:

```
zigbee-probe/core/   (C/C++ puro, sem Arduino nem ESP-IDF)
  zp_line     parser de linhas + checksum *XX, comandos com *XX
  zp_zf2      pacotes ZF2 (L/C/A), reenvio de comandos, KA, busca de canal
  zp_model    tabela de dispositivos (RSSI mediana/máx, LQI, quadros, bytes, origem NWK), mmWave
  zp_score    nota do ponto, interferência, airtime
  zp_csv      escrita dos CSVs (mesmos cabeçalhos)
```

O Cardputer continua com a UI de teclado. O DialOS usa o núcleo como componente ESP-IDF (submódulo git
ou `idf_component.yml` com URL git) e faz a UI própria. Fonte única: corrigir a nota ou o parser corrige os
dois aparelhos.

## A UI no Dial (sem teclado)

Todas as telas seguem o padrão em anel (ver `02`, "Menus em anel"): os dados ficam nas barras da
borda, e as informações e as ações no centro.

| Tela | Knob | Toque |
|---|---|---|
| Menu | escolhe entre Ao vivo, Medir, Interferência, Rede, Fase e Link (barras coloridas) | abre |
| Ao vivo | escolhe o aparelho: os 16 mais fortes, um por barra (altura = RSSI, mmWave em laranja); nome, RSSI e tipo ficam no centro | BEACON |
| Medir ponto | escolhe o ponto do `points.txt` (uma barra por ponto, colorida pela nota da fase) | mede (30 s, 4 BEACON + 4 ED, anel de progresso) |
| Interferência | gira o espectro 11–26 desenhado **ao redor do círculo** | survey |
| Router | rola os vizinhos do ZigRouter | pede vizinhos |
| Fase | BASELINE ↔ DEPOIS | confirma (toque duplo) |
| Link (v0.21) | — | — (só leitura). 4 barras: link, perda ESP-NOW dos últimos 10 s, sinal (heartbeat) e monitor Wi-Fi; no centro "pronto para medir" quando o C6 está no canal, mandando H e perdendo ≤ 10% |

**Qualidade da captura (v0.21, core `zp_walk_quality`, igual ao Cardputer v0.9):** `invalida` = menos
de 20 heartbeats nos 30 s ou o C6 em outro canal por 3 s ou mais → **sem nota** (score −1; link caído
não é ponto morto) e o toque volta ao mesmo ponto; `parcial` = 20–26 s de link, ESP-NOW perdeu > 10% ou
menos de 3 das 4 leituras de ED → nota com aviso. Colunas `quality,quality_why` no fim do
`walk_summary.csv`; o arquivo antigo é migrado no lugar (por um `.tmp`), sem virar `_old`. Medir ponto
ignora linhas inválidas, marca as parciais e avisa quando o antes foi pelo cabo (mediana por quadro) e o
depois não (mediana de resumos de 1 s).

Texto (nota de um ponto, ponto novo): o Dial não tem teclado. Isso vai pela **WebUI no iPad**, ou por
etiquetas prontas escolhidas no knob ("porta aberta", "router novo", …).

## Ligação por cabo USB

```
Dial USB-C (orientação do S3)  ──D+/D−/GND──  XIAO ESP32-C6 USB-C
                                               └── alimentação própria (bateria do XIAO ou 5V externo)
```

1. **Não há 5V no Dial na bateria** (sem boost). O C6 precisa de alimentação própria.
2. **Orientação do USB-C:** só um lado enumera o S3. Marque o cabo.
3. **Backfeed:** prefira um cabo/adaptador sem VBUS (só dados) até medir.
4. **Com o USB Host ligado, o console USB do S3 deixa de existir.** Os logs vão para a WebUI e o SD.

## Fase 0: o que a diag já testa

A página USB da diag reconhece **dois** firmwares no C6:

- **`c6-probe` (ZigProbe real):** lê as linhas espelhadas, valida o `*XX`, mostra
  `ZigProbe <versão> ch<canal>` e conta linhas boas/ruins e quadros Zigbee (`D`/`C`/`B`). **Não precisa
  regravar o C6 do Cardputer.**
- `zprobe-c6-usb-test` (DialLink): HELLO, stream com detecção de lacunas e ED scan.

Critério: enumeração, linhas `H` recebidas com 0 checksums ruins, e reconexão sozinha depois de tirar e
pôr o cabo. O ESP-NOW entra na Fase 3, junto com o relay no DialCore.
