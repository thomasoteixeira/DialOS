# 01 — Hardware: Waveshare ESP32-S3-Knob-Touch-LCD-1.8 ("Dial")

## Fontes e grau de confiança

| Marca | Significado |
|---|---|
| **M** | Medido por terceiros em hardware real: documentação de hardware do projeto `teetotum-rs/firmware` (captura de UART com fio, dumps das duas imagens de fábrica, testes de display) |
| **E** | Lido nos esquemáticos publicados (PNG em `Sandjab/Waveshare-Knob`, docs/schematics) |
| **D** | Código de demonstração da Waveshare (ESP-IDF) |
| **?** | Conflito ou dúvida: a Fase 0 mede |

O site da Waveshare não estava acessível a partir do ambiente de desenvolvimento. Quando as fontes
divergem, vale **M > D > E**, e o firmware de diagnóstico verifica.

## Visão geral

```
            ┌──────────────────────── ESP32-S3R8 (DialOS) ───────────────────────┐
 USB-C ─────┤ USB nativo (GPIO19/20)    QSPI ST77916 360×360 (CS14 CLK13 D15-18) │
 (lado A)   │ I²C SDA11/SCL12: CST816D 0x15 (touch) · DRV2605L 0x5A (háptico)    │
            │ Knob: GPIO8 = horário, GPIO7 = anti-horário (pulsos, sem botão)    │
            │ SDMMC 4-bit · PDM mic 45/46 · BATT_ADC GPIO1 · BL GPIO47           │
            │ UART ↔ DialCore: 40/39 (M) ou 38/48 (E)                            │
            └─────────────────────────────┬──────────────────────────────────────┘
                                          │ 921600 8N1
            ┌─────────────────────────────┴──────── ESP32-U4WDH (DialCore) ──────┐
 USB-C ─────┤ CH340 (RTS/DTR → EN/IO0)   UART TX=IO23 RX=IO18                    │
 (lado B)   │ Encoder 2 (mesmo eixo): IO19/IO22                                  │
            │ I²S → PCM5100A: BCK IO25, DIN IO26, LRCK IO27, XSMT (mute) IO32    │
            └────────────────────────────────────────────────────────────────────┘
```

## ESP32-S3R8

| Item | Valor | Fonte |
|---|---|---|
| Flash | 16 MB (QIO) | M |
| PSRAM | 8 MB octal (80 MHz) | M |
| Display | ST77916 QSPI 360×360, RGB565 | M/D |
| LCD CS / CLK | GPIO14 / GPIO13 | E/D |
| LCD D0–D3 | GPIO15 / 16 / 17 / 18 | E/D |
| LCD RST | GPIO21 | E/D |
| Backlight | GPIO47 (LEDC PWM) | E/D |
| LCD TE | aparentemente não conectado | M |
| Touch | CST816D, I²C 0x15, SDA11/SCL12 | E/D |
| Touch INT | GPIO9: apenas um pulso, por isso **o firmware faz polling a 100 Hz** | M |
| Touch RST | GPIO10 | ? |
| Háptico | DRV2605L, I²C 0x5A, motor LRA (~161 Hz) | E/M |
| Enable do háptico | HAPTIC_EN ligado ao 3V3 (esquemático); **confirmado na bancada**: o háptico funciona sem o GPIO38 | **Bancada** |
| Knob | GPIO8 = horário, GPIO7 = anti-horário; um pulso ativo-baixo de 15–30 ms por passo; ~37–41 passos/volta | M |
| Botão no knob | **não existe** | M/E |
| microSD | SDMMC 4-bit: CLK4 CMD3 D0=5 D1=6 D2=42 D3=2 | E/D |
| Microfone PDM | GPIO45 / GPIO46 | E |
| BATT_ADC | GPIO1 = trilho "5V" ÷ 2 (R62/R63 no net 5V) | E |
| UART com o DialCore | **TX=38 / RX=48, 921600** — confirmado na bancada (HELLO do `dialcore-diag`). Os pinos 40/39 do teetotum não valem para esta placa | **Bancada** |
| CH445P (seletor I²S) | select = GPIO0 do S3; medido: não tem efeito audível | M |

