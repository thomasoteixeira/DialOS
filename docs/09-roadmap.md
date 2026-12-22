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

1. [x] Fazer o backup dos dois chips e gravar a diag no S3 pelo computador (uma vez).
2. [x] Fazer **um OTA pelo iPad** (upload) e **um OTA pelo GitHub**; testar o "voltar".
3. [x] Responder H1–H8 (`01-hardware.md`, resultados da bancada) — só falta o H9.
4. [x] Gravar o `dialcore-diag` e confirmar HELLO, knob2 e o tom.
5. [ ] Ligar o C6 do Cardputer (com o `c6-probe` como está) pelo USB e ver `ZigProbe <versão> ch25` na
   página USB da diag. Sem bateria no Dial, precisa de um adaptador USB-C OTG com carga (ou da bateria).

**Critério de saída:** pinos da UART confirmados, 40 ou 80 MHz decidido, OTA testado 3× sem cabo,
relatório anexado ao repositório.

## Fase 1: DialOS base

**v0.2.0 (feito):** `dial_bsp`, `dial_ui` (LVGL 9.6, 2 buffers de 24 linhas em DMA interna,
RGB565 já trocado, flush sem busy-wait, heap do LVGL na PSRAM), `firmware/dialos-s3` com launcher em
carrossel (knob + háptico, toque abre, deslizar volta), apps Sistema (estado + "Atualizar do GitHub"),
Ajustes (brilho no knob, salvo no NVS), DialCore (RTT, knob 2, tom) e "em breve" para Casa/ZProbe/
Survey/TH-NOW; overlay de OTA em qualquer tela; `wifi.txt` do SD importado para o NVS e apagado;
relógio por SNTP. **v0.2.0 em bancada:** OTA pela diag e pelo próprio DialOS ok.

