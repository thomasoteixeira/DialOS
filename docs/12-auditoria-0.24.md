# 12 — Reauditoria v0.24.0: status

Itens D01–D25 da reauditoria de 20/12/2026 (HEAD `8bf2aa1`). Status pela evidência: **corrigido no
código** (falta teste físico quando depende de hardware), **parcial**, **aberto** ou **não faremos**.

## Plano aprovado

| Versão | Itens |
|---|---|
| v0.24.1 | D19, D23, D24, D21, D01 (token), D13, D14, D16 (inércia), D17 (toast, silenciar), D06 |
| v0.25 | D05, D04, D03, D22, D09 (Casa confiável), D01 (mesmo site) |
| v0.25.2 | revisão do design system (Ajustes primeiro), D01 (confirmação no Dial) |
| v0.26 | D20 (contrato de energia S3 ↔ DialCore) |
| depois | D10–D12, D08, D15/D25, D07, D18 |

Decisões do Thomas: WebUI protegido contra outros sites + confirmação no Dial para OTA e configuração (sem
senha); comandos críticos feitos sem conexão são descartados, luzes esperam até 3 s; Casa com a tela
apagada solta o HA depois de 1 min; não hibernar com Timer ativo. Não faremos a matriz de 100–1.000 ciclos:
cada versão traz um checklist curto de teste físico.

## v0.24.1

- **D19** corrigido: Timer ativo, pausado ou tocando impede a hibernação (`tmr_active`). Pausa guarda o
  restante em µs.
- **D23** corrigido: fonte (USB/bateria) decidida pela leitura no boot, então ligar no USB abre a janela de
  aprendizado da carga cheia; corte por bateria vazia após 30 s reais; o log usa o relógio RTC (monotônico,
  atravessa o deep sleep, não pula com o SNTP); "sono" no log é light sleep de fato; gráfico do WebUI em
  eixo de tempo real com lacunas; mA marcado como estimado.
- **D24** corrigido: todo toque e giro na Mesa renova o uso do Bluetooth.
- **D21** corrigido: INT do toque baixo ao armar não desliga mais o toque até o reboot; o S3 tenta
  rearmar a cada 1 s e, enquanto isso, lê o toque pelo I2C.
- **D01** parcial: trocar o endereço (esquema/host/porta) do HA exige colar o token de novo; o token antigo
  nunca vai para outro servidor. Proteção do WebUI fica para a v0.25.
- **D13** corrigido: reinício com versão esperada desconhecida aparece como "versão não confirmada".
- **D14** corrigido: o app é validado, gravado (rename atômico do LittleFS) e só então ativado; sem
  armazenamento a instalação falha com mensagem.
- **D16** parcial: inércia do knob zerada ao abrir/fechar app, entrar/sair de nível na Casa e trocar de tela
  na Mesa.
- **D17** parcial: aviso com timer único reiniciável; o toque que silencia o Timer não chega à tela de baixo.
- **D06** corrigido: pedido de câmera com geração; quadro ou erro atrasado de outra câmera/casa é descartado;
  imagem de outra câmera sai da tela na troca; "parada há N s" quando não está ao vivo.

**Teste físico (checklist):** Timer de 20 min com "Hibernar 15 min" na bateria; ligar no USB, carregar 3 h e
tirar (o % deve começar perto de 100); Mesa só com toques por 12 min na bateria; trocar de câmera rápido.

## v0.25.0: Casa confiável

