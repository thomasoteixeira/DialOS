# 13 — Design system do DialOS (anel unificado)

**Estado:** proposta para revisão (dez/2026). Nada daqui está implementado ainda; a auditoria (parte 2)
lista o que muda em cada tela. Substitui as regras soltas de `ui_ring.c`, `casa_ring.c` e da `10-casa-anel.md` §1.

Tela: 360 × 360 px, redonda (raio 180). Ângulos neste documento: 0° = 12 h, sentido horário.

---

## Parte 1 — O sistema

### 1.1 Princípios

1. **Um só padrão de menu: o anel de cards.** Todo menu (do primeiro ao N-ésimo nível) mostra as opções como
   cards ao redor da borda, e a opção em foco no centro. Nada de listas roláveis para escolher.
2. **Cada nível é uma tela nova**, com o botão ‹ no topo. Voltar = ‹, swipe → ou ↓.
3. **O anel só ocupa espaço enquanto você mexe.** Parado, os cards se recolhem a uma linha na borda e o
   centro ganha a tela toda (§1.4).
4. **Texto nunca invade o anel nem o ‹.** Todo texto tem largura fixa calculada pela sua altura na tela
   (§1.5). Texto que não cabe é cortado com "…", não quebra de linha (exceto blocos de leitura).
5. **Mesmo gesto, mesmo significado** em todas as telas (§1.3).

### 1.2 Anatomia de uma tela

```
            ‹            ← zona do voltar: topo, 300°–60°, y −166…−126. Só o ‹.
       ╭─────────╮
    ▮▮            ▮▮     ← anel de cards: 30°–330°, raio externo 174
   ▮▮   [núcleo]   ▮▮    ← núcleo: r ≤ 124, sempre visível (ícone/valor/título)
   ▮▮              ▮▮
    ▮▮  [faixa]   ▮▮     ← faixa: 124 < r ≤ 156, só aparece com o anel recolhido
       ╰─────────╯
```

| Zona | Raio | O que vai lá |
|---|---|---|
| Voltar | topo, 300°–60° | só o ‹ (76 × 40, y = 14…54) |
| Anel | 132…174 (aberto) / 168…174 (recolhido) | os cards |
| Núcleo | r ≤ 124 | o item em foco: hero, título, valor |
| Faixa | 124…156 | dica, status, 2ª linha de valor, foto maior. Some quando o anel abre |

### 1.3 Interação

| Entrada | Efeito |
|---|---|
| Knob | move o foco (batente com háptico no fim, sem dar a volta). Com o anel recolhido, abre **e** move (o passo não se perde) |
| Toque no centro | ação principal do item em foco |
| Segurar o centro 500 ms (anel de progresso) | aprofunda: submenu ou editor |
| Toque num card | anel aberto: foco nele **e** ação. Anel recolhido: só abre o anel (e foca o card tocado), sem executar |
| ‹ / swipe → ou ↓ | volta um nível |

### 1.4 Anel de cards (componente único `ui_ring`)

Hoje existem três anéis diferentes (`ui_ring_menu`, `casa_ring` fatias/barras e os anéis de dados feitos à mão).
Passam a ser um componente só, com duas formas e dois estados.

**Formas**

| Forma | Quando | Card aberto |
|---|---|---|
| **Cards** | até 12 opções | cunha de r 132 a 172, ícone 20 px (e valor curto 16 px) dentro; em foco: 126…178, cor cheia, ícone escuro |
| **Barras** | mais de 12, ou dado por item (cômodos, canais, dispositivos) | barra de r (174 − altura) a 174; a altura codifica o estado (5…33 px); em foco: traço branco na borda externa |

Grupos (andar, tipo de câmera) são separados por um vão de 0,7 card. O ângulo útil é sempre 30°–330°.

**Estados (o recolher)**

| Estado | Card | Ícones nos cards | Faixa do centro |
|---|---|---|---|
| **Aberto** | como na tabela acima | visíveis | escondida |
| **Recolhido** | linha de 4 px em r 170…174 (em foco: 7 px e cor cheia; os outros 50 %) | escondidos | visível |

