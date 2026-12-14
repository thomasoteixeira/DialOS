# 05 — Armazenamento, OTA e multiboot

## 1. Tabela de partições do S3 (16 MB)

Arquivo: `partitions/dialos-s3-16MB.csv`

| Partição | Tipo | Offset | Tamanho | Papel |
|---|---|---|---|---|
| nvs | data/nvs | 0x9000 | 24 KB | configurações gerais (não secretas) |
| otadata | data/ota | 0xF000 | 8 KB | slot de boot + estado de rollback |
| phy_init | data/phy | 0x11000 | 4 KB | calibração RF |
| nvs_sec | data/nvs | 0x12000 | 56 KB | reservada (era para credenciais cifradas; o dono decidiu não cifrar o chip, dez/2026) |
| factory | app/factory | 0x20000 | 1,5 MB | **recuperação**: a diag/recovery que nunca é sobrescrita por OTA |
| ota_0 | app/ota_0 | 0x1A0000 | 5 MB | DialOS A |
| ota_1 | app/ota_1 | 0x6A0000 | 5 MB | DialOS B |
| guest | app/test | 0xBA0000 | 3 MB | slot de multiboot (firmware convidado) |
| coredump | data/coredump | 0xEA0000 | 64 KB | crash dump para o relatório |
| sysfs | data/littlefs | 0xEB0000 | 1,3 MB | pacotes de apps, cues, temas, cache |

Hoje a diag ocupa 1,35 MB (14% livre no `factory`). Na Fase 1, o `factory` passa a conter um
**recovery** enxuto (Wi-Fi + OTA web + diag mínima, meta < 1 MB), e a diag completa vira um app do DialOS.

## 2. DialCore (4 MB)

| Partição | Offset | Tamanho | Papel |
|---|---|---|---|
| nvs | 0x9000 | 20 KB | |
| otadata | 0xE000 | 8 KB | |
| phy_init | 0x10000 | 4 KB | |
| ota_0 / ota_1 | 0x20000 / 0x1E0000 | 1,75 MB cada | A/B; imagem atual ~240 KB |
| cues | 0x3A0000 | 320 KB | sons curtos (PCM/ADPCM) tocados por `AUDIO_CUE` |
| coredump | 0x3F0000 | 64 KB | |

O DialCore **não tem factory**. Como o S3 não consegue colocá-lo em bootloader, a segurança vem do
A/B com rollback e da confirmação pelo S3. O último recurso é o cabo invertido + computador.

## 3. Armazenamento e credenciais

| Onde | O que | Proteção |
|---|---|---|
| `nvs` | senhas Wi-Fi, tokens HA (namespace `ha`), hash do PIN (`sec`), preferências | sem cifra: **decisão do dono, dez/2026** (nada de eFuse/flash encryption). Segredos nunca vão para o SD, a release ou de volta à WebUI; quem tiver a placa e um cabo consegue ler a flash |
| `sysfs` | apps instalados (LittleFS) | sha256 conferido contra o índice da release; sem assinatura (decisão) |
| microSD | relatórios, logs, origem de pacotes, `wifi.txt` de bootstrap | **nada secreto permanece no SD** |

**Bootstrap pelo SD:** `/sdcard/dialos/wifi.txt` (linha 1 = SSID, linha 2 = senha) é lido uma vez, copiado para o
NVS e **apagado do cartão** (Fase 1; a diag da Fase 0 só lê o arquivo). Tokens HA entram pela WebUI
(HTTPS local na Fase 2) ou pelo mesmo mecanismo de arquivo de uso único.

## 4. Os quatro níveis de atualização

| Nível | O que muda | Mecanismo | Reboot | Rollback |
|---|---|---|---|---|
| 1 | Apps declarativos, temas, cues | upload/URL → `sysfs` | não | a versão anterior fica guardada até a nova abrir com sucesso |
| 2 | Firmware DialOS (S3) | OTA A/B (`ota_0`/`ota_1`) | sim | automático pelo bootloader |
| 3 | Firmware DialCore | o S3 envia por DialLink OTA | só o DialCore | A/B + `OTA_CONFIRM` do S3 |
| 4 | Firmware do C6 (ZProbe) | o S3 grava pelo USB Host (esp-serial-flasher via CDC) ou via DialLink OTA | só o C6 | A/B no C6 |

Todos podem ser disparados pela WebUI no iPad. Os níveis 3 e 4 usam binários que o S3 baixa do GitHub
Releases e repassa.

**Nível 3 (v0.3.0):** o S3 baixa `dialcore-diag.bin` inteiro para a PSRAM, confere (imagem ESP,
chip ESP32, projeto `dialcore*`, tamanho do slot), calcula o SHA-256 e envia por DialLink:
`OTA_BEGIN {tamanho, sha256, versão}` → `OTA_DATA {offset, 1020 bytes}` (um por vez, cada um com
`RESULT`) → `OTA_END`. O DialCore grava numa task própria (a UART nunca trava em apagamento de
flash), confere o SHA-256 e a imagem, troca de slot e reinicia. A imagem nova só fica se o DialOS
mandar `OTA_CONFIRM` (logo após o HELLO); sem isso em 60 s ela volta sozinha. Dispara pelo app
DialCore no Dial (botão ⤓) ou pelo cartão DialCore na WebUI (GitHub ou upload de `.bin`).
A primeira versão com OTA (0.3.0) precisa ser gravada uma vez por USB; a 0.1.0 responde "unsupported".