**v0.3.0:** OTA do DialCore pelo DialLink (nível 3), progresso do DialCore no anel de OTA e na WebUI,
medida knob → tela (p50/p95) em Sistema, tempo de quadro medido no fim real do DMA.
**v0.4.0:** Sistema + Ajustes + DialCore num só app **Ajustes** (lista no knob; brilho e
sensibilidade do knob em editor de anel; girar a tela 0°/180°, tela e toque juntos). Knob: debounce
novo (só conta descida após ≥ 2 ms em alto e no máximo uma a cada 8 ms por linha) e sensibilidade
1–5 = 5…1 pulsos por passo (padrão 4). DialCore acompanha a versão do DialOS sozinho (baixa o
`dialcore-diag.bin` da release `v<versão do DialOS>`); "Atualizar do GitHub" avisa quando já está na
última versão.
Latência knob → tela medida na v0.3.0: 56 ms típico, 174 ms p95 (meta: p95 < 25 ms). Na v0.4.0:
o ISR do knob acorda a task da UI (antes: polling a cada 8 ms) e o quadro é desenhado na hora
(`lv_refr_now`, sem esperar o período de 16 ms); 2 unidades de desenho (os dois núcleos); buffers de
40 linhas; cache de sombra; a animação do launcher deixou de usar opacidade (que obrigava a renderizar
uma camada inteira a cada quadro) e agora só desliza ícone e textos.
**v0.4.1:** Ajustes → Velocidade da tela: 40 MHz, 80 MHz ou Auto (80, volta a 40 na bateria abaixo
de 20 %, com histerese até 30 %). A tabela de init sempre vai a 40 MHz; o clock de pixel troca entre
quadros, recriando o IO do painel. Escolher algo mais rápido é um teste: sem tocar "Manter" em 10 s,
volta ao anterior (um painel que não aguente 80 MHz nunca deixa a tela ilegível). Nota: o ganho de
bateria de 40 MHz é pequeno (o envio fica 2× mais longo, com o barramento ocioso no resto); o que
pesa é o brilho.
**v0.4.2:** p95 do knob até a tela estava em 305 ms (típico 37 ms). Causa provável: com
`LV_OS_FREERTOS` o LVGL desenhava em threads próprias, sem núcleo fixo e com prioridade 3, que o
Wi-Fi no núcleo 0 podia segurar; e a UI lia o sinal do Wi-Fi (`esp_wifi_sta_get_ap_info`) a cada
segundo. Agora `LV_OS_NONE`: tudo é desenhado na tarefa da UI, fixa no núcleo 1 com prioridade 8,
com um mutex recursivo próprio; o sinal é lido a cada 5 s por uma tarefa de prioridade 1.
**v0.6.0:** descanso da tela (`idle.c`): escurece (15 s–5 min, padrão 30 s, a ¼ do brilho) e depois
apaga ou mostra o **relógio sempre ligado** (1 min–30 min, padrão 2 min), tudo em Ajustes. Relógio:
hora grande no centro (fonte de 112 px só com dígitos), data, Wi-Fi e bateria/USB, no backlight a 1–20 % (padrão 6 %, ajustado no anel vendo o resultado na hora).
Modos: sempre / só no USB / não; na bateria ≤ 20 % vira tela apagada (volta em 30 % ou no USB). O
primeiro toque ou giro só acorda (nunca aciona nada); OTA em andamento mantém a tela acesa. PWM do
backlight passou a 10 bits para ter degraus finos perto do preto.
**v0.6.1:** relógio maior e sem o estado do alarme.
**v0.6.2:** desbloqueio a partir do relógio ou da tela apagada, com esforço ajustável em Ajustes →
Desbloqueio: leve (qualquer toque/giro), médio (~1/6 de volta ou segurar 0,4 s), firme (~1/3 de volta
ou 0,8 s). Um anel na borda enche e o backlight sobe junto; ao completar, clique háptico e o relógio se
dissolve (220 ms) na tela de baixo, já no brilho normal; soltando antes, volta a escurecer. Da tela
escurecida (ainda em uso) qualquer entrada acorda. Nada do gesto chega ao app.
**v0.6.3:** háptico no desbloqueio: oito "dentes" no caminho, cada vez mais firmes (tick 60 % → 80 % →
100 %), clique duplo ao abrir e um toque suave quando desiste e volta a travar.
**Decisões do dono (dez/2026):** nada de cifrar o chip: sem NVS cifrado, sem eFuse, sem Secure Boot e sem
flash encryption (risco de perder a chave e travar o Dial; esse nível de segurança não é necessário).
Assinatura de imagens e pacotes também fica fora por ora: a origem é o GitHub por HTTPS ou a WebUI local,
e o firmware confere o nome do projeto e o chip antes de gravar; o cabo USB sempre recupera. O **event
bus** (melhoria interna) entra junto com a Fase 3. **Bateria:** validar quando for instalada. **Metas de
saída:** em segundo plano; o desempenho atual está ótimo para o dono, voltam se houver reclamação (os
medidores da v0.10.0 ficam no Dial).
**Fase 1: fechada** com essas pendências registradas.
**Bateria (gestão completa, junto com a Fase 1; hoje o Dial está sem bateria):** curva tensão → %
calibrada para LiPo (com filtro e compensação da queda sob carga), estado carregando / cheia / na
bateria / sem bateria detectada, ícone dinâmico na barra de status (nível em degraus, raio animado
ao carregar), estimativa de tempo restante, aviso em 20 % e 10 %, e ações automáticas na bateria fraca
(tela a 40 MHz já existe; brilho reduzido e, abaixo de 5 %, desligamento seguro). Página Energia em
Ajustes com histórico curto. Validar em bancada quando a bateria for instalada.
**v0.11.0 (software pronto, validar com a bateria):** `power.c`, um só amostrador por segundo para
todos (launcher, relógio, velocidade da tela, Ajustes, WebUI). Na bateria: tensão filtrada, compensada
pela queda sob o backlight (`SAG_MV_PER_PCT`, a calibrar), curva LiPo de 11 pontos, % que só desce (sobe
com +3 %), tempo restante pela inclinação dos últimos 30 min. 20 %: aviso, brilho limitado a 50 %, tela
a 40 MHz, sem relógio sempre ligado (volta em 30 %). 10 %: aviso. 5 % por 30 s: desligamento seguro
(deep sleep; acorda a cada 5 min e só volta com USB). No USB o raio da barra pisca: o hardware não
diz se está carregando ou cheia (o trilho esconde a bateria e não há pino de estado conhecido do
carregador). Limite: o DialCore consome ~50 mA sempre (sem enable), mesmo com o S3 dormindo.

