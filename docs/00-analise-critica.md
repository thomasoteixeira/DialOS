# 00 — Análise crítica do briefing

> Estado: arquitetura conceitual e firmware da Fase 0 **compilado, ainda não validado em bancada**.
> Tudo o que está marcado como *medido* vem de terceiros (ver `01-hardware.md`); o que está
> marcado como *inferido* foi lido no esquemático e precisa ser confirmado no Dial real.

## 1. O que o briefing acerta

- **Uma plataforma, e não uma coleção de firmwares.** Ter um launcher, engines nativas
  compartilhadas e apps declarativos é o caminho certo num dispositivo com 16 MB de flash e
  8 MB de PSRAM. Trocar de firmware para mudar de app custa segundos, gasta flash e quebra
  o estado. A exigência de "não separar apps em firmwares sem medição" está correta.
- **Separar a engine da instância.** HA Araruama e HA São Paulo são duas *configurações* da
  mesma engine Home Assistant. Isso evita duplicar código e torna os apps declarativos triviais.
- **Performance como requisito**, não como polimento. O display de 360×360 em QSPI define o teto
  de quadros por segundo, e é justamente ele que precisa ser medido primeiro (feito na Fase 0).
- **Credenciais fora dos pacotes** e ações de alarme com confirmação: é o modelo de ameaça certo
  para um objeto que fica sobre a mesa e pode ser pego por qualquer pessoa.
- **Sem solda interna.** Isso restringe o projeto de verdade (ver §2) e foi tratado como
  restrição dura.

## 2. Premissas que a investigação de hardware derrubou ou corrigiu

| Premissa implícita | Realidade encontrada | Consequência no projeto |
|---|---|---|
| CN1 pode ser uma porta de expansão (UART/I²C livre) | CN1 (PM127-2-05, 2×5 de 1,27 mm) **parece ser o conector placa-a-placa** da sub-placa de USB-C/carregador/jack/BOOT: leva 5V, USB D+/D− dos dois chips, GPIO0 e OUTL/OUTR | Não há porta livre sem solda. O C6 do ZProbe fala por **ESP-NOW** (como no Cardputer) ou pelo **USB-C**, com o S3 como USB Host (ver `06`) |
| O knob tem botão (clique) | **Não há chave sob o knob.** Na prática, são dois pulsos ativos-baixos, um por sentido (GPIO8 = horário, GPIO7 = anti-horário), não um encoder em quadratura | Confirmar = **toque** na tela. "Voltar" = gesto/toque longo. Toda a UI foi desenhada sem clique |
| UART interna S3↔ESP32 bem definida | O esquemático diz S3 TX=38/RX=48; medições de terceiros (captura com fio + duas imagens de fábrica) dizem **TX=40/RX=39** a 921600. O lado do ESP32 concorda: TX=IO23, RX=IO18 | O firmware **detecta o par de pinos em tempo de execução** (`DIAG_LINK_PINS=AUTO`). GPIO38 só é usado como enable do háptico se não for a UART |
| O S3 controla o ESP32 secundário (reset/boot) | ESP32_EN e IO0 do secundário vão **apenas ao CH340** (RTS/DTR) | O S3 **não consegue** resetar nem colocar o DialCore em bootloader. A atualização do DialCore é OTA de aplicação com rollback. A recuperação é pelo USB-C invertido + computador |
| Medir bateria sempre | BATT_ADC (GPIO1) mede o trilho "5V"/2. Na bateria, esse trilho ≈ VBAT; **no USB, a tensão da bateria fica invisível** | O indicador de bateria só é confiável fora do USB. No USB mostra "carregando/USB". A diag marca WARN e não FAIL |
| 5V disponível na bateria para alimentar acessórios | TLV62569 é um *buck* a partir do 5V; não há boost | **Sem 5V na bateria.** O C6 precisa de alimentação própria (bateria do XIAO / adaptador OTG com passagem de energia) |
| O S3 faz o áudio | O DAC PCM5100A tem o mute (XSMT) no IO32 do ESP32 clássico e o I²S do clássico; o CH445P (seletor I²S, select = GPIO0 do S3) não muda nada nas medições | **Áudio é serviço do DialCore.** O S3 envia *cues* (IDs de sons gravados no DialCore), não PCM: 44,1 kHz estéreo não cabe na UART com folga |
| Um USB-C | A orientação do conector escolhe o chip: de um lado o USB nativo do S3 (303a:1001), do outro o CH340 do ESP32 (1a86:7523) | Gravar cada chip pede virar o cabo. O OTA elimina isso no dia a dia |
| Operar só pelo iPad | Safari no iPad **não tem WebSerial** | A **primeira gravação exige um computador** (uma única vez por chip). Depois, tudo é OTA pelo navegador do iPad |
| ESP-IDF traz USB Host, cJSON e mDNS | No **v6.x** eles saíram do core e vêm do Component Registry (`espressif/usb`, `usb_host_cdc_acm`, `mdns`, `cjson`) | `idf_component.yml` no projeto. O CI baixa os componentes; builds offline usam `DIALOS_EXTRA_COMPONENTS` |

