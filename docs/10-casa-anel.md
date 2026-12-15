# 10 — Casa 2: navegação por anel (spec da POC aprovada)

**Estado:** conceito aprovado em dez/2026, **na fila de implementação** (`09` Fase 2b).
POC interativa (tela redonda simulada, dados reais de Araruama): https://claude.ai/artifact/Pzfd1N3sLM2pK3zxR9eVhD

Objetivo: controlar o máximo de coisas chegando nelas o mais rápido possível, com knob e toque
igualmente bons. Substitui a lista única de entidades do app Casa (`app_casa.c`).

## 1. Princípios

- **Tudo é anel.** Itens ficam em segmentos ao redor da borda (300°, de 30° a 330° no sentido horário),
  com o vão do topo para o botão ‹. O centro (r < ~140 px) mostra o item em foco.
- **Mesmo gesto, mesmo significado**, em todas as telas:

  | Entrada | Efeito |
  |---|---|
  | knob | move o foco (fim de lista = batente com háptico, sem dar a volta) |
  | toque no centro | ação principal do item em foco |
  | segurar o centro (500 ms, com anel de progresso) | aprofunda: submenu ou editor |
  | toque no segmento | foco direto nele (no Início e em fatias grandes, entra/executa direto) |
  | ‹ no topo / swipe → ou ↓ | volta um nível |

- **Duas formas de anel:**
  - *Fatias* (≤ 10 itens): cunhas de r 116 a 172, ícone + valor vivo dentro; a fatia em foco cresce e
    fica cheia. Usadas no Início, Segurança, Utilidades, opções do alarme e PIN.
  - *Barrinhas* (muitos itens, como o Interferência do ZProbe): um segmento por item, a altura codifica
    o estado (fração acesa, intensidade, temperatura), marcador branco na borda externa do item em foco.
    Grupos (andar, tipo de câmera) separados por um vão maior (0,7 de um item).
- **Editor em anel** (intensidade, temperatura, volume): arco de 32° a 328° (330 px, 16 px), knob
  ajusta, chamada sai 400 ms depois do knob parar (como hoje). Toque no centro liga/desliga.
- **Categoria com 1 item abre direto no item** (Mídia hoje).
- **Posições fixas** no Início (memória muscular), não ordenadas por uso.

## 2. Árvore de telas

```
Início (uma fatia por categoria que a casa tem; hoje 7)
├─ Luzes ─ cômodos (barrinhas; Casa toda + Térreo | Superior | Externo)
│    toque = acende/apaga o cômodo (grupo "Todas as Luzes") · segurar = luz por luz
│    └─ luzes do cômodo (barrinhas = intensidade) · toque = liga/desliga · segurar = intensidade
│         └─ editor de intensidade
│    "Casa toda": segurar = só as luzes acesas, de qualquer cômodo
├─ Clima ─ aparelhos (barrinhas por andar; desligado = cinza com a temperatura ambiente)
│    toque = editor de temperatura · segurar = liga/desliga o cômodo todo
│    └─ editor: knob ±0,5° (16–30), traço branco = temperatura ambiente, pílula = modo
│       (Frio → Seco → Ventilar → Quente → Auto), toque no centro = liga/desliga
├─ Câmeras ─ anel de câmeras (Interfones | Muro | Casa | Interno), snapshot no centro
│    knob = próxima câmera · toque = tela cheia (knob continua trocando; toque volta)
│    (segurar no interfone = abrir o portão: ainda não, falta ligar cada interfone ao seu portão)
├─ Energia ─ páginas em fatias (só as que existem): Agora (casa, solar, exportando/importando),
│    Bateria (%, carregando/descarregando, hoje +/−), Hoje (gerado, casa, exportado, importado),
│    Fases (A/B/C do medidor da rede), Cargas (os aparelhos do painel de energia do HA)
├─ Segurança ─ fatias: Alarme, Portão Frente, Portão Fundo
│    Alarme → Armar casa / Armar fora (um toque) / Desarmar (PIN)
│    portão/fechadura fechado: segurar = abrir (sem PIN) · aberto: toque = fechar · andando: toque = parar
├─ Mídia ─ direto no player: knob = volume, toque = play/pausa
└─ Utilidades ─ fatias: tudo o mais com o rótulo dial (toque liga/desliga ou roda, segurar = ajustar)

PIN: os 10 dígitos são o anel (telefone de disco). Knob escolhe + toque no centro confirma, ou toque
direto no número; ‹ apaga um dígito. Mesmas regras do PIN atual (`pin.c`: hash, 3 erros = 5 min).
O PIN só é pedido para desarmar o alarme, ou quando o próprio HA exige um código (`code_format`).
```