- Abre na hora em qualquer passo do knob, toque ou arrasto no anel (animação de 120 ms, ease-out).
- Recolhe **1,2 s** depois da última entrada (animação de 250 ms, ease-in-out).
- Telas que abrem já entram **abertas** e recolhem sozinhas: mostra onde as opções estão, depois sai da frente.
- Sem animação de opacidade (no LVGL custa um render de camada inteira por quadro): ícones e faixa aparecem
  ou somem no começo/fim da animação de raio.
- Desempenho: o anel se desenha num só objeto (como o `casa_ring`); a animação invalida só a coroa
  r 124…180, cerca de 6 quadros a 40 MHz.
- Anéis que **são o próprio dado** e não um menu (tempo do Timer, brilho da Lanterna, captura do ZProbe,
  arco do editor) não recolhem: já são linhas finas.

### 1.5 Texto e geometria

Regra: uma linha centrada em y (a partir do centro), com altura h, cabe se
`(largura/2)² + (|y| + h/2)² ≤ R²`, com R = 124 no núcleo e 156 na faixa.

Larguras máximas (linha de 24 px de altura):

| y (±) | 0 | 30 | 50 | 70 | 90 | 100 | 110 | 118 | 130 |
|---|---|---|---|---|---|---|---|---|---|
| núcleo (R 124) | 246 | 232 | 214 | 186 | 140 | 106 | — | — | — |
| faixa (R 156) | 310 | 300 | 286 | 264 | 236 | 216 | 194 | 172 | 128 |

**Coluna central padrão** (helper `ui_center`, substitui as colunas próprias de cada app). Slots fixos de cima para baixo:

| Slot | Fonte | Cor | Uso |
|---|---|---|---|
| kicker | 16 | muted | contexto ("Sala · Térreo") |
| hero **ou** título | ícone 56 em círculo de 116 · ou texto 28 | cor do item / text | o que está em foco |
| valor | 56 (dígitos) ou 28 | cor do item | número ou estado |
| linha | 20 | #C5CCD8 | detalhe |
| chip | pílula 150 × 42 | surface / cor do item | ação secundária |

- No máximo **3 slots** visíveis no núcleo ao mesmo tempo. A coluna inteira cabe em ±104 px; se passar, cai
  primeiro o kicker, depois a linha.
- **Dica** ("toque: abrir · segurar: ajustar") e **status** (bolinha + palavras) ficam só na faixa de
  baixo: y = +118, largura ≤ 172, uma linha. Somem com o anel aberto.
- Larguras sempre explícitas, com `LV_LABEL_LONG_MODE_DOTS`. Quebra de linha só em **blocos de leitura**.
- **Bloco de leitura** (Diagnóstico, resultado do ZProbe, aviso do celular, apps de pacote em texto): coluna
  rolável de 220 px de largura, dentro de r 156, com fade de 24 px no topo e na base. Nunca passa por baixo do ‹.

### 1.6 Tokens

| Token | Valor |
|---|---|
| Fundo / superfície / pressionado | `#07090D` / `#161B24` / `#252C38` |
| Texto / muted / linha | `#F2F5FA` / `#8A94A6` / `#C5CCD8` |
| Acento / ok / atenção / erro | `#4AA3FF` / `#3DDC97` / `#FFB547` / `#FF5D6C` |
| Desligado (cards, barras) | `#3A4352` |
| Fontes | 16 legenda · 20 corpo · 28 título · 56 valor · 112 relógio |
| Ícones | 20 (dentro do card) · 56 (hero) |
| Hero | círculo 116 (menus), 88 (botão de ação) |
| Botões | pílula ‹ 76 × 40 no topo; chip 150 × 42; redondo 52 / 64 |
| Movimento | foco 140 ms ease-out · abrir 120 ms · recolher 250 ms após 1,2 s parado · deslizar do launcher 140 ms |
| Háptico | TICK por passo, CLICK ao abrir, SOFT em erro/leitura, BUZZ em alerta |

### 1.6.1 Renderizador

`tools/sim/render.sh <cena>` compila o LVGL e o código de UI reais no host e grava PNGs em `tools/sim/out`. Toda tela nova ou alterada passa por ele antes de ir para o Dial.

### 1.7 Sobreposições (overlays)

