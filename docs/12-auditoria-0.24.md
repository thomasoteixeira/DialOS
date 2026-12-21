# 12 — Reauditoria v0.24.0: status

Itens D01–D25 da reauditoria de 20/12/2026 (HEAD `8bf2aa1`). Status pela evidência: **corrigido no
código** (falta teste físico quando depende de hardware), **parcial**, **aberto** ou **não faremos**.

## Plano aprovado

| Versão | Itens |
|---|---|
| v0.24.1 | D19, D23, D24, D21, D01 (token), D13, D14, D16 (inércia), D17 (toast, silenciar), D06 |
| v0.25 | D05, D04, D03, D22, D09 (Casa confiável) |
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
