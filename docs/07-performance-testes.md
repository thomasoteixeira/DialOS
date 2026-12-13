# 07 — Performance, testes e benchmarks

## 1. Orçamentos (metas)

| Métrica | Meta | Como medir |
|---|---|---|
| Boot até a primeira imagem | < 600 ms | timestamp do `app_main` + splash (log) |
| Boot até o launcher utilizável | < 1,5 s | idem |
| Quadro cheio 360×360 | ≤ 29 ms a 40 MHz, ≤ 15 ms a 80 MHz | `lcd_benchmark()` (página DISPLAY) |
| Latência knob → pixel | < 25 ms p95 | ISR→UI na diag; câmera lenta (240 fps) para o caminho completo |
| Latência toque → reação | < 50 ms p95 | idem |
| Abertura de app (nativo/declarativo) | < 100 / 150 ms | log com timestamps |
| RTT DialLink S3↔DialCore (ping 4 B) | < 2 ms p50, < 5 ms p95 | página LINK (ping) |
| Throughput DialLink UART | ≥ 80 KB/s úteis | stream de teste |
| OTA DialOS (1,35 MB) | < 15 s por Wi-Fi local | WebUI (tempo entre o início e "atualizado") |
| HA: evento → pixel | < 100 ms | timestamp no evento WS vs. flush |
| RAM interna livre em regime | > 60 KB, maior bloco > 32 KB | página SYSTEM / relatório |
| Consumo ocioso (tela apagada) | medir: base para a Fase 4 | multímetro USB / bateria |

Dois limites a lembrar: (1) a PSRAM não alimenta o DMA do display a 80 MHz, por isso as faixas na RAM
interna; (2) a UART de 921600 baud tem teto de ~92 KB/s brutos.

## 2. Pirâmide de testes

| Nível | O quê | Onde | Quando |
|---|---|---|---|
| Host | DialLink: CRC, COBS fuzz, ruído, bit flips, overflow, janela, perda 0–40% e corrupção 0–10% | `tests/` (CMake + ASan/UBSan) | cada push (CI) |
| Host | CLI Python: codec idêntico ao C (`dialink_cli.py selftest`) | PC | cada mudança no framing |
| Build | 3 firmwares compilam com `-Werror` no ESP-IDF v6.1.1 | CI | cada push |
| Bancada | Hardware Diagnostics (Fase 0) | Dial real | cada placa / cada mudança de BSP |
| Bancada | Benchmarks DialLink (ping/echo/stream) | Dial + PC | cada mudança no link |
| Campo | relatório da diag salvo no SD / baixado pela WebUI | uso real | sob demanda |

## 3. Hardware Diagnostics (MVP da Fase 0)

Firmware `firmware/diag-s3`. As páginas mudam com o **knob** (ou com um deslize) e as ações com um **toque**:

| Página | Teste | Critério de PASS |
|---|---|---|
| SUMMARY | resumo de todos os testes | — (toque: salva o relatório no SD) |
| DISPLAY | barras R/G/B/W/Y/C, triângulo de orientação, benchmark | cores corretas, orientação certa, ms/quadro medido |
| INPUT | ponto que segue o knob, ponto sob o dedo, contadores, latência p50/p95 | 1 volta nos dois sentidos + toque registrado |
| HAPTIC | ID do DRV2605L, diagnóstico, autocalibração LRA, efeitos | ID = 7, diag OK, efeito sentido |
| POWER | trilho "5V"/VBAT | na bateria: 3,3–4,25 V; no USB: WARN (bateria invisível) |
| SD | montagem 4-bit 40 MHz, 4 MB de escrita/leitura | monta e mede (MB/s) |
| LINK | pinos detectados, bytes, `0xBD` da fábrica, HELLO/versão do DialCore, knob2, ping, tom | HELLO recebido + knob2 conta + tom audível |
| USB | USB Host + C6 (`c6-probe` do Cardputer ou o firmware de teste) | linhas `H` com 0 checksums ruins, ou HELLO + stream sem lacunas |
| NET | Wi-Fi/AP, IP, RSSI, URL da WebUI | conectado ou AP de pé |
| SYSTEM | flash, PSRAM, heap, partição atual, uptime | 16 MB + 8 MB |

O relatório (texto) inclui tudo isso, mais o log de detecção (pinos da UART, enable do háptico, status
do DRV2605L), e é a evidência usada para atualizar `01-hardware.md`.

## 4. Benchmarks DialLink

Com o C6 no PC (o mais simples para começar):

```bash
python tools/dialink_cli.py -p /dev/ttyACM0 ping -n 1000
python tools/dialink_cli.py -p /dev/ttyACM0 echo -n 200 --len 1024
python tools/dialink_cli.py -p /dev/ttyACM0 stream --len 1024 --count 5000
python tools/dialink_cli.py -p /dev/ttyACM0 stream --len 256 --count 5000 --reliable
python tools/dialink_cli.py -p /dev/ttyACM0 counters
```

Registre min/p50/p95/max de RTT, KB/s, lacunas, corrupção e retransmissões. Repita **no Dial** (páginas
LINK e USB), que é o que vale para o produto.

## 5. Método para medições comparáveis

- Anote sempre: commit/versão (aparece na diag), `DIAG_LCD_PCLK_MHZ`, alimentação (USB ou bateria) e
  temperatura ambiente aproximada.
- Faça 3 execuções e reporte a mediana. Para latências, use p50/p95 com pelo menos 200 amostras.
- Uma mudança de performance só é aceita com antes/depois medidos na mesma placa.
- Guarde os relatórios em `bench/AAAA-MM-DD-<tema>.md` (Fase 1).
