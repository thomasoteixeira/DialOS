# 02 — Arquitetura DialOS / DialCore

## Princípios

1. **Um firmware principal, muitos apps.** Os apps nativos são linkados estaticamente no DialOS. Os apps
   declarativos são dados (pacotes) interpretados por um runtime. Trocar de app = trocar de tela,
   em menos de 100 ms, sem reboot.
2. **Engines compartilhadas, instâncias configuradas.** Uma engine (Home Assistant, ZProbe, Survey…)
   é carregada uma vez e serve N instâncias (HA Araruama, HA São Paulo).
3. **O hardware é dono dos recursos; os apps pedem emprestado.** Rádio, USB Host, áudio, háptico e SD
   passam por um gerenciador de recursos com prioridade e preempção.
4. **Medir antes de separar.** Um app só ganha firmware próprio (slot `guest`, multiboot) se uma
   medição mostrar que ele não cabe junto (RAM, latência ou rádio exclusivo).
5. **Tudo atualizável sem cabo** depois da primeira gravação.

## Divisão entre os chips

| Função | DialOS (ESP32-S3) | DialCore (ESP32 clássico) | Rádio externo (XIAO C6) |
|---|---|---|---|
| UI, display, touch, knob 1, háptico | ✔ | | |
| Wi-Fi STA/AP, HTTP, OTA, mDNS | ✔ | | |
| Home Assistant (WebSocket) | ✔ | | |
| Armazenamento (SD, sysfs, NVS cifrado) | ✔ | NVS próprio | |
| Áudio (DAC, cues, tons) | | ✔ | |
| Encoder 2 | | ✔ | |
| BLE scan / GATT, Bluetooth Classic (A2DP) | | ✔ | |
| ESP-NOW `ZF2` com o C6 do ZProbe + monitor Wi-Fi do canal sobreposto | | ✔ (relay) | |
| IEEE 802.15.4: sniff, ED scan (ZProbe) | | | ✔ (`c6-probe`, o mesmo do Cardputer) |

Por que o rádio Bluetooth/ESP-NOW fica no DialCore: o S3 precisa do Wi-Fi o tempo todo (HA + OTA), e
dividir o mesmo rádio entre Wi-Fi e BLE/ESP-NOW custa latência e troca de canal. O DialCore tem um
rádio inteiro livre, e o custo é só a UART de 921600 baud (~90 KB/s úteis). Isso basta para
eventos, resumos e comandos, não para streams brutos.

## Camadas do DialOS

```
┌────────────────────────────────────────────────────────────────────────┐
│ Launcher · Apps nativos · Apps declarativos (runtime)                  │  apps
├────────────────────────────────────────────────────────────────────────┤
│ Engines: HA · ZProbe · Survey · Companion (BLE/USB)                    │  engines
├────────────────────────────────────────────────────────────────────────┤
│ Serviços: ui (LVGL) · input · haptic · net · ota · storage · power ·   │  serviços
│           link (DialLink → DialCore) · usbhost (DialLink → C6) · log   │
├────────────────────────────────────────────────────────────────────────┤
│ Gerenciador de recursos · Event bus · Settings/credenciais (NVS enc.)  │  núcleo
├────────────────────────────────────────────────────────────────────────┤
│ BSP Dial (pinos, init, detecção) · ESP-IDF v6.1.1 · FreeRTOS SMP       │  plataforma
└────────────────────────────────────────────────────────────────────────┘
```

### Núcleo: CPU e memória

| Recurso | Política |
|---|---|
| Core 1 | UI: LVGL, flush do display, input. Nada bloqueante. |
| Core 0 | Wi-Fi/lwIP, HTTP, DialLink, USB Host, engines |
| RAM interna (~320 KB livres) | DMA do display (2 faixas × 30 linhas × 720 B ≈ 43 KB), pilhas de tarefas, buffers de rádio e ISRs |
| PSRAM (8 MB) | framebuffer(s) de 253 KB, heaps de apps, caches de imagens, buffers do HA, relatórios |
| Prioridades | ISR knob → tarefa input (alta) → UI → link/USB → net → engines → tarefas de fundo |

Meta de latência knob→pixel: **< 25 ms p95** (um quadro a 40 MHz custa ~29 ms no pior caso,
14 ms a 80 MHz; quadros parciais custam bem menos). A Fase 0 mede a parte ISR→UI.

### Event bus

Implementado em `firmware/dialos-s3/main/bus.c` (v0.14.0). Eventos pequenos (até 64 bytes de dados)
por domínio: `NET` (Wi-Fi subiu/caiu), `LINK` (DialCore voltou/sumiu, resultado do BLE), `OTA` (fase
mudou, DialOS ou DialCore), `POWER` (aviso de bateria), `HA` (conexão de cada casa), `ZP` (avisos do
ZProbe). Quem produz chama `bus_post()`, que nunca bloqueia: com a fila cheia o evento é descartado e
contado (`bus_dropped()`).

Dois tipos de assinante:

- `bus_on()`: roda na task do barramento (motores, como o ZProbe guardando o resultado do BLE). Não
  pode demorar.