- BSP `dial_bsp` com os resultados da Fase 0 (sem detecção quando já se sabe a resposta).
- LVGL 9.x fixado, com flush pelas faixas de DMA, tema redondo e fontes pré-renderizadas.
- Launcher (knob = carrossel circular, toque = abrir), modelo de app/instância, event bus e
  gerenciador de recursos.
- Settings + credenciais no NVS (sem cifra, por decisão), bootstrap pelo SD com apagamento.
- `factory` = recovery enxuto; a diag vira app.
- OTA do DialCore via DialLink (nível 3) com confirmação.
- ~~Imagens assinadas~~ (fora, por decisão; HTTPS + conferência do nome do projeto).
- **Saída:** boot < 1,5 s, knob → pixel < 25 ms p95, OTA dos níveis 2 e 3 testados.

## Fase 2: Home Assistant (HA Araruama + HA São Paulo)

**v0.5.0 (primeira entrega):** motor HA (`ha.c`): uma conexão WebSocket por casa, sempre aberta,
reconexão a cada 5 s, `subscribe_entities` só das entidades escolhidas, cache aplicado pelos diffs
(`a`/`c`/`r`), chamadas de serviço por fila (a UI nunca espera a rede). Contas no NVS `ha`,
configuradas no cartão Home Assistant de dialos.local; o token nunca volta para a página, nem vai para o
SD ou para a release. Entidades: lista na página ou, sem lista, as que têm o rótulo **dial** no HA
(`label_entities('dial')`, editável pelo próprio HA no iPad). Apps Casa Araruama / Casa São Paulo:
knob move o foco, toque liga/desliga ou executa, toque longo abre o anel (brilho, posição, velocidade,
temperatura, volume; enviado 400 ms depois de parar o knob). Alarme, fechaduras e portões/garagem
aparecem mas só operam com o fluxo de confirmação + PIN (próxima entrega). Padrão da tela passou a Auto.
**v0.7.0:** ações seguras. Alarme, fechaduras e portões/garagem abrem uma folha de ações: armar,
trancar e fechar são um toque deliberado ali; desarmar, destrancar e abrir pedem o **PIN do Dial**
(4–6 dígitos, digitado com o knob: gira escolhe, toque confirma, voltar apaga). Se a entidade tem
`code_format`, o PIN vai como `code` e todas as ações dela pedem PIN. PIN definido em dialos.local
(o atual é exigido para trocar), guardado como SHA-256(sal‖PIN) no NVS `sec`; 3 erros seguidos =
bloqueio de 5 min, e a contagem sobrevive a reinício. (A proteção real do PIN contra cópia da flash
fica para o NVS cifrado, adiado junto com o eFuse.)

**v0.8.0:** runtime declarativo v0 (`04` §1b). Apps em JSON (`apps/<id>/app.json`) aparecem no launcher
depois das Casas, sem recompilar: lista com status, toggles, botões, navegação entre telas e anel no
knob. Vêm da release (validados e com sha256 pelo CI) ou são enviados em dialos.local (privados).
Ficam na partição `sysfs` (LittleFS). Falta: assinatura dos pacotes e medir as metas de saída.

**v0.9.0:** Wi-Fi para lugares novos. O Dial guarda até 8 redes (só depois de conectar: senha errada
não fica salva) e entra na mais forte que conhecer. Sem nenhuma conhecida por perto, abre sozinho a
rede de configuração e mostra um **QR code**: a câmera do iPhone entra nela e o iOS abre a página da
rede (portal cativo: DNS e redirecionamento para `/wifi`). Escolheu a rede → ✓ no Dial e a rede de
configuração fecha. Também em Ajustes → Outra rede Wi-Fi. Dica na página: salvar o Acesso Pessoal do
iPhone (com Maximizar Compatibilidade, o Dial é só 2,4 GHz) para ter rede em qualquer lugar.