Confirmação no Dial (WebUI), Palma, OTA, Wi-Fi e toast ficam por cima de tudo e seguem o núcleo (R 124):
- Confirmação: hero 92 no topo do núcleo, título, uma linha, ✓/✕ em y = +96.
- Toast: pílula no topo do núcleo (y = −70), largura ≤ 200, até 2 linhas, 2,2 s.

---

## Parte 2 — Auditoria das telas (v0.32.3)

Medido no código: posição, largura e altura de cada elemento contra o raio livre de cada tela.
✅ segue · 🟡 segue o anel mas precisa de ajuste · 🔴 fora do padrão.

### 2.1 Componentes base

| Componente | Situação | O que muda |
|---|---|---|
| `ui_ring_menu` (Ajustes, ZProbe, Mesa) | 🟡 | Vira o componente único, ganha cards com ícone e o recolher. **Sobreposição:** a linha (y 74) encosta no card em foco (r 142 de 142), e o status sem engrenagem (y 100, 230 px) chega a r 160, **em cima dos cards**. |
| `casa_ring` (Casa) | 🟡 | É a base do componente único (desenho num objeto, barras, grupos). Ganha o recolher. Cards passam de 116…172 para 132…172 (o núcleo cresce de 112 para 124). |
| Anéis de dados à mão (`ui_ring_seg` no Timer, Lanterna, ZProbe Ao vivo/Medir/Interferência/Link, Mesa modos/avisos) | 🟡 | Passam a usar o componente na forma Barras quando são escolha (Ao vivo, Medir, Interferência, Avisos); Timer, Lanterna e captura continuam como indicadores (não recolhem). |
| `ui_toast` | 🔴 | Embaixo (y ≈ +125, até 260 px): chega a r 195, **cobre os cards**. Vai para o topo do núcleo. |
| Coluna central | 🔴 | Cada app tem a sua (Casa `s_col`, Mesa, Timer, ZProbe, editores). Vira o helper `ui_center` com slots fixos. |

### 2.2 Launcher (nível 0)

| Tela | Situação | Nota |
|---|---|---|
| Launcher | 🔴 | Um app por vez no meio, pontinhos embaixo, relógio e status no topo (em cima da zona do ‹, aqui sem ‹). Não é anel. **Proposta:** apps como cards no anel (7 + pacotes ≤ 12), hero do app em foco no centro, relógio e status na faixa de baixo com o anel recolhido. *Decisão sua (ver fim).* |

### 2.3 Casa (Araruama e São Paulo)

| Tela | Forma | Situação | Problemas encontrados |
|---|---|---|---|
| Início (categorias) | Cards | 🟡 | **Dica em y +118 com 240 px chega a r 175 e passa por cima dos cards de baixo** (núcleo livre é só 112). A coluna com kicker + título + 2 linhas vai a ±87 com 200 px → r 132, **invade os cards** em cima e embaixo. |
| Cômodos (luzes) | Barras | 🔴 | Pior caso da Casa: kicker + título + valor + linha + chip ≈ 175 px de altura, com largura 250 → r 152 contra 137 livre. Dica idem. |
| Luzes do cômodo | Barras | 🟡 | Título longo + valor 56 + dica: título e dica invadem as barras. |
| Clima | Barras | 🟡 | Valor 56 + linha do clima + dica; a linha longa ("Frio · 23,5° na sala") passa do raio. |
| Câmeras (lista) | Barras | 🟡 | Foto no centro limitada ao núcleo; o rótulo da câmera em y ≈ 132 (220 px) chega a r 180. Com o anel recolhido, a foto pode ir a 300 px (ganho direto do recolher). |
| Câmera tela cheia | — | ✅ | Tela cheia de verdade; o rótulo vira pílula no topo do núcleo. |
| Energia (páginas) | Cards | 🟡 | Valor 56 + 2 linhas + dica: mesmo problema da coluna. |
| Segurança | Cards | 🟡 | Dica longa ("segurar: abrir") em y +118. |
| Alarme (opções) | Cards | 🟡 | Idem. |
| PIN | Cards (dígitos) | 🟡 | Os pontos do PIN na linha e a dica; os dígitos não podem recolher (são o teclado): **exceção, fica sempre aberto**. |
| Mídia | Editor | 🟡 | Título + valor + dica; o anel de "segurar" (236 px) passa por cima do texto. |
| Utilidades | Cards | 🟡 | Coluna + dica. |
| Editor (intensidade, temperatura, volume) | Arco | 🟡 | Coluna com 5 slots ≈ 206 px de altura: título a ±103 com 250 px chega a r 160 contra 149 do arco. O anel de "segurar" (r 118) corta o texto. Editor não recolhe (o arco é o dado). |