## 5. OTA do DialOS: como funciona hoje (Fase 0)

Requisito do usuário: *"OTA desde sempre. Tem que ser LINDO, FÁCIL, Rápido e funcional."*

**Como usar no iPad:**

1. O Dial liga e conecta ao Wi-Fi (credenciais no NVS → Kconfig → `wifi.txt` no SD). Sem rede em
   20 s, ele abre o AP `DialOS-XXXX`, com uma senha aleatória de 8 dígitos **mostrada na tela**, em
   `192.168.4.1`.
2. No Safari, abra `http://dialos.local` (mDNS) ou o IP mostrado na página NET.
3. Escolha uma das opções:
   - **Arraste ou toque** e escolha o `dialos-diag-s3.bin` (baixado do GitHub no app Arquivos); ou
   - **"Atualizar do GitHub"**, que baixa `releases/latest/download/dialos-diag-s3.bin` direto no Dial
     (HTTPS com o bundle de certificados da Espressif).
4. Um anel de progresso no iPad **e** no próprio Dial mostra a gravação. Ao final, o Dial reinicia,
   e a página detecta sozinha a nova versão e mostra "atualizado".

**Segurança e robustez no Dial:**

- **Antes de gravar**, o cabeçalho é verificado: magic `0xE9`, chip = ESP32-S3, nome do projeto com
  prefixo `dialos`. Um arquivo errado é recusado no primeiro bloco, não no fim.
- Gravação sequencial (`OTA_WITH_SEQUENTIAL_WRITES`): apaga e grava enquanto recebe, sem esperar o
  arquivo inteiro.
- Validação da imagem (`esp_ota_end`: SHA-256 do app) antes de trocar o boot.
- **Rollback automático:** a nova imagem sobe como `PENDING_VERIFY`. A função
  `ota_confirm_if_healthy()` só a marca como válida se o display passou no autoteste **e** o servidor HTTP
  está de pé **e** há Wi-Fi (STA ou AP). Caso contrário, ela volta para a imagem anterior. Um travamento
  antes disso também volta (o bootloader conta a tentativa e o watchdog do bootloader está ligado).
- O botão **"Voltar à versão anterior"** fica disponível sempre que existe uma imagem anterior válida.

Velocidade esperada: ~1,35 MB em 6 a 12 s por Wi-Fi local (o limite é a escrita da flash, ~150–250 KB/s
com apagamento). Isso será medido na bancada e registrado em `07`.

**Repositório privado:** "Atualizar do GitHub" usa uma URL pública. Se o repositório for privado, o Dial não
consegue baixar sem token (e não vamos guardar um PAT no Dial). Nesse caso, baixe o `.bin` no iPad (app
GitHub/Safari logado) e use o upload, que dá o mesmo resultado.

## 6. Multiboot

Objetivo: rodar um firmware de terceiros (por exemplo, uma demo ou um firmware experimental) sem perder o
DialOS e voltar com um gesto.

Design (Fase 3, depende de validar o bootloader customizado):

1. O DialOS grava o convidado no slot `guest` (app/test) e escreve um "magic" de **boot-once** na RTC RAM.
2. Um **hook no bootloader** (`bootloader_components/`) lê o magic: se presente, apaga-o e inicia o `guest`.
   Assim, o próximo reset volta ao DialOS, mesmo que o convidado não saiba nada sobre o DialOS.
3. **Girar o knob durante o boot** (GPIO7/8 lidos no bootloader) força o DialOS, o que ajuda se o convidado
   escrever o próprio otadata.
4. Limitações conhecidas:
   - O convidado precisa ser linkado para rodar a partir de qualquer offset de app (todo app ESP-IDF é).
   - Um convidado com tabela de partições diferente pode corromper o `sysfs` se escrever na flash.
   - O **bootloader não é atualizável por OTA**: o hook precisa estar certo na primeira gravação.
   - Com Secure Boot, o convidado teria que ser assinado pela nossa chave, o que contraria o objetivo.
     Por isso, **sem Secure Boot**; usamos apenas *signed apps* para o DialOS.

## 7. Assinatura (Fase 1)

- `CONFIG_SECURE_SIGNED_APPS_NO_SECURE_BOOT` + `CONFIG_SECURE_SIGNED_ON_UPDATE_NO_SECURE_BOOT`: o OTA só
  aceita imagens assinadas (ECDSA P-256/RSA-3072) pela chave do projeto. A chave privada fica num
  **secret do GitHub Actions**, nunca no repositório.
- Os pacotes `.dpk` usam Ed25519, e a chave pública fica no firmware.
- Na Fase 0, a verificação de cabeçalho + o rollback são a proteção. A WebUI só é acessível na rede
  local ou no AP com senha.
