# 04 — Runtime declarativo (especificação v0)

Objetivo: criar e alterar apps **sem recompilar o firmware**, pelo iPad (editando arquivos no GitHub),
sem abrir mão de performance ou de segurança.

## 1. O que é (e o que não é)

- Um app declarativo é um **pacote** (`.dpk`, um zip com um manifesto e telas em JSON) interpretado pelo
  app nativo `runtime`, que monta widgets LVGL.
- Ele **não tem scripting de uso geral**: sem laços, sem funções do usuário, sem acesso livre à rede.
  Ele tem bindings, expressões limitadas e **ações nomeadas** fornecidas pelas engines.
- Os dados vêm de **fontes** expostas pelas engines (`ha`, `zprobe`, `sys`, `link`…). O pacote
  declara de quais precisa, e o runtime nega o resto.
- **Credenciais nunca aparecem no pacote.** O pacote referencia uma *conta* (`account: "ha-araruama"`), e
  o token vive no NVS cifrado (ver `05`).

Quando usar um app nativo: quando houver lógica com estado, protocolos novos, desenho customizado a
mais de 30 fps ou processamento de stream. Exemplos: o ZProbe sniffer e o Survey são nativos. Painéis
HA, controles, status e menus são declarativos.

## 1b. O que já roda (v0.8.0)

O formato completo abaixo (zip, várias telas em arquivos, assets, assinatura) é o alvo. A **v0**, já no
firmware, é o subconjunto que resolve painéis HA:

- **Um JSON por app** (`apps/<id>/app.json`): manifesto e `screens` no mesmo arquivo, até 64 KB.
  Validado pelo CI (`tools/pack_apps.py`, esquema `schemas/dialos.app-0.json`); pastas com `_` (como
  `apps/_exemplo`) são só exemplo e não vão para a release.
- **Layout `list`**, widgets `text`, `status`, `toggle`, `button`, `dial` (anel no knob, enviado 400 ms
  depois de parar). Binding `ha:<entidade>.state` ou `ha:<entidade>.attr.<nome>` (atributos conhecidos:
  `brightness`, `current_position`, `percentage`, `current_temperature`, `temperature`, `volume_level`),
  com `unit`, `round` e `map`.
- **Ações:** `{"goto": tela}`, `{"action":"ha.toggle","entity":…}`, `{"action":"ha.call","service":"d.s",
  "entity":…,"data":{…}}`. Toda chamada é conferida contra `permissions` (`ha.call:light.*`).
  Alarme, fechaduras e portões **não** são operáveis por pacote na v0: ficam no app Casa, atrás do PIN.
- **Distribuição:** o CI publica `apps-index.json` + `app-<id>.json` (com sha256) na release; o Dial busca
  ~15 s depois do Wi-Fi subir (e pelo botão "Buscar no GitHub" em dialos.local), confere o sha256 e grava
  em `/sys/apps/gh` (LittleFS, partição `sysfs`). Um app que sai do índice é removido.
- **Painel privado:** o repositório é público, então nomes de entidades da casa ficam visíveis se o
  pacote estiver em `apps/`. Para não expor, envie o JSON pelo cartão **Apps** de dialos.local: fica só
  no Dial (`/sys/apps/up`) e vence o do GitHub com o mesmo id.
- **Entidades:** o motor HA assina as do painel Casa **mais** as citadas pelos pacotes da mesma casa
  (até 40 por casa); o app Casa continua mostrando só as suas.
- **Ainda não:** assinatura Ed25519 (precisa de um segredo no CI), assets, layouts `ring`/`grid`/`focus`,
  filtros e `visible_if`, cache binário.

## 2. Estrutura do pacote

```
ha-araruama.dpk
├── manifest.json
├── screens/
│   ├── home.json
│   └── alarm.json
└── assets/           (opcional: ícones PNG 1/4/8 bpp, ≤ 64 KB no total na v0)
```

### manifest.json

```json
{
  "schema": "dialos.app/0",
  "id": "ha-araruama",
  "name": "Casa Araruama",
  "version": "1.2.0",
  "engine": "ha",
  "engine_min": "1.0",
  "account": "ha-araruama",
  "permissions": ["ha.read", "ha.call:light.*", "ha.call:cover.*", "ha.call.secure:alarm_control_panel.*"],
  "entry": "home",
  "icon": "assets/house.png",
  "accent": "#40A0FF"
}
```

- `permissions` é a lista de ações que o pacote pode disparar. O runtime a valida **antes** de montar a
  tela, e o launcher a mostra na instalação.
- `ha.call.secure:*` exige confirmação no Dial e PIN (§5).

## 3. Telas e widgets