**v0.10.0:** medidas de saída no próprio Dial (`metrics.c`), em Ajustes e no cartão **Medidas** de
dialos.local: boot até a primeira tela (desde ligar na tomada; depois de OTA/reinício, desde o app),
knob → tela p50/p95, **HA → tela** p50/p95 (da chegada do evento no WebSocket ao fim do flush que o
mostra, com Casa ou um pacote aberto) e a RAM livre a cada 5 min por 24 h, com a inclinação em KB/h
(mínimos quadrados, depois de 30 min de aquecimento). Verde/vermelho contra as metas.

**Fase 2: fechada (dez/2026).** Assinatura de pacotes dispensada pelo dono (mesma decisão da Fase 1);
metas de saída em segundo plano, com os medidores no Dial, revistas só se houver queixa de desempenho.

- Engine HA: WebSocket por servidor, `subscribe_entities` filtrado, reconexão com backoff, cache de estado.
- Runtime declarativo v0 (`04`) + JSON Schema + validação no CI (assinatura dispensada).
- Ações seguras com PIN no knob.
- **Saída:** duas instâncias simultâneas, evento → pixel < 100 ms, 24 h sem vazamento de heap.

## Fase 2b: Casa 2, navegação por anel (em andamento)

Conceito aprovado em dez/2026 a partir de uma POC interativa; spec completa em
[10 Casa 2](10-casa-anel.md). O app Casa deixa de ser uma lista única e vira **anéis**: Início com
fatias por categoria (Luzes, Clima, Câmeras, Energia, Segurança, Mídia, Utilidades) e submenus em
barrinhas como o Interferência do ZProbe (cômodos por andar, aparelhos, câmeras), editores em anel
(intensidade, temperatura, volume) e PIN em anel. Mesmo gesto em toda tela: knob = foco, toque = ação,
segurar = aprofundar, toque no segmento = direto.

Ordem de entrega:
1. ✅ (v0.20.0) Motor: áreas/andares por entidade, categorias por domínio, cache em PSRAM (64 do painel + 24 de pacotes + 48 sob demanda) e
   assinatura sob demanda das luzes de um cômodo.
2. ✅ (v0.20.0) Componente de anel (fatias e barrinhas) + pilha de telas; Início, Luzes (cômodo → luz → intensidade).
3. ✅ (v0.20.0) Clima (lista + editor), Segurança (alarme, portões sem PIN, PIN em anel só no
   desarme), Mídia, Utilidades. Cenas retirada (vão para Utilidades se tiverem o rótulo).
4. ✅ (v0.20.0) Energia: Agora, Bateria, Hoje, Fases, Cargas, lidos do painel de energia do HA (nada a
   configurar no Dial).
5. ✅ (v0.20.0) Câmeras: anel por grupo, snapshot pelo `camera_proxy` (reduzido pelo HA), JPEG em PSRAM,
   tela cheia a ~2 qps. **v0.32.0:** cada câmera usa o seu canal leve (UniFi low/medium, Reolink fluent)
   em MJPEG contínuo (`camera_proxy_stream`, até 2 qps); as que só têm o canal alto seguem por foto
   reduzida. Próximo: segurar no interfone = abrir o portão.
- **Saída:** qualquer luz em ≤ 3 gestos, knob → pixel < 25 ms p95 com 24 itens, snapshot < 1 s,
  24 h sem vazamento de heap. Decisões em aberto listadas em `10` §5.

## Fase 3: ZProbe (o ZigProbe do Cardputer, versão Dial)