## 3. Riscos técnicos, em ordem de impacto

1. ~~**Os pinos da UART interna.**~~ **Resolvido na bancada: TX=38 / RX=48 a 921600, DialLink funcionando.** Se nenhum dos dois pares funcionar, o DialCore fica inacessível
   pelo S3, e áudio, encoder 2, BLE/BT e ESP-NOW dependem dele. *Mitigação:* a detecção automática
   na Fase 0 e o contador de bytes `0xBD` (protocolo de fábrica) mostram se há algo do outro lado,
   mesmo antes do DialCore novo ser gravado.
2. **Throughput do display.** As medições de terceiros mostram 80 MHz funcionando (14,4 ms/quadro
   cheio), mas a PSRAM não alimenta o DMA diretamente nessa frequência. *Mitigação:* faixas de DMA na
   RAM interna (implementado). O padrão é 40 MHz, e 80 MHz fica atrás de uma opção Kconfig até ser medido.
3. **USB Host com o C6** (a alternativa por cabo ao ESP-NOW). Funciona com D+/D−/GND; os riscos são *backfeed* de VBUS e a orientação do
   cabo. *Mitigação:* o C6 se alimenta sozinho, e há um cabo/adaptador dedicado e documentado. É opcional,
   ligado por toque na Fase 0.
4. **Multiboot × Secure Boot.** Rodar firmwares de terceiros arbitrários é incompatível com Secure Boot
   (que exige imagens assinadas pela mesma chave). *Decisão:* na Fase 1, apps assinados *sem* Secure
   Boot (`CONFIG_SECURE_SIGNED_APPS_NO_SECURE_BOOT`). Secure Boot fica como decisão consciente,
   porque é irreversível.
5. **O bootloader não pode ser atualizado por OTA.** Qualquer recurso que dependa do bootloader
   (multiboot "boot-once" do slot `guest`, atalho de recuperação girando o knob no boot) precisa estar
   **certo na primeira gravação**. Por isso ele é a última coisa a fechar na Fase 1, e não a primeira.
6. **Runtime declarativo virando uma linguagem de programação.** Esse é o risco clássico. *Decisão:*
   sem scripting geral, só bindings, expressões limitadas e ações nomeadas (ver `04`).

## 4. Decisões tomadas

- **ESP-IDF v6.1.1** fixado (escolha do usuário). Toolchain GCC 15.2.
- **OTA desde a primeira gravação**, com página web bonita, rápida e com rollback. O firmware de
  diagnóstico já é atualizável pelo iPad (ver `05` e `08`).
- **Protocolo DialLink próprio**, simples e testado: COBS + CRC-32 + ACK/retransmissão + janela.
  O mesmo código roda no S3, no ESP32, no C6 e no host. Os testes passam com 40% de perda e 10% de
  corrupção, sem duplicatas nem perdas.
- **Nada de LVGL na Fase 0.** A diag usa um framebuffer próprio (para medir o hardware sem o custo
  de uma biblioteca). LVGL 9.x entra na Fase 1, com versão fixada.
- **Detecção em tempo de execução** para tudo o que o hardware deixa em dúvida (pinos da UART, enable
  do háptico, rotação). Os resultados vão para o relatório, que alimenta `01-hardware.md`.

## 5. O que fica explicitamente fora da Fase 0

Apps Home Assistant, ZProbe completo, Dual Survey, Universal Dial, ESP-NOW, runtime declarativo e
multiboot. Todos dependem de respostas que só a bancada dá (pinos, áudio, throughput). O roadmap em
`09-roadmap.md` amarra cada um a um critério de saída medido.
