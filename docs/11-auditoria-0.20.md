# Auditoria técnica (handoff 0.20.0 / zigbee-probe 0.8.0): situação por item

Confronto com o HEAD de 18/12/2026 (DialOS v0.21.0, zigbee-probe v0.9.0). Prioridade do Thomas:
**medição do ZProbe primeiro** (está em Araruama). Nada aqui foi validado em hardware.

Legenda: **corrigido** (mudou no código desta rodada) · **confirmado** (o problema existe, ainda aberto) ·
**a confirmar** (não li o código o bastante para afirmar) · **decisão** (mexe em política do Thomas: propor antes).

## Medição (feito nesta rodada)

| ID | Situação | Evidência |
|---|---|---|
| Z01 | **corrigido** | `zp_walk_quality` (core) e `walkQuality` (Cardputer): inválida = sem nota; parcial marcada; colunas `quality,quality_why`; testes de host novos em `tests/zprobe` |
| D15 | **corrigido** | ZProbe → Link virou tela de checagem (perda 10 s, heartbeat, canal, Wi-Fi); resultado inválido não grava nota e volta ao ponto |
| Z02 | **parcial** | aviso quando antes e depois usam transportes diferentes (cabo × ESP-NOW/Dial). Unificar o método (mesma estatística nos dois) fica para depois |
| Z04 | **parcial** | Dial: "ar" → "canal ocupado". Cardputer mantém "ar" |
| Z06 | **parcial** | converter expõe `candidate_score_ready` (10 min ligado e com ping) e `firmware`; expiração fica com o `availability` do Z2M |
| Router "preso na 0.6" | **corrigido** | os binários da 0.8.0 estavam certos (`OK,BOOT ZigRouter 0.8.0`); o Z2M só lê o `swBuildId` na entrevista. ZigRouter 0.9.0 reporta a versão e o converter atualiza o Firmware build |
| Z09 | **parcial** | migração do `walk_summary.csv` por `.tmp` + `.bak`; as demais gravações seguem por append |
| Z03, Z05 | **a confirmar** | método A/B e testes de parser/fuzz no Cardputer (o core do Dial já tem testes de host) |

## Outros itens

| ID | Situação | Evidência |
|---|---|---|
| D02 | **corrigido** | `h_ha_set` usava `h` depois do `cJSON_Delete(j)`; agora copia `house` antes |
| D11 | **corrigido em parte** | `notif_list` lia o NVS (`settings_get_u8`) dentro da seção crítica na 1ª chamada; agora lê antes. `notif_act` ainda remove mesmo se o envio falhar (confirmado, aberto) |
| D13 | **corrigido** | WebUI: "atualizado" só depois de o Dial reiniciar (uptime) **e** estar na versão esperada; versão diferente = "não atualizou" |
| Mesa Apps "troca mas não confirma" | **corrigido (provável causa)** | DialCore descartava em silêncio o relatório do teclado quando faltava mbuf (AMS/ANCS na mesma conexão): o ⌘ ficava preso. Agora reenvia o último estado a cada 20 ms por até 1 s |
| D01 | **decisão** | WebUI sem autenticação na LAN; propor PIN/token antes de mudar |
| D03, D04, D05, D06, D07, D08, D09 | **a confirmar** | Casa 2 (veio de outra sessão); próxima rodada |
| D10, D12 | **a confirmar** | parser ANCS/AMS no DialCore |
| D14 | **a confirmar** | `apps.c` instalação não transacional |
| D16, D17, D18 | **a confirmar** | UX (anel, Timer, toasts, métricas) |
| Z07 | **decisão** | OTA do Cardputer com `setInsecure` + hash da mesma origem; assinatura foi recusada pelo Thomas — propor só fixar a CA do GitHub |
| Z08 | **decisão** | autenticação do ESP-NOW |
| Z10 | **a confirmar** | dados da casa no repo público (`devices.csv`, CLAUDE.md) |
| Z11 | aberto | core compartilhado (plano já no CLAUDE.md do zigbee-probe, não passa à frente da v0.8) |