- `bus_on_ui()`: roda na task da UI, com o lock do LVGL (um `lv_timer` esvazia a fila). Telas assinam
  ao abrir e cancelam ao fechar, então um app em segundo plano não gasta nada.

Não é `esp_event`: com ele, cancelar a assinatura a partir da task da UI enquanto o loop espera o lock
do LVGL trava as duas. Aqui os eventos de tela são entregues pela própria task da UI, então `bus_off()`
no `close()` de uma tela é sempre seguro e nenhum evento chega depois.

Hoje: a barra de status do launcher atualiza na hora com Wi-Fi, HA e bateria; os avisos de bateria
(toast + vibração) e os do ZProbe chegam pelo barramento em vez de cada tela perguntar a cada tick.

## Modelo de app

```c
typedef struct {
    const char *id;            /* "ha", "zprobe", "diag"                      */
    const char *engine;        /* engine requerida, ou NULL                    */
    uint32_t    resources;     /* RES_WIFI | RES_USB_HOST | RES_AUDIO ...      */
    uint32_t    psram_budget;  /* bytes, verificado na abertura                */
    void (*on_create)(app_ctx_t *, const app_instance_cfg_t *);
    void (*on_resume)(app_ctx_t *);   /* ganhou a tela                         */
    void (*on_input)(app_ctx_t *, const input_evt_t *);
    void (*on_pause)(app_ctx_t *);    /* perdeu a tela, pode continuar em bg   */
    void (*on_destroy)(app_ctx_t *);
} app_desc_t;
```

- **Instância** = app + configuração (por exemplo, `ha@araruama` com URL e ID de credencial). O launcher
  lista instâncias, não apps.
- **Engines** têm ciclo de vida próprio: `start` na primeira instância que precisa delas, `stop`
  depois de N segundos sem uso. A engine HA mantém **uma conexão WebSocket por servidor**,
  compartilhada entre as telas daquele servidor.
- **Apps declarativos** são instâncias do app nativo `runtime` (ver `04`).

### Entrada sem botão

| Ação | Gesto |
|---|---|
| Navegar / ajustar valor | girar o knob |
| Confirmar / ativar | toque |
| Voltar | deslizar para a direita, ou toque longo na borda |
| Launcher | toque longo no centro (≥ 600 ms) |
| Ação perigosa (alarme, fechadura) | tela de confirmação + PIN no knob (girar escolhe os dígitos) |

O háptico confirma cada passo de knob em listas (efeito curto) e cada ação (efeito "click forte").

### Peso do knob: um volante (v0.23)

`components/dial_ui/src/knob_dyn.c` (C puro, testado no PC em `tests/knob`) fica entre os pulsos do
knob e o app, para todos os apps. O modelo é um volante com atrito:

- **A mão é exata:** cada pulso anda 1/Sensibilidade item. Girando devagar (até ~6 pulsos/s) é só
  isso, em qualquer nível: preciso como a rolagem antiga da Casa.
- **Impulso:** acima de ~6 pulsos/s cada pulso também dá velocidade ao volante, proporcional a quanto
  mais rápido que isso ele veio (o ganho cresce com o quadrado da velocidade). Girando 1 s a 30
  pulsos/s: ~40 itens (leve), ~60 (média), ~110 (forte), contra 30 sem aceleração.
- **Inércia:** o atrito tira 63% da velocidade a cada 0,25 s; ao soltar, o volante continua e para
  sozinho. Quanto maior o impulso, mais longe: a 30 pulsos/s desliza ~4, ~8 e ~22 itens.
- **Item por item:** o app recebe sempre ±1 por vez (no máximo 3 por quadro), com um tique de
  háptico cada; a seleção desliza pela lista, nunca pula. Inverter o sentido freia na hora; um
  toque na tela também.
- **Modo por tela** (`dial_ui_set_knob_mode`): `KD_FREE` em listas e menus (tudo acima);
  `KD_VALUE` ao ajustar um valor (brilho, luz %, temperatura, minutos do Timer, volume): acelera,
  mas para junto com a mão; `KD_PRECISE` só a mão (PIN, Slides, Apps, Desfazer, escalas curtas dos
  Ajustes). O shell volta a `KD_FREE` em cada troca de app.
- Ajustes → **Aceleração**: desligada / leve / média / forte (padrão média) regula impulso e inércia
  juntos; **Sensibilidade** quantos pulsos por item.

### Menus em anel (padrão visual dos apps)

Desde a v0.17.0, menus e submenus dos apps seguem um padrão só (`ui_ring.c`):

- **Borda:** as escolhas (ou os dados) são barrinhas de ponta reta ao redor da tela, de 300° até 240°
  no sentido horário, com o topo livre para o botão de voltar. Elas usam o mesmo anel de 344 px da
  Interferência do ZProbe. Cada escolha tem uma cor. O knob move o foco; a barra em foco cresce para
  dentro e acende, e as outras ficam a 50%.
- **Centro:** a escolha em foco, com o círculo em degradê do launcher (ícone grande), o nome e uma
  linha curta. Embaixo dela vai o estado (bolinha colorida e poucas palavras, como na Casa). Tocar no
  centro abre a escolha; tocar numa barra abre aquela barra.
