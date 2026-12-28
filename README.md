# nxdeck

Homebrew de DJ nativo para Nintendo Switch (Atmosphère/homebrew), inspirado nas ideias do Mixxx e do BiteDJ, mas com arquitetura e interface próprias — sem Qt e sem Linux.

Construído em C++17 com **SDL2 + libnx + FFmpeg** (toolchain devkitPro/devkitA64).

> **Status:** MVP funcional — compila, gera `nxdeck.nro` e foi testado em Switch real e no emulador Fritchii (modo TV e modo portátil). Inclui motor de áudio (decodificação FFmpeg assíncrona, 2 decks, crossfader, volume, EQ de 3 bandas, pitch, BPM/sync, cue, loop de 4 tempos, pratos virtuais com scratch) e interface SDL2 com layout para TV (mesa completa) e modo portátil (touch, decks simplificados, biblioteca e EQ em overlays).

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
| `source/track.*` | Caminho LOCAL legado: decodificação FFmpeg para PCM estéreo S16 48 kHz em memória (máx. 20 min), waveform RMS e estimativa de BPM |
| `source/track_stream.*` | Caminho STREAM: decodificação FFmpeg incremental de arquivos locais para PCM estéreo S16 48 kHz, sem carregar a faixa inteira |
| `source/track_session.*` | Worker de decodificação por deck, cancelamento, metadados e ciclo de vida fora do callback |
| `source/pcm_stream_buffer.h` | Ring SPSC limitado a aproximadamente 2,73 s de PCM por deck; silêncio e contador em underrun |
| `source/audio_command.h` / `source/session_registry.h` | Comandos fixos com geração e tabela de sessões com confirmação antes da liberação de memória |
| `source/stream_deck_renderer.h` | Consumidor de áudio incremental com reamostragem e EQ de 3 bandas |
| `source/deck.*` | Transporte (play/pause/cue/seek/loop de 4 tempos), prato virtual com scratch (segurar/mover e soltar), pitch por reamostragem (estilo vitrola), EQ de 3 bandas com suavização, volume e VU meter |
| `source/audio_engine.*` | Mixer de 2 decks + crossfader + volume master, renderizado no callback de áudio do SDL2 |
| `source/ui.*` | Interface SDL2 1280x720 (modo TV e modo portátil), entrada por toque/Joy-Con/mouse, biblioteca, overlays de EQ, pratos virtuais e carregamento assíncrono de faixas (thread de decode com cancelamento). O texto é renderizado por texturas geradas a partir do bitmap 8x8 (`font8x8.h`) |
| `source/main.cpp` | Ponto de entrada |
| `source/font8x8.h` | Fonte bitmap 8x8 (ASCII), domínio público |

Ideias de design:

- **Dois caminhos de leitura:** LOCAL mantém o PCM completo para waveform/BPM e seek preciso; STREAM usa decoder incremental e buffer limitado (~512 KiB por deck), reduzindo a memória independente da duração da faixa. O renderer STREAM já passa pelo callback real do AudioEngine, mas o fallback LOCAL ainda usa o caminho antigo com mutex.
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

> **Importante (caminho com espaços):** o Makefile padrão do devkitPro não lida bem com espaços no caminho do projeto. Se o projeto estiver em uma pasta como `Projeto Padrão`, mapeie uma letra de drive antes de compilar (no Windows):
>
> ```powershell
> subst D: "C:\Users\dias\Documents\Projeto Padrão"
> ```
>
> e no bash do MSYS2 use `cd /d/nxdeck && make -j4`. Para remover o mapeamento depois: `subst D: /D`.

Para limpar: `make clean`.

## Músicas

Coloque os arquivos em:

```
sdmc:/switch/nxdeck/music/
```

Subpastas são varridas recursivamente. A lista inicial de extensões é `.mp3`, `.flac`, `.wav`, `.ogg`, `.oga`, `.opus`, `.m4a`, `.aac`, `.aiff`, `.aif` (sem diferenciar maiúsculas/minúsculas; os formatos realmente suportados dependem dos decoders habilitados no build do FFmpeg do devkitPro). Além de `sdmc:/switch/nxdeck/music/`, o scan aceita pastas alternativas comuns (`sdmc:/switch/nxdeck/`, `sdmc:/switch/music/`, `sdmc:/nxdeck/music/`, `sdmc:/nxdeck/`, `sdmc:/music/`).

O log fica em `sdmc:/switch/nxdeck/nxdeck.log`.

### Modo STREAM incremental (preview)