### Display: detalhes que importam para a performance

- A tabela de init de 184 entradas da Waveshare (B2=24, B5=44, B6=8B) é a mesma da fábrica. A tabela
  padrão da Espressif deixa a imagem desbotada. Usamos a da Waveshare (`firmware/diag-s3/main/st77916_init.h`).
- **80 MHz funciona** (14,4 ms por quadro cheio, incluindo a cópia da PSRAM) **(M)**. Porém a PSRAM
  não sustenta o DMA diretamente a 80 MHz: as linhas passam por **duas faixas de 30 linhas na RAM
  interna**, com DMA alternado (implementado em `lcd.c`).
- O painel pode estar montado a 180°: teetotum usa MADCTL 0xC0, a Waveshare usa 0x00. Isso é
  configurável em `DIAG_ROTATE_180`. A página DISPLAY da diag desenha um triângulo "para cima": se ele e o texto aparecerem de cabeça para baixo na posição de uso, recompile com a opção ligada.

## ESP32-U4WDH (DialCore)

| Item | Valor | Fonte |
|---|---|---|
| Flash | 4 MB embutida, sem PSRAM | E/M |
| UART com o S3 | TX = IO23, RX = IO18 | E/M |
| Encoder 2 | IO19 / IO22, no mesmo eixo do knob | E |
| I²S para o DAC | BCK IO25, DIN IO26, LRCK IO27 | E |
| Mute do DAC (XSMT) | IO32 | E |
| EN / IO0 | **somente no CH340** (RTS/DTR) | E |
| Consumo | ~50 mA sempre (não há enable vindo do S3) | M |

## Alimentação

- USB 5V → carregador → bateria. TLV62569 é um **buck** a partir do net 5V; **não existe boost**.
  Na bateria, o trilho "5V" ≈ VBAT, e **não há 5V para acessórios**.
- BATT_ADC lê o trilho ÷ 2. Na bateria, isso dá ≈ VBAT. No USB dá ≈ 5V e **esconde a bateria**.
  A diag reporta `USB` ou a tensão; a estimativa de carga só faz sentido na bateria.

## USB-C

Não há chip comutador. As duas fileiras de D+/D− do conector vão para chips diferentes:

| Orientação | Dispositivo enumerado |
|---|---|
| lado A | ESP32-S3 USB-Serial-JTAG `303a:1001` |
| lado B | CH340 `1a86:7523` → UART0 do ESP32 clássico, com auto-reset |

## Conector CN1

PM127-2-05 (2×5, 1,27 mm). Nos esquemáticos, leva 5V, USB_DN/DP (S3 GPIO19/20), USB_ESP32 DP/DN,
GPIO0 e OUTL/OUTR. **Muito provavelmente é o conector da sub-placa** (USB-C, carregador, jack e BOOT),
e não uma expansão livre. Abra a carcaça e confirme antes de qualquer plano que dependa dele.

## Perguntas abertas: o que a diag da Fase 0 responde

| # | Pergunta | Como a diag mede | Onde aparece |
|---|---|---|---|
| H1 | Pinos da UART S3↔ESP32 | sonda GPIO39/48 com pull-down, abre a UART, conta bytes `0xBD` da fábrica e HELLO do DialCore | página LINK, relatório |
| H2 | Enable do háptico é o GPIO38? | se a UART não usa o 38, liga o 38 e lê o STATUS do DRV2605L | página HAPTIC |
| H3 | Rotação do painel | triângulo "para cima" na página DISPLAY; o ponto do toque (página INPUT) deve cair sob o dedo | páginas DISPLAY/INPUT |
| H4 | 80 MHz estável? | benchmark de quadros cheios; recompile com `DIAG_LCD_PCLK_MHZ=80` | página DISPLAY |
| H5 | Passos por volta e latência do knob | contador, p50/p95 da latência ISR→tela | página INPUT |
| H6 | Encoder 2 no mesmo eixo | contador `knob2` via DialLink ao girar | página LINK |
| H7 | Áudio pelo DialCore | toque o tom (I²S + XSMT) | página LINK → "tom" |
| H8 | Velocidade do microSD | 4 MB de escrita/leitura | página SD |
| H9 | USB Host com o C6 | enumeração CDC + linhas do `c6-probe` (ZigProbe do Cardputer) com checksum, ou HELLO + stream do firmware de teste | página USB |