### 2.4 Ajustes

| Tela | Forma | Situação | Problemas |
|---|---|---|---|
| Grupos (Tela, Relógio, Knob, Energia, Sistema) | `ui_ring_menu` | 🟡 | Herda o problema da linha/status do componente. Ganha ícone nos cards. |
| Itens do grupo | `ui_ring_menu` | 🟡 | O valor do item vai na linha (y 74) e encosta no card em foco. |
| Editor de número | Arco | ✅ | Título (−62), valor, palavra e ✓ cabem no arco (r ≤ 135 de 149). Só passa a usar `ui_center`. |
| Diagnóstico | Lista rolável 260 × 290 | 🔴 | Bloco de leitura fora da regra: 260 px de largura chega a r 221 nas pontas e **rola por baixo do ‹**. Vira bloco de leitura de 220 px com fade. |

### 2.5 ZProbe

| Tela | Forma | Situação | Problemas |
|---|---|---|---|
| Menu principal | `ui_ring_menu` | 🟡 | Mesmo do componente. |
| Ao vivo | Barras à mão | 🟡 | Cabeçalho e "toque: beacon" (y 86) cabem; migrar para o componente (recolhe). |
| Medir ponto | Barras à mão | 🟡 | Idem; dica em y 86 vira faixa. |
| Captura (30 s) | Indicador | ✅ | Local (−60), segundos, info (+50) cabem. |
| Resultado | Lista rolável 270 × 290 | 🔴 | Bloco de leitura largo (linhas de 250 px), rola por baixo do ‹. |
| Interferência | Barras à mão | 🟡 | Linhas de 240 px em até y ±60 chegam a r 143: ok com barras finas, invadem as barras altas do canal em foco. |
| Link | Barras à mão | 🟡 | Migrar para o componente. |

### 2.6 Mesa

| Tela | Forma | Situação | Problemas |
|---|---|---|---|
| Início (modos) + engrenagem | `ui_ring_menu` | 🟡 | A engrenagem embaixo (y ≈ 114…154) fica na zona dos cards; com o recolher ela vira item da faixa ou um card "Opções" no anel (recomendado: card, como nos outros apps). |
| Modos (Rolar, Mídia, Slides, Apps, Desfazer) | Tela de ação | 🟡 | Os segmentos de modo ao redor são enfeite (não são menu): viram indicador fino. Em **Mídia**, a dica/status em y +114 com 240 px chega a r 174, **em cima do anel**. Desfazer tem hero deslocado (−62) e botão "refazer": cabe. |
| Avisos | Barras à mão + ✓/✕ | 🟡 | Mensagem de 4 linhas 244 × 84 cabe; app (y −96) ok; ✓/✕ (y 96) ok. Vira bloco de leitura curto. |
| Opções | `ui_ring_menu` | 🟡 | Mesmo do componente. |

### 2.7 Outros apps

| Tela | Situação | Nota |
|---|---|---|
| Timer | ✅ | Anel = tempo (indicador). Tempo, estado, play e ↺ cabem (r ≤ 139). |
| Lanterna | ✅ | Anel = brilho. Sem texto. |
| Apps de pacote (`rt.c`) | 🔴 | Lista de linhas 252 × 60 numa coluna 270 × 290: não é anel, as linhas das pontas saem do círculo e rolam por baixo do ‹. **Vira anel de cards** (cada linha = card; toggle/status mostram o valor no centro; "goto" abre outra tela). Texto puro vira bloco de leitura. |
| Editor dos pacotes | ✅ | Igual ao de Ajustes. |

### 2.8 Telas do sistema

