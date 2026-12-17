# nxdeck

Homebrew de DJ nativo para Nintendo Switch (Atmosphère/homebrew), inspirado nas ideias do Mixxx e do BiteDJ, mas com arquitetura e interface próprias — sem Qt e sem Linux.

Construído em C++17 com **SDL2 + libnx + FFmpeg** (toolchain devkitPro/devkitA64).

> **Status:** esqueleto inicial em desenvolvimento. O motor de áudio (decodificação, decks, mixer, crossfader, EQ, pitch, BPM) já está implementado em `source/`; a interface SDL2 e o `main.cpp` ainda estão sendo escritos, portanto o projeto ainda não gera o `.nro`.

## Por que não portar o Mixxx inteiro?

O Mixxx é C++20 + Qt 6 (Widgets, QML/Quick, Multimedia, SQL, etc.) e não existe Qt 6 para Horizon/libnx. Em vez de tentar recriar toda essa complexidade, o nxdeck:

- reaproveita **conceitos e algoritmos** de DJ (não código do Mixxx);
- estuda o **BiteDJ** (fork do Mixxx para equipamentos touchscreen embarcados) como referência de produto;
- mantém o núcleo de áudio separado da UI, para poder evoluir a saída de áudio (SDL2 hoje, `audren` do libnx no futuro).

## Arquitetura

| Arquivo | Responsabilidade |
|---|---|
| `source/util.*` | Base no SD (`sdmc:/switch/nxdeck`), log, varredura recursiva de músicas, formatação de tempo |
| `source/mixer_dsp.h` | Biquads RBJ (low shelf / peaking / high shelf), crossfader de potência constante, soft clip |
| `source/track.*` | Decodificação FFmpeg → PCM estéreo S16 48 kHz em memória (máx. 20 min), waveform RMS (total + graves) e estimativa de BPM por autocorrelação de onsets |
| `source/deck.*` | Transporte (play/pause/cue/seek/loop de 4 tempos), pitch por reamostragem (estilo vitrola), EQ de 3 bandas com suavização, volume e VU meter |
| `source/audio_engine.*` | Mixer de 2 decks + crossfader + volume master, renderizado no callback de áudio do SDL2 |
| `source/font8x8.h` | Fonte bitmap 8x8 (ASCII), domínio público |

Ideias de design:

- **PCM em memória** em vez de streaming: o callback de áudio fica simples e sem underruns, o seek é exato e dá para calcular waveform/BPM no carregamento. O custo é memória (~192 KB/s por faixa).
- **Pitch = taxa de leitura** com interpolação linear (muda tom e tempo juntos, como vitrola). Keylock/time-stretch fica para depois.
- **EQ** usa biquads RBJ com low shelf em 140 Hz, peaking em 1 kHz (Q 0,9) e high shelf em 4 kHz, com rampa suave de ganho para evitar cliques.
- **BPM** é uma estimativa; a UI terá botões HALF/DOUBLE BPM para corrigir e SYNC para igualar o BPM entre os decks.

## Build

Requisitos: devkitPro com `devkitA64`, `libnx`, `switch-sdl2`, `switch-ffmpeg` (portlibs).

```bash
export DEVKITPRO=/opt/devkitpro
export DEVKITARM=/opt/devkitpro/devkitARM
export DEVKITA64=/opt/devkitpro/devkitA64
export PATH=$DEVKITPRO/tools/bin:$DEVKITPRO/devkitA64/bin:$DEVKITPRO/portlibs/switch/bin:$PATH
cd nxdeck
make -j4
```

O resultado será `nxdeck.nro`. Copie para o SD em `sdmc:/switch/nxdeck/` (ou envie com `nxlink -s nxdeck.nro`).

> Observação: no Windows, use o bash do MSYS2 em `C:\devkitPro\msys2\usr\bin\bash.exe -lc "..."` com as variáveis acima.

## Músicas

Coloque os arquivos em:

```
sdmc:/switch/nxdeck/music/
```

Subpastas são varridas recursivamente. A lista inicial de extensões é `.mp3`, `.flac`, `.wav`, `.ogg`, `.oga`, `.opus`, `.m4a`, `.aac`, `.aiff`, `.aif` (os formatos realmente suportados dependem dos decoders habilitados no build do FFmpeg do devkitPro).

O log fica em `sdmc:/switch/nxdeck/nxdeck.log`.

## Roteiro

1. **POC do motor de áudio** — decodificação, 2 decks, crossfader, volume, EQ 3 bandas, pitch, BPM/sync, hot cues, loops (em andamento).
2. **UI SDL2 responsiva** — modo portátil (touch, dois decks simplificados, biblioteca em overlay) e modo TV (mesa completa: decks, mixer, crossfader, biblioteca), com navegação por Joy-Con/Pro Controller.
3. **Investigação do Audio Renderer do libnx** — verificar sinks/mixers para tentar cue independente (fones vs. HDMI/Bluetooth) com um NRO de diagnóstico.
4. **Evolução** — keylock (time-stretch), efeitos, waveform detalhada, análise de BPM/beatgrid melhor, metadados (tags), cache de biblioteca.

## Licença

GNU General Public License v2.0 — veja [LICENSE](LICENSE).

"Mixxx" é marca registrada de seus respectivos donos; o nxdeck não é afiliado nem endossado pelo projeto Mixxx. BiteDJ e Mixxx são citados apenas como referências de estudo. A fonte `font8x8.h` é de domínio público (Daniel Hepper / Marcel Sondaar).