**v0.12.0 (falta testar no hardware):** relay ESP-NOW + monitor Wi-Fi no DialCore, núcleo `zprobe`
com testes de host, app ZProbe com Ao vivo, Medir ponto, Fase e Link (ver `06`). Próximos: Interferência,
Router, SCAN automático do canal, BLE no survey e o barramento de eventos.
**v0.13.0:** **Interferência**: o C6 mede a energia nos canais 11 a 26 (SURVEY) e o Dial varre o Wi-Fi
(passivo) por canal; os 16 canais ficam ao redor do círculo (barra maior = mais energia, cor pelo pior
caso), knob escolhe o canal, toque mede de novo, mostra o canal mais limpo. Grava `survey.csv` igual ao
Cardputer. **Rede Zigbee**: sem `channel=` no `config.txt`, o Dial faz o SCAN (beacon request em 11–26)
na primeira conexão e segue o canal da rede com o PAN do arquivo; o ESP-NOW migra junto. Tocar em
Rede Zigbee procura de novo.
**Router: fora do roadmap (dez/2026)**, ver o fim deste documento.
v0.13.2 testada no aparelho pelo dono: OTA em um processo só, Interferência e SCAN funcionando.
**v0.14.0 (falta testar no hardware):** **BLE passivo** no DialCore (NimBLE só observador: escuta, não
transmite nada), 3 s depois do survey da Interferência e depois de cada ponto, nunca durante os 30 s da
medição. Conta aparelhos e os perto (≥ -70 dBm); aparece na Interferência nos canais 11, 15 e 26 (onde
ficam os canais de anúncio 37/38/39). Grava em `ble.csv` à parte, para o `walk_summary.csv` continuar
igual ao do Cardputer. **Barramento de eventos** no DialOS (`02`). Falta a validação em campo
(Cardputer × Dial ±5, perda ESP-NOW < 5%), em Araruama.

- No repositório zigbee-probe: extrair o núcleo portátil `core/` (parser `*XX`, `ZF2`, modelo, notas, CSV)
  do app do Cardputer, sem mudar o comportamento dele. Opcional: o `c6-probe` também aceita comandos pelo USB.
- DialCore: relay ESP-NOW genérico + monitor Wi-Fi do canal sobreposto (serviço `ESPNOW`).
- App ZProbe no DialOS: Ao vivo, Medir ponto, Interferência (espectro ao redor do círculo),
  Fase; notas pela WebUI. Transportes ESP-NOW (DialCore → S3 como fallback) e USB.
- Gravação/atualização do C6 pelo Dial via USB (nível 4).
- **Survey multi-rádio (antigo Dual Survey) dentro do ZProbe:** em cada "Medir ponto" o Dial grava
  juntos Zigbee (C6), Wi-Fi (S3 + monitor do canal no DialCore) e BLE (scan no DialCore), no mesmo CSV,
  com mapa por cômodo. Não precisa do Cardputer; ele continua servindo para comparar as notas.
- **Saída:** o mesmo ponto medido no Cardputer e no Dial dá a mesma nota (±5), teste A/B do ESP-NOW com
  perda total < 5%, e os CSVs abrem nas mesmas ferramentas.

## Fase 4: Gestão de energia

- Gestão de energia: tela apagada, light sleep, wake pelo knob/toque.

**v0.15.0 (software pronto, validar com a bateria):** com a tela escura (apagada ou no relógio) e nada
precisando de velocidade (atualização, ZProbe aberto, configuração do Wi-Fi), o Dial economiza
(`energy.c`): CPU do S3 cai de 240 para 80 MHz, Wi-Fi em economia máxima (o HA continua conectado),
toque lido a 20 Hz em vez de 100 Hz, painel dormindo (só com a tela apagada, depois do fade) e o
**DialCore em baixo consumo** (`DL_SYS_POWER`): 80 MHz, BLE desligado e light sleep entre os heartbeats,
acordado pela linha RX (o S3 manda dois pulsos de delimitadores antes de cada quadro). Qualquer pedido de
rádio, áudio ou OTA volta o DialCore ao normal sozinho. O S3 não entra em light sleep: o toque não tem
linha de interrupção utilizável (é lido por polling) e o knob é lido por bordas, perdidas no light sleep.
Ajustes → **Economia**: "na bateria" (padrão), "sempre" (para testar no USB) ou "nunca". Falta medir o
consumo com a bateria instalada.
- **Cobrir com a mão para apagar (v0.28.0, a validar no aparelho).** O toque (CST816D) informa um ponto só e
  não tem sinal de palma, então o Dial aprende a assinatura: Ajustes → Tela → Aprender mão grava os
  registradores crus (0x00–0x0F) com a tela parada, com a palma e com um dedo, e procura um registrador cujo
  valor sob a palma nunca aparece nos outros casos (coordenadas não contam). Se achar, palma por 0,5 s apaga e
  trava (relógio ou tela apagada, como no tempo de descanso), com háptico, e a palma não chega ao app. Se o
  toque não diferenciar a palma, o Dial avisa "Não reconheci a mão" e a função fica desligada. As faixas
  medidas ficam em `GET /api/palm` para ajuste. Plano B, se não houver assinatura: toque parado no centro.