- **Ajustes do app:** uma pílula com a engrenagem embaixo, espelhando a do voltar. Os ajustes também
  são um anel.
- **Telas de dados** (Interferência, Ao vivo, Medir ponto, resultado) usam o anel para os dados, com
  um canal, um aparelho ou um ponto por barra, ou o score como progresso. As informações e as ações
  ficam no centro.
- Menos palavras e mais ícones: a dica do knob é ícone ⟲ ícone, e não texto.

## Gerenciador de recursos

| Recurso | Donos possíveis | Regra |
|---|---|---|
| `RES_WIFI` (modo/canal) | net (sempre), Survey (scan agressivo) | scan exclusivo por janela, net tem prioridade |
| `RES_USB_HOST` | ZProbe, diag | exclusivo; ligar o host desliga o console USB-JTAG |
| `RES_AUDIO` | qualquer um, via DialCore | fila com prioridade (alerta > feedback > mídia) |
| `RES_HAPTIC` | input, apps | preempção pelo mais recente |
| `RES_SD` | storage | FATFS com locks; apps usam a API de storage |
| `RES_BT_RADIO` (DialCore) | ZProbe (ESP-NOW, BLE passivo), desk companion (BLE HID) | o DialCore arbitra; o S3 pede via `SYS_START_SERVICE` |

Cada pedido retorna `GRANTED`, `QUEUED` ou `DENIED(motivo)`. Um app que não recebe o recurso mostra o
motivo e não fica travado.

## Energia (v0.24)

Bateria de 500 mAh: tudo que não está em uso fica desligado (`energy.c`, `power.c`, `ha.c`, `comp.c`,
`bsp_input.c`; DialCore `power.c`).

| Quando | O que desliga |
|---|---|
| Sempre | DialCore em baixo consumo sempre que o rádio dele está parado (80 MHz, sono leve, heartbeats a cada 5 s dos dois lados); rádio, tom ou OTA o acordam e ele volta sozinho 10 s depois |
| Sempre | Home Assistant: cada casa só conecta com o app dela aberto e desconecta 15 s depois de fechar |
| Bateria | Bluetooth da Mesa só fica ligado com o app Mesa aberto (sair desliga, abrir religa; no USB também); CPU a 160 MHz com a tela acesa |
| Tela escura | CPU pode cair a 80 MHz, Wi-Fi em modem sleep máximo, toque a 20 Hz |
| Tela apagada | Sono leve do S3: knob (nível baixo), INT do toque e a UART do DialCore (rajadas de 0x00 antes de cada quadro) acordam; o toque para de ser lido até acordar |
| Apagada 1 min (bateria) | Wi-Fi desligado; volta ao acender (direto na última rede, sem scan) |
| Apagada 30 min (bateria) | Hibernação (deep sleep); knob ou toque fazem um boot normal. Ajustes → Hibernar |

Relógio em descanso na bateria: fica o tempo de Ajustes → Relógio na bateria (padrão 5 min) e
apaga; da tela apagada, o primeiro toque ou giro mostra o relógio por 15 s.

Bateria: a tensão é compensada pela queda sob carga (corrente estimada pelo estado × ~0,5 Ω), e o
"cheio" é aprendido: 20 s depois de tirar do USB após ≥ 3 h carregando, aquela leitura vira 100 %.
O consumo médio (mA) sai da carga gasta na última hora; o log de 24 h (a cada 5 min, com a fração de
tela apagada) fica em `/api/power` e no gráfico do WebUI.

## DialCore

Firmware pequeno (~240 KB na Fase 0), atualizado pelo S3 via DialLink OTA:

- `link`: DialLink sobre UART1 921600 (TX IO23 / RX IO18).
- `input`: encoder 2 (IO19/IO22) → eventos `INPUT_KNOB2` agregados a cada 10 ms.
- `audio`: I²S 44,1 kHz → PCM5100A, controle de XSMT, tons e **cues** guardados na partição `cues`.
- Fases seguintes: `ble`, `bt` (A2DP sink/source), `espnow`, com o rádio arbitrado localmente.
- **Watchdog do link:** se o S3 ficar mudo por mais de 10 s, o DialCore silencia o áudio e para os rádios
  não essenciais.

Como o S3 **não consegue resetar o DialCore** (EN/IO0 só no CH340), o DialCore implementa
`SYS_REBOOT` por software e confirma cada nova imagem **somente depois** de receber `OTA_CONFIRM` do S3.
Sem confirmação, o bootloader volta à imagem anterior no próximo reset.

## C6 (ZProbe radio)

O XIAO ESP32-C6 roda o **`c6-probe` do projeto zigbee-probe**, o mesmo firmware do Cardputer. O app ZProbe
do DialOS é a versão Dial do app do Cardputer: o mesmo protocolo de linhas `*XX` e `ZF2`, os mesmos
arquivos no SD e as mesmas notas. Ele fala com o C6 por **ESP-NOW** (pelo rádio do DialCore, ou do S3
como fallback) ou por **cabo USB** (S3 como USB Host). Detalhes em `06-usb-c6-zprobe.md`.