Cada execução grava `/sdcard/dialos-diag/report-NNN.txt` e oferece o relatório no iPad (`/api/report`).
**Esses relatórios são a fonte para promover linhas desta página de "?" para "medido".**

## Backup antes de gravar (obrigatório)

Antes de qualquer gravação, guarde as imagens de fábrica dos **dois** chips. Elas são a única forma de
voltar ao firmware original.

ESP32-S3 (cabo na orientação que enumera `303a:1001`):

```bash
python -m esptool --chip esp32s3 -p /dev/ttyACM0 -b 921600 read-flash 0 0x1000000 dial-s3-factory.bin
```

ESP32 clássico (cabo invertido, enumera o CH340 `1a86:7523`):

```bash
python -m esptool --chip esp32 -p /dev/ttyUSB0 -b 921600 read-flash 0 0x400000 dial-esp32-factory.bin
```

Guarde os dois arquivos **fora** do microSD e fora do repositório (eles contêm a calibração de RF e,
possivelmente, dados da fábrica).

## Resultados da bancada — Dial #1, diag v0.1.0 (13/12/2026)

| # | Resultado | Leitura |
|---|---|---|
| — | Display: init OK, **21,6 ms/quadro a 40 MHz**; texto legível e na orientação certa | a tabela de init da Waveshare está certa; MADCTL 0x00 (sem rotação) |
| — | Touch: CST816D, chip id 0xB6, fw 0x03 | confirmado |
| H1 | Sonda com pull-down: **GPIO48 alto 20/20**, GPIO39 alto 0/20 | há uma linha UART ociosa (nível alto) em **GPIO48** → provável **S3 RX = 48, TX = 38**, como diz o esquemático (diverge do teetotum: pode ser revisão de placa). Confirmar com o HELLO do `dialcore-diag` |
| H2 | Háptico funciona **sem** usar o GPIO38 (DRV2605L id 7, diag 0xE0, autocal OK, LRA ≈ 169 Hz) | HAPTIC_EN está mesmo ligado ao 3V3, como no esquemático. O GPIO38 fica livre para a UART |
| — | Trilho 5V no USB: 4674 mV | bateria invisível no USB, como previsto |
| H8 | microSD 480 MB, 4-bit a 40 MHz: escrita 1,9 MB/s, leitura 5,0 MB/s, 0 erros | o barramento funciona; o cartão de teste é lento |
| — | Flash 16 MB, PSRAM 8 MB, S3 rev v0.2 | confirmado |
| — | RAM interna livre: 90 KB, maior bloco 31 KB (com Wi-Fi, HTTP e USB Host) | apertado: na Fase 1, mover mais buffers para a PSRAM |
| — | Wi-Fi: AP de setup OK; scan acha a rede da casa no canal 9 (−59 dBm) | ok |

**H1 fechado:** com o `dialcore-diag` gravado, a página LINK mostra `pins tx38 rx48 921600` e `dialcore-diag 0.1.0`
(HELLO do DialLink recebido). Touch e knob: OK (relato do usuário).

**Estado (dez/2026):** H1–H8 fechados. H3 orientação certa; H4 80 MHz estável e escolhido (Auto,
v0.4.1); H5 latência medida no próprio DialOS (61 ms típico / 77 ms p95 a 80 MHz); H6 knob 2 e H7 tom
pelo `dialcore-diag`: OK (relato do usuário); OTA do S3 e do DialCore pelo iPad e pelo GitHub em uso
desde a v0.2.0. **Pendente só o H9 (C6 pelo USB):** ver `06` §"Ligação por cabo USB". Sem bateria, o
Dial só liga pelo mesmo USB-C onde o C6 entraria; o teste precisa de um adaptador USB-C OTG com entrada
de carga (alimenta o Dial e o C6, dados entre os dois) ou espera a bateria.