| Tela | Situação | Nota |
|---|---|---|
| Relógio sempre ligado | ✅ | Hora, status (−92) e data (+88) cabem. Não tem anel. |
| Confirmação WebUI / Palma | ✅ | Hero, título e linha dentro do núcleo; passa a usar `ui_center`. |
| OTA | ✅ | Ícone, título, %, mensagem (+74) cabem. |
| Wi-Fi (QR) | 🟡 | Nome (y 104) e mensagem (y 128, 2 linhas) ficam perto da borda: limitar a 172 px. |
| Teste de 80 MHz | ✅ | |
| Toast | 🔴 | Ver 2.1. |

### 2.9 Resumo

- **🔴 fora do padrão (6):** Launcher, Diagnóstico, ZProbe Resultado, Apps de pacote, toast, colunas centrais próprias.
- **🟡 ajuste (≈ 25 telas):** tudo que é anel ganha o recolher; Casa (Início, Cômodos, Luzes, Clima, Câmeras,
  Energia, Segurança, Alarme, Utilidades, Mídia, Editor) e Mesa Mídia têm **texto em cima dos cards hoje**.
- **✅ ok (9):** Timer, Lanterna, captura do ZProbe, editores de número, relógio, OTA, confirmações, teste de 80 MHz, câmera cheia.

### 2.10 Ordem de implementação proposta

1. **0.33.0 — componente:** `ui_ring` único (cards + barras + recolher) e `ui_center` (slots, larguras calculadas,
   faixa). Migra Ajustes, ZProbe menu e Mesa Início/Opções. Toast no topo.
2. **0.33.1 — Casa:** migra `casa_ring` e a coluna da Casa; dica e status para a faixa; foto da câmera cresce com o anel recolhido.
3. **0.33.2 — dados e leitura:** ZProbe Ao vivo/Medir/Interferência/Link, Mesa Avisos/modos; blocos de leitura
   (Diagnóstico, Resultado).
4. **0.33.3 — Launcher e apps de pacote** em anel.

Checklist físico de cada uma: abrir cada tela tocada, girar e parar (abre e recolhe em 1,2 s), tocar um card
recolhido (age direto), e conferir que nenhum texto toca os cards nem o ‹ com os nomes mais longos da casa.

### Decisões (revisadas)

1. **Launcher em anel:** sim.
2. **Recolher:** 1,2 s parado (ajustar depois do teste).
3. **Toque num card recolhido:** só abre o anel (não executa). Com o anel aberto, o toque no card age como hoje.

## Parte 3 — Gestos e centrais (0.34)

| Gesto | Onde | Faz |
|---|---|---|
| Toque em ‹ / deslizar → | dentro de um app | volta um nível |
| Segurar ‹ | dentro de um app | volta direto ao Launcher |
| Deslizar ↑ a partir da borda de baixo | qualquer tela | Central de controle |
| Deslizar ↓ a partir da borda de cima | qualquer tela | Central de avisos |

- **Deslizar ↓ não volta mais.** As bordas são das centrais. Só o meio da borda conta (x entre 90 e 270); nos cantos estão os cards.
- **Profundidade:** pontinhos à direita do ‹, um por tela além da primeira do app (Casa e apps de pacote).
- **Central de controle** (`sheets.c`): um anel de cards com Lanterna, Timer, Não perturbe, Bluetooth da Mesa e Bloquear tela. O knob ajusta o brilho, mostrado num arco no centro. A cor do card mostra o estado (Não perturbe ligado em roxo, Bluetooth em azul, desligado em cinza).
- **Central de avisos:** um card por aviso, do Dial (timer, bateria) e do iPhone, o mais novo primeiro. O centro lê o aviso em foco: origem, título e texto. Primeiro toque num card lê; segundo toque apaga. O último card é "Limpar tudo".
- **Não perturbe:** os avisos do iPhone deixam de aparecer como toast e de vibrar, mas continuam na Central de avisos. O fim do timer continua tocando.
- **Avisos novos:** um ponto vermelho ao lado do relógio do Launcher até abrir a Central de avisos.
- As duas centrais são `ui_ring_menu`: abrem, recolhem e recebem toques como os outros menus. Fecham com ‹, com o gesto oposto ou com deslizar →.