```json
{
  "id": "home",
  "layout": "ring",
  "items": [
    { "type": "toggle", "label": "Sala", "bind": "ha:light.sala.state",
      "on_tap": { "action": "ha.toggle", "entity": "light.sala" } },
    { "type": "dial", "label": "Ar", "bind": "ha:climate.quarto.attr.temperature",
      "min": 17, "max": 28, "step": 0.5, "unit": "°C",
      "on_change": { "action": "ha.call", "service": "climate.set_temperature",
                     "entity": "climate.quarto", "data": { "temperature": "$value" },
                     "debounce_ms": 400 } },
    { "type": "status", "label": "Alarme", "bind": "ha:alarm_control_panel.casa.state",
      "map": { "armed_away": "Armado", "disarmed": "Desarmado", "*": "$raw" },
      "on_tap": { "goto": "alarm" } }
  ]
}
```

### Layouts (v0)

| Layout | Uso | Knob |
|---|---|---|
| `ring` | itens ao redor do círculo, o foco segue o knob | move o foco |
| `list` | lista vertical com rolagem (> 6 itens) | rola |
| `focus` | um único controle grande (dial, cena) | ajusta o valor |
| `grid` | 2×2 / 3×3 de botões | move o foco |

### Widgets (v0)

`label`, `status`, `toggle`, `button`, `dial` (valor contínuo no knob), `slider`, `select`
(lista de opções no knob), `gauge`, `sparkline` (histórico curto), `image`, `confirm`
(tela de confirmação). Todos são compostos de primitivas LVGL pré-estilizadas pelo tema do sistema: o
pacote não define fontes nem tamanhos em pixels, o que garante legibilidade no display redondo.

## 4. Bindings e expressões

- **Binding:** `fonte:caminho`, por exemplo `ha:light.sala.state`, `ha:sensor.temp.state|round(1)`,
  `sys:battery.mv`, `link:dialcore.alive`.
- **Filtros** (sem efeitos colaterais): `round(n)`, `fmt("%.1f °C")`, `map{...}`, `default(x)`,
  `ago` (tempo relativo), `upper`, `clamp(a,b)`.
- **Condições** (`visible_if`, `style_if`): comparações simples, como
  `{"visible_if": "ha:binary_sensor.porta.state == 'on'"}`. Não há aritmética encadeada nem chamadas.
- O runtime assina **somente** as entidades citadas na tela visível. A engine HA traduz isso em
  `subscribe_entities` filtrado, o que poupa RAM e Wi-Fi.

## 5. Ações e segurança

| Ação | Efeito | Proteção |
|---|---|---|
| `goto` / `back` | navegação | — |
| `ha.toggle`, `ha.call` | chamada de serviço HA | `permissions` do manifesto |
| `ha.call.secure` | alarme, fechaduras, portões | tela `confirm` + **PIN no knob**; 3 erros = bloqueio de 5 min |
| `haptic`, `cue` | feedback háptico / som (DialCore) | — |
| `link.send` | mensagem a um par DialLink | lista branca de tipos por engine |

Regras de segurança:

1. O token HA pertence a um **usuário HA dedicado e limitado** (não administrador), revogável no HA.
2. O PIN é verificado no Dial (hash + sal no NVS cifrado) **e**, quando o HA suporta, também enviado
   como `code` ao `alarm_control_panel`. Ou seja, há dupla verificação.
3. Um pacote nunca lê credenciais, URLs de conta nem respostas brutas da API. Ele só lê os valores
   de entidades que cita.

## 6. Ciclo de vida, validação e distribuição

- **Validação no CI:** um JSON Schema (`schemas/dialos.app-0.json`, Fase 2) + um linter que confere
  as entidades citadas contra uma exportação do HA (opcional). O CI empacota e **assina** o `.dpk`
  (Ed25519), e o Dial rejeita pacotes sem assinatura válida.
- **Instalação:** pela WebUI (`/api/apps`, upload), via OTA de pacotes a partir do GitHub Releases ou
  por cópia no SD em `/sdcard/dialos/apps/` (instalado no próximo boot, depois de verificada a assinatura).
- **Armazenamento:** os pacotes instalados ficam na partição `sysfs` (LittleFS). O SD é só origem.
- **Atualização:** nível 1 de OTA, sem reboot. O runtime recarrega a tela, se ela estiver aberta.

## 7. Performance: orçamento do runtime

| Métrica | Meta |
|---|---|
| Abrir um app declarativo (do toque ao primeiro quadro) | < 150 ms |
| Trocar de tela dentro do app | < 80 ms |
| Mudança de estado HA → pixel | < 100 ms depois de o evento chegar no WebSocket |
| RAM por tela montada | < 48 KB interna + < 256 KB PSRAM |
| Parse do pacote | em PSRAM, uma vez por instalação; cache binário (CBOR) gerado na instalação |

O JSON é o formato de autoria. Na instalação, o Dial compila o pacote para uma árvore binária compacta
(CBOR com strings internadas), e a abertura só lê esse cache.