- Sem sons de interface: o Dial **não tem alto-falante**, só a saída de 3,5 mm. O feedback da UI é o háptico.

## Fase 5: Utilitários, desk companion, áudio e conversa (fechada)

**Fase 5: fechada (dez/2026).** Ficou o que já está feito: Lanterna, Timer e Mesa (HID por BLE, tocando
agora e avisos). O áudio, a conversa com o Claude e o modo USB ficam fora por ora, com os registros
abaixo caso voltem. Daqui em diante o foco é melhorar o que já existe, com base nos testes do dono.

- **Lanterna (v0.18.0):** tela inteira branca ou vermelha (vermelho preserva a visão noturna). O knob
  muda o brilho, e o nível aparece em barras no anel. O toque alterna a cor. A tela não apaga enquanto
  o app está aberto, e ao sair o brilho volta ao normal.
- **Timer (v0.18.0):** o tempo restante aparece no anel (30 barras) e mm:ss no centro. Parado, o knob
  muda os minutos (1 a 99; girando rápido, de 5 em 5). O botão inicia ou pausa, e o ↺ volta ao tempo
  ajustado. Continua contando com o app fechado. No fim, a tela acende e o Dial vibra a cada segundo
  até um toque ou giro (ou por 30 s).
- **(fora por ora) Áudio pela saída de 3,5 mm** (DAC no DialCore, cues gravados na partição `cues`): só para usos em
  que faz sentido ter fone ou caixa plugados. Ideias: alarme do timer no que estiver plugado, gerador de
  tom para testar fone/caixa/cabo, e alertas do HA (campainha, alarme) tocados no Dial.
- **(fora por ora) Conversa com o Claude:** tela de chat com respostas curtas. Caminho preferido: passar pelo agente de
  conversa do Home Assistant (sem chave de API no Dial); alternativa: API direta, com a chave guardada
  como os tokens do HA (fora dos pacotes). Entrada por texto pela WebUI/iPad e respostas prontas no
  knob; voz só se o hardware tiver microfone utilizável (a confirmar).