Use o botão `STREAM/LOCAL` na barra superior, ou clique nos dois sticks juntos no controle, para escolher como as próximas faixas serão carregadas. A biblioteca continua sendo a mesma: em LOCAL, a faixa inteira é decodificada para memória; em STREAM, o FFmpeg alimenta um ring PCM limitado em segundo plano. O botão PLAY só é aceito depois de aproximadamente 85 ms de pré-buffer (ou quando uma faixa curta já terminou de decodificar).

No modo STREAM estão disponíveis Play/Pause, pitch, volume, EQ de 3 bandas e crossfader. A tela mostra título, tempo, estado do decoder e ocupação do buffer. CUE/seek, loop, scratch, BPM sync e waveform detalhada ficam desativados nesse modo até a implementação dos comandos de transporte e da análise incremental. O modo LOCAL mantém os controles completos já existentes.

O stream atual trabalha com arquivos locais. Navidrome/OpenSubsonic e URLs HTTP(S) autorizadas continuam como próximas fontes planejadas; Spotify e YouTube Music não são capturados nem extraídos para os decks.

### Arquivos para teste

- `nxdeck.nro` (gerado na raiz do projeto) → copie para `sdmc:/switch/nxdeck/nxdeck.nro` e abra pelo hbmenu (preferencialmente via title override, segurando R no álbum, para ter mais memória e acesso completo ao áudio). Também é possível enviar por rede com `nxlink -s nxdeck.nro`.
- Músicas de teste (MP3/WAV/FLAC/OGG...) → `sdmc:/switch/nxdeck/music/`.
- `sdmc:/switch/nxdeck/nxdeck.log` → log de inicialização, carregamento de faixas e erros.

### Controles

Toque/mouse: todos os botões e sliders da tela. No modo portátil, `LIBRARY` e `EQ` abrem os overlays. **Pratos virtuais:** arraste o disco de um deck com o dedo/mouse para fazer scratch (um giro completo = 1,8 s de áudio); solte para retomar do ponto em que parou. Arrastar funciona mesmo com o deck pausado, e o som do scratch sai na hora.

O carregamento das faixas roda em segundo plano (thread separada): a interface continua responsiva e mostra `LOADING: <faixa>` na barra superior. Pedir outra faixa para o mesmo deck cancela a carga anterior.

Controle (Joy-Con/Pro Controller):

| Botão | Ação |
|---|---|
| A / X | Carregar faixa selecionada no Deck A / Deck B |
| L / R | Play/Pause Deck A / Deck B |
| ZL / ZR | CUE (voltar ao cue point) Deck A / Deck B |
| D-Pad Cima/Baixo | Navegar na biblioteca |
| D-Pad Esq./Dir. (segurar) | Scratch audível (ré/passa) no deck ativo; soltar retoma ou para |
| Y | SYNC do deck ativo com o BPM do outro deck |
| B | Liga/desliga loop de 4 tempos (fecha overlay quando aberto) |
| - | Alternar deck ativo (A/B) |
| Analógico esquerdo (X) | Crossfader |
| Analógico direito (X / Y) | Pitch / volume do deck ativo |
| Stick esquerdo (clique) | Abrir/fechar EQ (modo portátil) |
| Stick direito (clique) | Abrir/fechar biblioteca (modo portátil) |
| Dois sticks juntos | Alternar o modo de carregamento STREAM / LOCAL |
| + | Sair |

## Roteiro

1. **POC do motor de áudio** — decodificação, 2 decks, crossfader, volume, EQ 3 bandas, pitch, BPM/sync, hot cues, loops (em andamento).
2. **UI SDL2 responsiva** — modo portátil (touch, dois decks simplificados, biblioteca em overlay) e modo TV (mesa completa: decks, mixer, crossfader, biblioteca), com navegação por Joy-Con/Pro Controller.
3. **Investigação do Audio Renderer do libnx** — verificar sinks/mixers para tentar cue independente (fones vs. HDMI/Bluetooth) com um NRO de diagnóstico.
4. **Evolução** — keylock (time-stretch), efeitos, waveform detalhada, análise de BPM/beatgrid melhor, metadados (tags), cache de biblioteca.

## Licença

GNU General Public License v2.0 — veja [LICENSE](LICENSE).

"Mixxx" é marca registrada de seus respectivos donos; o nxdeck não é afiliado nem endossado pelo projeto Mixxx. BiteDJ e Mixxx são citados apenas como referências de estudo. A fonte `font8x8.h` é de domínio público (Daniel Hepper / Marcel Sondaar).
