# 08 — GitHub Actions e operação só pelo iPad

## 1. O pipeline (`.github/workflows/build.yml`)

| Job | Faz | Quando |
|---|---|---|
| `host-tests` | compila e roda `tests/` (DialLink, ASan/UBSan) | todo push / PR |
| `firmware` (matriz) | compila `diag-s3` (S3), `dialcore-diag` (ESP32), `zprobe-c6-usb-test` (C6) no container `espressif/idf:v6.1.1` | todo push / PR |
| `release` | publica o GitHub Release `v<VERSION>` com os binários | push no branch principal (ou tag `v*`) |

Artefatos por firmware: `<nome>.bin` (para OTA), `<nome>-full.bin` (imagem completa a partir de 0x0,
para a primeira gravação), `.elf` (para decodificar crashes), `.flash_args` e `.sha256`.

**Versão:** vem do arquivo `VERSION`. Um push no branch principal compila tudo com
`DIALOS_VERSION=<VERSION>` (aparece na diag, na WebUI e no HELLO do DialLink) e publica o release
`v<VERSION>`. **Para lançar uma versão nova, suba o `VERSION`.** Sem isso, o release existente tem os
arquivos substituídos. Em outros branches, a versão é `0.0.0-dev.<sha>`, e nada é publicado.

Os componentes `espressif/usb`, `usb_host_cdc_acm`, `mdns` e `cjson` vêm do Component Registry
(`main/idf_component.yml`), baixados pelo próprio build no CI.

## 2. Publicar uma atualização só com o iPad

1. Edite o código no app GitHub, em github.dev (Safari), no Working Copy ou peça a um agente na nuvem.
2. Faça o commit na branch → o CI compila e testa. Acompanhe pelo app GitHub (aba Actions).
3. Para lançar, suba o arquivo `VERSION` (por exemplo, `0.2.0`) no mesmo commit. O CI publica o release
   `v0.2.0` com os binários, sem precisar criar tag.
4. No Dial, abra `http://dialos.local` → **"Atualizar do GitHub"**. Pronto.

Se o repositório for **privado**, o passo 4 vira: baixe `dialos-diag-s3.bin` do release (app GitHub
logado) → na WebUI, **toque para escolher** → selecione o arquivo no app Arquivos.

## 3. A primeira gravação (uma única vez, precisa de computador)

O Safari no iPad não tem WebSerial, então não dá para gravar por cabo a partir do iPad. Faça uma vez,
de qualquer computador com Python:

```bash
pip install esptool
```

1. **Backup dos dois chips** (ver `01-hardware.md`, "Backup antes de gravar").
2. ESP32-S3 (orientação do USB-C que enumera `303a:1001`):

```bash
python -m esptool --chip esp32s3 -p /dev/ttyACM0 erase-flash
```

```bash
python -m esptool --chip esp32s3 -p /dev/ttyACM0 -b 921600 write-flash 0x0 dialos-diag-s3-full.bin
```

3. ESP32 clássico (vire o cabo; enumera o CH340 `1a86:7523`). Isso é opcional na primeira sessão, porque a
   diag do S3 já mostra se a fábrica do DialCore responde (bytes `0xBD`):

```bash
python -m esptool --chip esp32 -p /dev/ttyUSB0 erase-flash
```

```bash
python -m esptool --chip esp32 -p /dev/ttyUSB0 -b 921600 write-flash 0x0 dialcore-diag-full.bin
```

Se o S3 não entrar em modo de gravação sozinho, segure BOOT (GPIO0, na sub-placa) ao conectar.

### Atualizar pelo cabo sem perder nada (recuperação)

Se o OTA não andar, grave a versão do release pelo cabo **sem** `erase-flash` e **sem** o `-full.bin`
do S3. O DialOS fica no `ota_0` (0x1A0000); o `factory` (0x20000) é a recuperação. O
`dialos-s3-otadata.bin` manda o bootloader iniciar o `ota_0`. Wi-Fi, token do HA (NVS) e arquivos
ficam intactos.

```bash
python -m esptool --chip esp32s3 -p /dev/ttyACM0 -b 921600 write-flash 0xF000 dialos-s3-otadata.bin 0x1A0000 dialos-s3.bin
```

```bash
python -m esptool --chip esp32 -p /dev/ttyUSB0 -b 921600 write-flash 0x0 dialcore-diag-full.bin
```

O `dialcore-diag-full.bin` apaga só a NVS do DialCore, que não guarda nada do usuário.
O `dialos-s3-otadata.bin` é gerado por `tools/otadata.py` (releases até v0.12.2 não o têm).

### Proteções do OTA (v0.12.3)

- Download do DialOS: 3 tentativas de conexão; falha com "download parado há 30 s" se nada chegar.
- Uma atualização por vez: o DialOS espera a do DialCore e vice-versa; o ZProbe pausa o rádio.
- DialCore: blocos perdidos ou com a fila cheia são reenviados; 10 min é o limite total.
- Tela de atualização sem mudança por 2 min: um toque fecha (a atualização segue por trás).

A partir daí, **o DialOS é atualizado só por OTA**, e o DialCore e o C6 são atualizados pelo DialOS
(níveis 3 e 4, ver `05`).

### Estação de gravação (opcional)

Um container/VM no Proxmox com um hub USB passado para ele, rodando um pequeno serviço web com
`esptool` atrás: o iPad escolhe o release e o chip, e a estação grava pelo cabo. Isso resolve a recuperação
do DialCore (que o S3 não consegue resetar) e as primeiras gravações de placas novas sem precisar do
notebook. Fica para a Fase 2, se a recuperação por cabo virar rotina.

## 4. Builds locais

```bash
cd firmware/diag-s3
idf.py set-target esp32s3 build
```

Sem acesso ao Component Registry (redes restritas), clone `espressif/esp-usb`, `espressif/esp-protocols`
e `espressif/idf-extra-components` (com o submódulo `cjson/cJSON`) e aponte:

```bash
export DIALOS_EXTRA_COMPONENTS="$HOME/esp-usb/host/usb;$HOME/esp-usb/host/class/cdc/usb_host_cdc_acm;$HOME/esp-protocols/components/mdns;$HOME/idf-extra-components/cjson"
```

```bash
IDF_COMPONENT_MANAGER=0 idf.py build
```

Testes de host:

```bash
cmake -S tests -B build/tests && cmake --build build/tests && ctest --test-dir build/tests
```