- **Desk companion (iPad primeiro, iPhone depois):** o Dial na mesa ao lado do iPad, como periférico e
  tela auxiliar. Ordem sugerida, do mais barato ao mais caro:
  1. **Controle BLE (HID sobre GATT, no DialCore):** knob como **roda de scroll** (com o háptico
     marcando os passos; modo liso e modo dentado), teclas de **mídia** (volume, play/pausa, próxima
     faixa) e **atalhos de teclado** (⌘Tab, ⌘Z/⇧⌘Z, setas para slides). O iPadOS aceita mouse/teclado
     BLE de fábrica; no iPhone o scroll precisa do AssistiveTouch, as teclas de mídia funcionam sempre.
     Roda no DialCore, que já tem o NimBLE, para não tirar RAM interna do S3. Pareamento com senha
     mostrada na tela do Dial; até 2 aparelhos pareados (iPad e iPhone), troca no knob.
  2. **Tocando agora e notificações (AMS e ANCS da Apple, por BLE):** sem app nenhum no iPad/iPhone. O
     AMS dá título, artista e progresso da música e aceita comandos (play, volume, pular); o ANCS
     manda as notificações (mensagem, ligação, lembrete) para o Dial mostrar, com aceitar/recusar ou
     limpar no toque. Filtro por app para não virar ruído.
  3. **(fora por ora) USB (modo alternativo):** o S3 como teclado/mouse USB (TinyUSB) ligado no USB-C do iPad, que
     também alimenta o Dial. Conflita com o C6 no USB (H9): é um modo em Ajustes, um ou outro.
  **v0.16.0 (item 1, falta testar com o iPad):** app **Mesa** no launcher. O DialCore anuncia "Dial"
  como mouse + teclado + teclas de mídia (HID sobre GATT, pareamento "just works" com vínculo guardado,
  o iPad reconecta sozinho). Modos, trocados tocando no nome: Rolar (knob = roda), Volume (toque =
  play/pausa), Faixas, Slides (← →), Apps (⌘Tab com o ⌘ segurado; solta ao tocar ou depois de 0,9 s) e
  Desfazer (⌘Z / ⇧⌘Z). Knob dentado (vibra a cada passo) ou liso; esquecer pareamentos. O Bluetooth fica
  ligado até ser desligado no app (sobrevive a reinícios do DialCore). Com ele ligado, o DialCore não
  entra em baixo consumo (o controlador BLE não deixa).
  **v0.17.0:** navegação nova em anel (ver `02`, "Menus em anel"). O Mesa tem os modos como barras na
  borda; tocar abre o modo em tela cheia. Volume e Faixas viraram um modo só, **Mídia**: knob = volume,
  centro = play/pausa, laterais = faixa. Os ajustes (Bluetooth, knob, esquecer com dois toques) ficam
  na engrenagem. O ZProbe foi refeito no mesmo padrão: menu em anel, Ao vivo com um aparelho por
  barra e Medir ponto com um ponto por barra, colorido pelo score.
  **v0.19.0 (item 2, falta testar com o iPad/iPhone):** com o Bluetooth do Mesa pareado, o DialCore
  lê no iPad/iPhone o AMS e o ANCS (cliente GATT na mesma conexão do HID, sem app). O modo **Mídia**
  mostra a música e o artista, e o botão fica em play ou pausa conforme o que está tocando. O modo
  novo **Avisos** põe as notificações no anel, uma por barra, colorida pela categoria; o centro mostra
  app, título e texto, com ✓ (aceitar ou abrir) e ✕ (recusar ou limpar). Avisos novos aparecem como
  toast em qualquer tela, e uma ligação acende a tela. O filtro fica em ajustes > Avisos: todos, só
  mensagens e ligações, ou desligados. Na primeira vez, o iOS pergunta se o "Dial" pode ver
  as notificações.
  **v0.32.0:** os avisos vêm **desligados** (decisão do dono, dez/2026). Ligados em Mesa > ajustes > Avisos,
  o DialCore assina o ANCS; desligados, ele não assina (e cancela a assinatura na conexão aberta), e só a
  mídia (AMS) continua.
- Restrição: uma conexão BLE de cada vez como periférico HID, e o BLE convive com o ESP-NOW do ZProbe
  no mesmo rádio do DialCore; durante uma medição do ZProbe o modo companion pausa.

## Fora do roadmap por ora (dez/2026)

- **Multiboot** (slot `guest`, firmwares convidados): retirado por decisão do dono. A partição continua
  na tabela; o desenho está em `05` §6, se voltar.
- **ZProbe Router:** retirado junto. Dependia do C6 no USB do Dial (H9).

## Dependências

```
Fase 0 ──► Fase 1 ──► Fase 2 ──► Fase 2b (Casa 2)
              │  └──► Fase 3 (precisa da UART S3↔DialCore e/ou do USB Host validados na Fase 0)
              └─────► Fase 4 (precisa da UART validada na Fase 0)
Fase 1 ──────────────► Fase 5 (áudio precisa do DAC validado na Fase 0; conversa via HA precisa da Fase 2)
Fase 1 ──────────────► Fase 6 (precisa de recovery; sem Secure Boot, convidados não precisam de assinatura)
```