- **D05** corrigido no código: o HA só conta como sincronizado depois do primeiro evento completo do
  `subscribe_entities` da sessão (`ha_synced`). Até lá a Casa mostra "sincronizando…" (ou "sem conexão:
  estado antigo") em todas as telas e recusa ações que dependem do estado. Alarme `unknown`/`unavailable`
  não abre opções: nunca é tratado como armado ou desarmado.
- **D04** corrigido no código: cada chamada enviada é seguida pelo id até a resposta do HA; erro do HA ou
  6 s sem resposta viram aviso; queda da conexão com chamada pendente avisa "confira se foi feito".
  Sem sincronia, domínios críticos (alarme, fechadura, cover, sirene, válvula) são recusados na hora;
  luzes esperam até 3 s e depois são descartadas com aviso. Slider: só o último valor espera.
- **D03** corrigido no código: o item selecionado é guardado pela identidade (entidade, área...), não pela
  posição; um toque ou toque longo cujo item mudou durante o gesto é cancelado ("A lista mudou"). Ação de
  segurança presa à sessão do HA (`ha_epoch`) e ao estado em que foi preparada: mudou, nada é feito. Opções do
  alarme fecham se o estado mudar. "Banheiro X" só junta com "X" do mesmo andar.
- **D09** corrigido no código: cômodo e "apagar tudo" mandam a lista das luzes individuais (o template de
  cômodos já excluía grupos), nunca a área nem `all`; muitas luzes viram algumas chamadas. Se o HA listar
  luzes demais para um cômodo, só esse cômodo usa a área.
- **D22** parcial: Casa com a tela escura para a câmera na hora e solta o HA após 1 min; volta ao acender.
  `energy_hold` impede a hibernação durante instalação e sincronização de apps.
- **D01** parcial: todo POST do WebUI exige o cabeçalho `X-Dial` e Origin igual ao Host; outro site não
  consegue mandar comandos pelo navegador. Confirmação no Dial para OTA e configuração: na v0.25.x.

**Teste físico (checklist):** abrir a Casa e tocar numa luz no primeiro segundo (deve acender após
sincronizar, ou avisar); apagar um cômodo com grupo de luzes (cada luz uma vez); com o alarme aberto, mudar o
estado pelo HA (as opções fecham); tela apagada com a Casa aberta por 2 min e acender (reconecta).

## v0.25.1: ZProbe com uma sonda só (par da zigbee-probe v0.9.6)

- O ZProbe fica com a sonda (MAC) que ouviu primeiro: linhas, `A` e `Y` de outra sonda são ignorados.
  Outra sonda só entra se a nossa ficar 20 s calada.
- Sonda 0.9.6+ obedece a um controlador por vez (Cardputer ou Dial). Se o outro for o dono, o comando
  volta `Y` e o Dial avisa "sonda ocupada por outro controlador". O dono perde a vez com 12 s sem KA.
- Sonda antiga (< 0.9.6) continua funcionando como antes.

## v0.25.2: Ajustes em anel e confirmação no Dial

- **Design system:** Ajustes deixou a lista longa e segue o padrão de anel dos outros apps
  (`ui_ring_menu`): 5 grupos (Tela, Relógio, Knob, Energia, Sistema), cada um abre um anel com os itens; o
  centro mostra o valor do item em foco. Tocar troca a opção ou abre o editor de anel (números). As 15 linhas
  de status ficaram em Sistema → Diagnóstico (só leitura, o knob rola). Reiniciar pede dois toques. Ícones
  novos na fonte de 56 px (sol, relógio, bateria, chip, lua, folha, cama, escudo...).
- **D01** corrigido no código: toda mudança pelo WebUI (POST) precisa de uma sessão aprovada no Dial. O
  navegador pede, o Dial acorda e pergunta "Permitir acesso?" com o IP do navegador; ✓ libera 30 min (renovados
  a cada uso), ✕ ou 60 s sem resposta negam. O token fica só na RAM (reinício pede de novo). Exceção: a rede de
  configuração do Wi-Fi (modo AP), em que a pessoa está diante do QR code do Dial. Leitura (GET) continua livre.

**Teste físico (checklist):** abrir Ajustes e percorrer os 5 grupos; mudar brilho e "Apagar"; Diagnóstico e
voltar; no WebUI salvar algo (o Dial pergunta; ✓; salva) e um OTA logo depois (não pergunta de novo).

## v0.26.0: contrato de energia S3 ↔ DialCore (D20)

- **D20** corrigido: o DialCore responde ao `DL_SYS_POWER` com o que aplicou (`"pw2 L<0|1> S<0|1>"`) e o S3
  guarda só esse estado. Ocupado (rádio, HID, OTA): recusa o modo econômico **sem efeitos colaterais** (fica
  normal, batimento conforme o S3); o S3 tenta de novo em 30 s, não mais em 10 min.
- Sem resposta ou DialCore perdido: o S3 assume o pior (manda os pulsos de despertar, inofensivos) até o DialCore
  confirmar o estado de novo.
- `wr()` segura o bloqueio de sono **antes** dos pulsos: o S3 não dorme entre o pulso e o quadro.
- Capacidade explícita: a resposta `pw2` (e o cap `DL_SVC_SYS` v2) vale mais que comparar a versão.
- DialCore novo com DialOS antigo (< 0.24, pedido de 1 byte): o DialCore mantém o batimento rápido.

**Teste físico (checklist):** atualizar DialOS e DialCore; tela apagada 2 min e acordar pelo knob e pelo toque;
com o Mesa (HID) ligado, apagar a tela (o DialCore fica normal, sem erro) e desligar o Mesa (em até 30 s volta
ao econômico, ver Diagnóstico/log); tocar um timer com a tela apagada (som sai).

## v0.27.0: avisos e mídia do iPhone (D10–D12)

- **D10** (DialCore, ANCS): cada resposta precisa ter o UID da notificação perguntada (resposta atrasada de outra
  é descartada); os três atributos (app, título, texto) são conferidos um a um, com limites; um temporizador
  próprio desiste de resposta perdida em 3 s e tenta de novo (máx. 2), sem esperar outro aviso chegar;
  notificação removida durante a pergunta não volta; modificada antes da pergunta não duplica na fila.
- **D11** (DialOS): Aceitar/Recusar só some com o aviso quando o iPhone o remove; sem confirmação em 6 s ele
  volta e aparece "O iPhone não confirmou: tente de novo". Sem conexão: "Sem conexão com o iPhone" e nada some.
  Avisos "desligados" não guardam texto nenhum (e apagam os que havia).
- **D12** (DialCore, AMS): mídia só fica "ok" se todas as etapas deram certo; texto cortado pelo iOS ganha "…";
  números (estado, volume, tempo) validados; leitura de até 512 bytes por pacote.

**Teste físico (checklist):** Mesa → Avisos com o iPhone: mandar 3 mensagens seguidas (as 3 aparecem certas);
apagar uma no iPhone enquanto chega (some do Dial); Recusar uma chamada/limpar uma mensagem (some e não volta);
tocar música com título longo (aparece com "…").

## v0.28.0: cobrir com a mão (roadmap)

- Ajustes → Tela → **Aprender mão**: 1,5 s sem tocar, palma cobrindo a tela até vibrar, depois um dedo
  arrastando. O Dial procura um registrador do toque que só muda com a palma. Achou: "Pronto" e a função liga.
  Não achou: "Não reconheci a mão" (o toque não diferencia), e nada muda.
- **Cobrir c/ mão** liga/desliga. Palma por 0,5 s com a tela acesa: apaga e trava (relógio ou tela apagada), com
  háptico; o toque da palma não chega ao app, nem ao soltar. Não age durante OTA nem com o Timer tocando.
- O toque passou a ler 16 registradores por amostra (eram 7). `GET /api/palm` mostra a assinatura e as faixas.

**Teste físico (checklist):** toque normal continua igual (apps, anel, desbloqueio); Aprender mão e dizer o
resultado (se falhar, mandar o JSON de `/api/palm`); com a Casa aberta, cobrir a tela (apaga, nenhuma luz muda);
desbloquear depois normalmente.

## v0.29.0: energia do HA honesta (D08)

- Todas as fontes de cada tipo (várias redes, inversores ou baterias) são somadas; antes só a primeira contava.
- Potência no formato novo do HA (`power_config`): sensor normal, invertido ou par entrada/saída.
- Unidade lida de cada sensor (W, kW, MW); unidade desconhecida ou estado `unknown` vira "sem leitura", nunca 0.
- "Casa agora" só aparece com todas as fontes conhecidas; faltando uma, mostra "—" e "falta uma medição". Soma
  negativa (sensores fora de compasso além de 50 W) vira "dados parciais", não 0.
- Fases mantêm a letra: fase sem leitura aparece "A —" e o total fica "—".
- Totais de hoje: cada estatística que falha vira desconhecida (não fica o número velho); casa de hoje só com
  todas; aviso "parcial". Na virada do dia os totais zeram e são pedidos de novo na hora.
- Conferido o template no HA de Araruama (rede Shelly, solar e bateria GoodWe).

**Teste físico (checklist):** Casa → Energia em Araruama: "agora" bate com o painel de energia do HA; "hoje"
bate com o HA; desligar um sensor (ou esperar ficar indisponível) mostra "—", não 0.

## 0.29.1 — par da zigbee-probe v0.9.9 (qualidade da captura)
- `zp_line`: H contado por `up_s` distinto (sonda antiga: por linha); segundo com a sonda em outro canal não soma quadros/airtime nem conta como link ("C6 fora do canal" vem antes de "link x/30").
- Na medição, D/C/B/R/O de outro canal são ignorados; canal fora de 11–26 ou RSSI fora de −128..0 = linha descartada.
- ED só vale no canal medido com ≥ 20 amostras.
- Sem monitor Wi-Fi: `quality_why` ganha "sem Wi-Fi" (qualidade não muda).
- Checksum obrigatório depois da 1ª linha com `*XX` (zera ao trocar de sonda).
- Testes de host novos em `tests/zprobe`.

## v0.30.0: ZProbe com canal confirmado, câmeras com limites e telemetria (D15/D25, D07, D18)

- **D15/D25 (ZProbe):** o canal só conta como certo quando o próprio C6 diz, no batimento, que está nele; a
  tela Link mostra "C6 em outro canal" ou "canal não confirmado" e não fica "pronto para medir". Batimento sem
  canal durante a medição conta como não confirmado (captura inválida). Sem contagem de ESP-NOW a perda aparece
  "—" e a captura fica "parcial: ESP-NOW sem amostra" (não é 0%). Junto com a v0.29.1 da outra sessão
  (segundos distintos, linhas de outro canal descartadas).
- **D07 (câmeras):** imagem de origem até 8192 px por lado; o quadro fica no máximo da largura pedida e 2× de
  altura; só decodifica com folga de 512 kB de PSRAM ("pouca memória: imagem pulada"); confere o tamanho
  decodificado; JPEG precisa começar e terminar certo (imagem cortada é recusada); a imagem inteira tem 10 s.
  Ritmo adaptativo: espera o mesmo tempo que a câmera levou (entre ~8 e 1 quadro/s; 1/s com PSRAM curta). O
  cache de imagens do LVGL está desligado (`LV_CACHE_DEF_SIZE=0`), então não há quadro velho em cache.
- **D18 (telemetria):** `GET /api/metrics` ganhou, por casa: estado, conexões, quedas, mensagens, comandos
  enviados/erro/perdidos, tempo de resposta médio e máximo, tempo online e pilha livre da tarefa; câmeras:
  quadros, erros, pulos por memória, tempo médio/máximo e pilha; PSRAM livre/mínimo/maior bloco.

**Teste físico (checklist):** ZProbe → Link com o C6 no canal certo ("pronto") e trocando o canal no C6
("C6 em outro canal"); câmera ao vivo por 10 min (sem travar, sem "pouca memória"); abrir `/api/metrics` e
me mandar o JSON depois de um dia de uso.

## 0.30.1 — par da zigbee-probe v0.9.10 (núcleo comum + CSV esquema 2)
- `components/zprobe` agora é **cópia byte a byte** de `zigbee-probe/core` (commit em `components/zprobe/UPSTREAM`); o CI baixa esse commit e compara (`.h`, `.c`, `CMakeLists.txt` e o teste). Regra de análise muda **lá**, nunca aqui.
- Qualidade sabe o transporte: o Dial chama `zp_walk_link(z, ZP_LINK_ESPNOW, rx, lost)`.
- CSV esquema 2: `transport=enow` (antes `dial`), `host=dial-xxxxxx`, `capture_id` aleatório, sonda (fim do MAC), versões, canal/PAN, `wifi_src=dialcore` só quando o monitor do DialCore alimentou o ponto. Migração de cabeçalho aceita qualquer número de colunas novas.
## 0.31.0: correções do teste de campo

- **Energia não aparecia:** o HA responde `energy/get_prefs` com `energy_sources` (lista com `type`), e o Dial procurava `solar_sources`/`grid_sources`. Agora lê os dois formatos. `/api/metrics` mostra `houses[].energy` (ok, fontes, idade).
- **Bluetooth caía:** na bateria, o S3 desligava o Bluetooth 10 min após o último uso da Mesa, mesmo com o celular conectado. Agora um celular conectado mantém o Bluetooth ligado; o desligamento só vale sem conexão. No DialCore, o timeout do ANCS deixou de ser um callout do NimBLE: é um esp_timer que posta um evento na fila do host.
- **Textos:** "iPad" virou "celular".
- **Câmeras:** com o HA ainda reconectando, a tela mostra "conectando ao HA…" e tenta de novo em 300 ms, em vez de "sem acesso" e 2 s de espera. O ritmo voltou a ser de até ~8 quadros/s (1/s só com PSRAM curta). Deixou de exigir o EOI no fim do JPEG (há câmeras que completam o arquivo depois do EOI).
- **Cobrir com a mão:** o aprendizado ganhou dois sinais: o movimento entre amostras (a palma treme) e a distância do centro. É preciso refazer "Aprender mão".

Checklist:
1. Abrir Casa em Araruama: aparece Energia.
2. Mesa com o celular conectado: deixar a Mesa fechada por mais de 15 min na bateria; um aviso do iPhone ainda chega.
3. Câmera logo após acordar a tela: "conectando ao HA…" e depois a imagem.
4. Ajustes > Tela > Aprender mão, depois cobrir a tela.

## 0.31.1: câmeras sem esperar o WebSocket

- A imagem da câmera vem por HTTP com o token. Ela deixou de esperar a sessão WebSocket do HA ficar "online" (logo após acordar, essa espera era a maior parte da demora). Só não busca sem Wi-Fi, com a casa fora de uso ou com o token recusado.
- A lista de câmeras prefere o canal de baixa (ou média) resolução do UniFi Protect quando essa entidade está ativada no HA.
- `/api/metrics` informa `version`.

## 0.31.2: DialCore dorme com o Bluetooth ligado

- O HID (celular conectado ou aguardando) deixou de manter o DialCore em 240 MHz sem dormir. Em baixo consumo ele fica em light sleep a 80 MHz e mantém o enlace BLE (modem sleep com o cristal principal como clock). Uma tecla ou um tom do S3 o acorda por 10 s.
- O S3 pede baixo consumo sempre que nada usa o rádio do Core. Um DialCore antigo recusa com -16 e fica normal, como antes.
- A verificar no aparelho: o iPhone continua conectado com a tela apagada e os avisos chegam.

## 0.32.0: câmeras ao vivo, avisos desligados

- **Câmeras:** a lista escolhe, por câmera (mesmo grupo e nome), o canal mais leve: UniFi low, Reolink fluent e depois medium. Os interfones passaram a usar o `fluent` da integração Reolink, e não a cópia do Protect. Canal leve toca em MJPEG contínuo (`/api/camera_proxy_stream?interval=0.5`, uma conexão só, quadro novo só quando muda). As câmeras que só têm o canal alto (UniFi sem o RTSP "Low" ligado no Protect) seguem por foto reduzida pelo HA. Se o HA não tiver stream para uma câmera, ela volta para foto.
- **Avisos do iPhone:** desligados por padrão (chave nova `avisos2`). `DL_BLE_HID_ENABLE` ganhou um byte de flags (bit 0 = ANCS). Com os avisos desligados, o DialCore não assina o ANCS e cancela a assinatura na conexão aberta. A mídia (AMS) continua.
- **Roadmap:** Multiboot e ZProbe Router saíram.

Checklist:
1. Interfones: imagem ao vivo, contínua.
2. Uma câmera UniFi: continua por foto (até ligar o RTSP Low no Protect).
3. Mesa > ajustes > Avisos: "desligados". Uma mensagem no iPhone não aparece no Dial.
4. Ligar os avisos: uma mensagem nova aparece.

## 0.32.1: log de bateria que sobrevive

- O log (`/api/power`) ficava em `RTC_DATA_ATTR`, que é zerado em todo reinício que não seja a volta do deep sleep (crash, brownout, OTA). Por isso veio vazio depois de a bateria acabar. Agora fica em `RTC_NOINIT_ATTR`, com número mágico, e as últimas 12 h vão para o NVS a cada 30 min e antes do deep sleep de bateria vazia. Depois de uma perda de energia, o log volta do flash.
- Cada boot vira uma linha com flags 128 e o motivo do reset (`esp_reset_reason`), para mostrar brownouts e crashes.
- Cada linha ganhou as flags do que estava ligado: economia, light sleep, Wi-Fi desligado, DialCore em baixo consumo, Bluetooth, HA conectado, tela apagada.
- `/api/power` também mostra `state`: o estado de agora.

## 0.32.2: registro de travamento

- Core dump ligado na partição `coredump` (64 kB, ELF, até 24 tarefas, a que travou primeiro). `GET /api/crash` mostra o último: tarefa, PC, causa, endereço e backtrace, para mapear com o `dialos-s3.elf` da release (addr2line), além do SHA do ELF que travou e o do que roda agora.
- Motivo: o Dial reinicia sozinho parado. Junto com as linhas de boot do `/api/power`, isso separa brownout (bateria) de crash (software).

## 0.32.3: crash da WebUI com a casa ociosa

- Primeiro core dump vindo do aparelho: `httpd` → `h_ha_get` (`net.c:804`) → `cJSON_AddStringToObject` com ponteiro inválido. A tabela de nomes de `ha_conn_t` não tinha o `HA_IDLE` (o estado novo de "HA sob demanda"). Uma casa ociosa lia fora da tabela e travava o Dial. A WebUI consulta `/api/ha` a cada 3 s, então uma aba aberta reiniciava o Dial sempre que a casa estava ociosa, o caso normal na bateria.
- Corrigido: nome "idle" (ponto cinza na WebUI), `_Static_assert` que amarra a tabela ao enum e um limite no índice.
- O log da 0.32.2 já mostrou a economia funcionando com a tela apagada: light sleep 100%, Wi-Fi desligado, DialCore em baixo consumo, cerca de 2% por meia hora.

## 0.33.0: anel único com recolher (docs/13)

- `ui_ring_menu` reescrito: um objeto só desenha os cards (cunhas de r 132 a 172, em foco 126 a 178, cor cheia) com o ícone dentro. A fonte nova `dial_icons_22` traz os mesmos ícones do hero e cai na `dial_font_20` para os `LV_SYMBOL`.
- **Recolher:** 1,2 s sem mexer, os cards viram uma linha de 4 px (em foco 7 px). Knob ou toque abrem de novo; o passo do knob não se perde. Tocar num card recolhido só abre o anel, sem executar.
- Centro dentro do núcleo (r 124): título com 216 px, linha com 184 px, uma linha só, com "…". O status (bolinha e texto) foi para a faixa (y +118, 172 px) e só aparece com o anel recolhido.
- A pílula de engrenagem da Mesa virou o card "Opções", o último do anel.
- Toast no topo do núcleo (y −60, até 180 px), não mais sobre os cards de baixo.
- Renderizador no host (`tools/sim`): LVGL e código de UI reais gerando PNG, para conferir layout sem o Dial.
- Valem para Ajustes (grupos e itens), ZProbe (menu) e Mesa (início e opções). A Casa vem na 0.33.1.

**Teste físico:** abrir Ajustes, parar 1,2 s (recolhe), girar (abre e move), tocar num card recolhido (só abre) e tocar de novo (abre o item). Na Mesa, o card Opções. No ZProbe, o status do C6 aparece embaixo com o anel recolhido.

## 0.33.1: Casa no anel que recolhe (docs/13)

- `casa_ring` ganhou o recolher: os cards (fatias) e as barras viram uma linha 1,2 s depois de parar e abrem a qualquer toque ou passo do knob. Tocar num card ou barra com o anel recolhido só abre, sem acender, apagar ou entrar. O PIN fica sempre aberto (é o teclado).
- Os cards passaram de r 116 para 132; o centro (núcleo) vai até r 124.
- **Texto sobre os cards corrigido:** a coluna do centro cabe em 196 px de altura (se não couber, saem o kicker, depois a 2ª linha, depois a 1ª). Cada linha tem a largura que o círculo permite na sua altura, numa linha só, com "…".
- A dica ("segure: …") foi para a faixa (y +118, 172 px) e só aparece com o anel recolhido.
- Anel de "segurar" (r 128) entre o centro e os cards; foto da câmera no núcleo (248 px) com o rótulo dentro dela.
- Conferido no renderizador (`tools/sim`, cena `casa`, com uma casa de exemplo): Início, Luzes, Clima, Câmeras, Energia, Segurança, Mídia e Utilidades, abertos e recolhidos.

**Teste físico:** em Araruama, abrir cada categoria com o nome mais longo: nenhum texto encosta nos cards. Parar e ver a dica aparecer embaixo. Com o anel recolhido, tocar numa luz (só abre o anel) e tocar de novo (acende/apaga). Digitar o PIN do alarme (o anel não recolhe).

## 0.33.2: blocos de leitura e textos dos anéis de dados

- `ui_reading()`: coluna rolável de 216 px entre o ‹ e a base, com fade em cima e embaixo; não rola mais por baixo do ‹ nem sai do círculo. Usada no Diagnóstico (Ajustes) e no Resultado do ZProbe, com chave e valor centralizados.
- ZProbe Resultado: o knob rolava o objeto errado (o anel da nota, não a lista) e nunca rolava. Corrigido.
- Mesa: na Mídia, o status de conexão (240 px em y +114) passava por cima do anel. Foi para a faixa (172 px em y +118), numa linha só, com "…".

**Teste físico:** Ajustes → Sistema → Diagnóstico: rolar com o knob, o texto some suave sob o ‹. ZProbe → Medir ponto → um resultado: o knob rola. Mesa → Mídia com o celular desconectado: o status cabe dentro do anel.

## 0.33.3: Launcher e apps de pacote no anel

- **Launcher:** os apps viraram cards ao redor da tela, com o hero do app em foco, o nome e a descrição no centro. O relógio fica no vão do topo (onde os apps têm o ‹). Wi-Fi e bateria ficam na faixa, com o anel recolhido. Sem Wi-Fi, o topo mostra a rede de configuração e a senha (tocar abre o QR code). O knob gira no sentido do anel; antes era invertido por causa dos pontinhos.
- **Último app:** o Launcher lembra o último app aberto (por nome, no NVS) e volta com o foco nele, até depois de reiniciar.
- **Apps de pacote (`rt.c`):** a lista virou anel. Cada linha é um card (ícone do pacote, cor do app aceso, cinza apagado); o centro mostra o nome e o valor. Toque age (toggle, botão, "goto"); "dial" abre o editor. Linhas de texto viram cards informativos. Título da tela e conexão com o HA ficam na faixa.
- Fonte de 56 px com os ícones do Launcher (casa, sonda, termômetro, aviso, teclado) e dos pacotes; o que faltar cai na fonte de texto, em vez de ficar vazio.
- Título do centro: um nome longo cai para a fonte 20 antes de ganhar "…".

**Teste físico:** Launcher: girar e parar (recolhe e aparecem Wi-Fi e bateria), tocar num card recolhido (só abre), abrir a Mesa e voltar (o foco fica nela), reiniciar (o foco continua nela). Um app de pacote: tocar num toggle e ver a cor do card mudar.

## 0.34.0: Central de controle, Central de avisos e gestos

- **Central de controle:** deslize para cima a partir da borda de baixo, em qualquer tela. Cards: Lanterna, Timer, Não perturbe, Bluetooth da Mesa e Bloquear tela. O knob ajusta o brilho (fica salvo).
- **Central de avisos:** deslize para baixo a partir da borda de cima. Mostra os avisos do Dial (timer, bateria) e do iPhone. Primeiro toque lê, segundo apaga; o último card limpa tudo.
- **Não perturbe:** sem toast nem vibração para os avisos do iPhone; eles ficam na Central de avisos.
- **Segurar ‹** volta direto ao Launcher.
- **Deslizar para baixo não volta mais** (agora abre os avisos). Voltar: ‹ ou deslizar para a direita.
- Pontinhos ao lado do ‹ mostram a profundidade na Casa e nos apps de pacote.
- Ponto vermelho ao lado do relógio do Launcher: há avisos novos.
- Fica para a 0.34.1: complicações no relógio, fixar item da Casa na Central de controle, campainha com câmera e háptico de troca de grupo.

**Teste físico:** deslizar ↑ da borda de baixo (abre a de controle), girar o knob (brilho muda), ligar Não perturbe e receber um WhatsApp (sem vibrar, aparece nos avisos). Deslizar ↓ da borda de cima (abre a de avisos), ler e apagar um. Dentro da Casa, entrar dois níveis (dois pontinhos) e segurar ‹ (vai ao Launcher). Deslizar ↓ no meio da tela não deve mais voltar.

## 0.34.1: log de energia com tempo real e hibernação mais firme

Do log da noite (0.34.0):
- O `/api/crash` era um dump antigo, da v0.32.2 (o crash do `/api/ha`, já corrigido). Agora o JSON diz `"old": true` quando o dump é de outra versão.
- Depois que a bateria acabou, todos os registros antigos voltaram com minuto 0: dava para ver a queda, mas não em quanto tempo. Agora ficam com minutos negativos (relativos ao boot) e mantêm os intervalos reais.
- A bateria caiu de ~70% até acabar com cinco saídas de hibernação no caminho (boot "deep sleep"), cada uma seguida de ~15 min acordado. Sem ninguém mexendo, isso indica que algo acordava o Dial sozinho.
- **Correção:** a hibernação só arma as linhas que estão em repouso alto. Um knob parado entre dois cliques deixa uma linha baixa, e essa linha acordava o Dial na hora, de novo e de novo. A outra linha do knob e o toque continuam acordando.
- O boot depois da hibernação agora registra o que acordou (7º campo do log: 1 timer, 2 knob, 3 toque, 4 outro).

**Teste físico:** deixar a noite na bateria e mandar o `/api/power` de manhã.

## 0.34.2: hibernação acordava sozinha pelo timer

Do log da noite (0.34.0 → 0.34.1):
- Na bateria, o Dial entrava em hibernação e acordava cerca de 1 min depois, num ciclo a cada ~21 min (15 min acordado e escuro, hibernação, boot de novo).
- Na 0.34.1 o log já mostra a causa: os boots trazem o 7º campo = 1 (**timer**), e não knob nem toque. A suspeita do knob parado entre cliques estava errada.
- **Causa:** o light sleep automático arma um despertador por timer a cada cochilo. Esse timer continuava armado ao entrar em hibernação e acordava o Dial na sequência.
- **Correção:** antes de hibernar, o light sleep automático é desligado e todas as fontes de despertar são limpas; só ficam o knob e o toque. O desligamento por bateria vazia também limpa as fontes antes de armar o seu próprio timer de 5 min.
- Mesmo assim, o consumo já estava bem menor: de 96% a 45% em ~3,5 h, sem crash.

**Teste físico:** deixar a noite na bateria. No `/api/power` de manhã, devem aparecer longos intervalos sem registro (hibernando), e os boots com 7º campo 2 ou 3 só quando você mexer.

## 0.34.3: rodada de ajustes (itens 1–6, 10, 12, 14, 16, 17)

- **Animações na bateria:** com a tela acesa o processador fica em 240 MHz, fixo, sem baixar entre quadros (antes: 160 MHz caindo até 80). Com a tela escura volta a economizar (160 → 80 MHz e light sleep).
- **Tempos menores** em Ajustes: Escurecer a partir de 5 s; Apagar a partir de 15 s; relógio na bateria a partir de 15 s; Hibernar a partir de 5 min. As escolhas atuais são mantidas.
- **Launcher:** Casas no alto à esquerda, Ajustes no alto à direita; girar para a direita vai para o próximo app, pela parte de baixo.
- **Ajustes › Sistema:** sem o card DialCore (continua em Diagnóstico).
- **Tempo da bateria:** a faixa do Launcher mostra "46% · ~7 h"; também em Ajustes › Energia › Bateria. A média agora usa até 3 h de log e não para nos boots da hibernação (antes quase nunca havia estimativa). Aparece depois de 30 min na bateria.
- **Cobrir com a mão:** removido por completo (Ajustes, `/api/palm`, a detecção no driver do toque). O toque lê 7 registros em vez de 16. "Bloquear tela" da Central de controle continua.
- **Cards recolhem** após 2,5 s parado (antes 1,2 s), em todos os menus e na Casa.
- **Gesto das centrais:** começa a até 72 px da borda, quase na largura toda, e abre com 30 px de deslize, ainda com o dedo na tela.
- **Luzes:** os LEDs de APs e switches UniFi e o LED de status da ponte Modbus (`*_led`) não contam mais como luzes.
- **Brilho:** só luzes que dimerizam têm editor; as de liga/desliga mostram "acesa/apagada" e "toque: liga/desliga". Hoje todas as de Araruama são liga/desliga.
- **Profundidade:** pontinhos de 4 px centralizados acima do ‹.
- **Launcher:** sem a bolinha ao lado de Wi-Fi/bateria; fica só a de avisos novos ao lado do relógio.

**Teste físico:** girar o anel na bateria (deve ficar fluido como no USB). Ajustes › Tela › Apagar = 15 s. Launcher: Casa Araruama no alto à esquerda, Ajustes à direita; depois de 30 min na bateria, aparece "~N h" na faixa. Casa › Luzes: o total cai 10; tocar numa luz liga/desliga, segurar não abre editor. Deslizar curto a partir da borda de baixo abre a Central de controle.

## 0.35.0: rodada de ajustes (itens 7, 8, 9, 11, 13, 15)

- **Câmeras:** com o anel recolhido a imagem cresce para um círculo de 330 px; ao abrir o anel volta ao miolo. Tocar abre em tela cheia; na tela cheia, tocar alterna imagem inteira ↔ zoom (imagem de 1024 px); com zoom, arrastar move a imagem e tocar volta à imagem inteira. Sair com ‹ (ou deslizar →, só sem zoom).
- **Fases:** em Energia › Fases, abaixo dos W de cada fase aparece a tensão ("A 117 V · B 119 V · C 118 V") e a frequência da rede ("60,0 Hz"), lidas no mesmo aparelho de cada fase.
- **Irrigação:** nova categoria na Casa (gota azul), achada pelo nome das entidades da placa (`*_irrigacao_*`). O centro mostra a zona ativa e o tempo restante, os níveis da cisterna e da caixa, e a agenda na faixa. O anel tem: zonas 1–4, Ciclo completo, Parar tudo, Pular próxima rega, Agenda, relés 1–8 (incluindo a bomba) e as leituras (cisterna, caixa, bombas). Ligar água ou relé exige **segurar**; desligar é um toque; Parar tudo é um toque.
- **Timer:** de 5 s a 99 min (passos de 5 s até 1 min, de 30 s até 10 min, depois de 1 min). Quando acaba, a tela fica âmbar piscando com "Acabou", sobre qualquer app, e vibra a cada segundo; tocar ou girar para; "+1 min" recomeça por um minuto. Para sozinho depois de 60 s.
- **Textos longos:** um título ou uma linha que termina em "..." passa a rolar depois de 1 s parado nele (menus em anel e centro da Casa).
- **Ar-condicionado:** o centro continua com a temperatura do Daikin; embaixo, pequeno, aparece o sensor do cômodo ("sensor 30,1° · 67%").

**Teste físico:** Casa › Câmeras: esperar o anel recolher (imagem maior), tocar (tela cheia), tocar (zoom), arrastar, tocar (volta), ‹. Energia › Fases: V e Hz. Casa › Irrigação: conferir níveis e agenda; segurar Zona 1 liga a zona, tocar desliga; Parar tudo. Timer: ajustar 10 s, iniciar, abrir outro app e esperar a tela âmbar; testar "+1 min". Clima: "sensor …" embaixo. Um nome longo num menu rola depois de 1 s.

## 0.35.1: Bluetooth só no Mesa; giro do Launcher

- **Bluetooth da Mesa:** liga ao abrir o app Mesa e desliga ao sair dele, na bateria e no USB; o celular desconecta ao sair e reconecta ao voltar. Fora do Mesa os avisos do iPhone não chegam ao Dial. Com "Bluetooth da Mesa" desligado na Central de controle, não liga nem no Mesa.
- **Launcher:** o giro volta ao sentido de antes da 0.34.3 (a ordem nova dos apps fica).

**Teste físico:** abrir Mesa (celular conecta), sair (no iPhone o Dial aparece desconectado em alguns segundos), voltar (reconecta). No menu principal, girar para a direita anda no sentido esperado.

## 0.35.2: DialCore OTA, rolagem de texto, câmeras e dial

- **Atualização do DialCore ("HTTP -1"):** o GitHub às vezes corta a conexão num dos redirecionamentos para o arquivo, antes de responder. Agora o download recomeça do zero, com conexão nova, até 4 vezes ("GitHub não respondeu" só depois disso). Durante a atualização o Bluetooth não manda comandos ao DialCore.
- **Rolagem de texto:** cada atualização da tela reaplicava cor, fonte ou largura nos textos, e isso recomeçava a rolagem do início; agora só se aplica o que mudou. A rolagem vai e volta (25 px/s), com pausa nas pontas, em vez de girar em círculo.
- **Câmeras:** uma linha só, sob a imagem: o nome; "carregando…" ou o erro apenas enquanto não há imagem; com a imagem parada, "há N s". O zoom amplia 2× a imagem da tela, na hora (antes pedia uma imagem de 1024 px ao HA, que falhava).
- **Dial:** um pulso sozinho, depois de uma pausa, espera até 100 ms; se o clique volta pela mola (pulso contrário), os dois se anulam: acabam os "pulinhos" de vai e volta. Girar de verdade não muda. Os menus em anel só reestilizam os ícones que mudam a cada passo.

**Teste físico:** atualizar o DialCore (deve passar de primeira ou com nova tentativa sozinha). Um nome longo rola até o fim e volta, mesmo na Casa com dados chegando. Câmeras: um texto só; tela cheia, tocar = zoom 2× na hora, arrastar, tocar volta. Encostar de leve no dial sem completar o clique: a seleção não pula.