Cores por categoria (fixas): Luzes `#FFC24A`, Clima `#4AA3FF`, Câmeras `#B49BFF`, Energia `#3DDC97`,
Segurança `#FF5D6C`, Mídia `#FF7EC2`, Utilidades `#C9D36A`.

## 3. O que muda no motor HA (`ha.c`)

- **Áreas e andares.** Cada entidade precisa de `area` e `floor`: um `render_template` no início da
  sessão devolve `{entity_id: [area, floor]}` (e a ordem de áreas/andares do HA). Banheiros entram na
  suíte do mesmo nome (regra: área "Banheiro X" → "X", se existir).
- **Mais entidades sem estourar a RAM.** Araruama tem 170 luzes, 15 climas, 17 câmeras. Proposta:
  - assinatura **permanente** só do que o Início e os anéis de 1º nível mostram: grupos "Todas as Luzes"
    por cômodo, climas, alarme, portões, mídia, energia, utilidades (~60);
  - luzes individuais assinadas **sob demanda** ao entrar no cômodo (`subscribe_entities` extra,
    cancelado ao sair); "só as acesas" usa um template `states.light | selectattr('state','eq','on')`;
  - cache em PSRAM (`EXT_RAM_BSS_ATTR`), `HA_MAX_ENT` sobe para 128.
- **Categoria de cada entidade**: pelo domínio (light, climate, camera, alarm_control_panel/lock,
  media_player, scene/script, switch). Energia não pede configuração: vem do painel de energia do HA
  (`energy/get_prefs`: potência de solar, rede e bateria; bateria % achada no mesmo aparelho; fases
  pelo prefixo do sensor da rede), num template vivo que só escuta esses ~8 sensores. "Hoje" vem das
  estatísticas do HA (`recorder/statistic_during_period`, dia corrente), a cada 5 min: os mesmos
  números do painel de energia do HA. Casa = solar + rede + bateria.
  O rótulo `dial` continua decidindo *o que entra*; o domínio decide *onde*.
- **Câmeras**: lista por um template de uma vez (na conexão e ao abrir o app): todas as `camera.*`
  menos as "Fluent" (duplicadas dos interfones) e as indisponíveis; grupo pelo prefixo do nome
  (`[Casa] …`, `[Muro Frente] …` → Muro, "Interfone …" → Interfones), senão a área. Snapshot por
  `GET /api/camera_proxy/<id>?width=<px>` (token no header; o HA já reduz a imagem), JPEG decodificado
  em RGB565 na PSRAM (`esp_jpeg`, sem a versão da ROM para poder reduzir 2/4/8×) por uma tarefa
  própria, no máximo ~2 por segundo, só da câmera em foco e só com a tela de câmeras aberta. Janela
  redonda (clip_corner) dentro do anel ou a tela toda.

## 4. UI (`app_casa.c`)

- Um único `lv_obj` de anel reutilizável (`ring_t`): itens, grupos, modo fatias/barrinhas, foco,
  callbacks (toque no segmento). Arcos LVGL como no ZProbe (`if_arc`/`if_place`); fatias com ícone e
  valor como labels posicionados no ângulo médio.
- Pilha de telas (`view_t` + `sel` por nível) para o ‹ voltar com o foco onde estava.
- Segurar: `LV_EVENT_LONG_PRESSED` com anel de progresso animado (500 ms).
- Atualização pelo `ha_generation()` como hoje; só redesenha o que mudou.

## 5. Decisões em aberto (padrão da POC até decidir)

1. Toque = ação no cômodo e segurar = entrar (padrão) ou o inverso.
2. ~~Cenas~~: fatia retirada (dez/2026); cenas e scripts com o rótulo caem em Utilidades.
3. Canais sem nome ("Interruptor L5", "Escada Inferior L2"): esconder ou renomear no HA.
4. Clima: aparelho por aparelho (padrão) ou um item por cômodo (Sala = 4).
5. Fatia "Favoritos/Agora" (9ª) e troca Araruama ↔ São Paulo pelo topo do Início.
6. Energia: cargas = os "aparelhos individuais" do painel de energia do HA (com sensor de potência);
   fases = as do medidor da rede (Shelly do muro).
7. ~~PIN para abrir portões~~: retirado (dez/2026); abrir = segurar 400 ms. PIN só no desarme.

## 6. Saída

- Qualquer luz da casa em ≤ 3 gestos a partir do Início (Luzes → cômodo → luz), qualquer cômodo em 2.
- knob → pixel < 25 ms p95 nos anéis de 24 itens; HA → tela < 100 ms p95 (medidores de `metrics.c`).
- Snapshot de câmera na tela < 1 s; 24 h sem vazamento de heap com as assinaturas sob demanda.
