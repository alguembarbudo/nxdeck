# NXDECK boot presentation

The app opens with two native SDL-rendered screens before exposing mixer controls.

## Splash
- Original dual-channel waveform mark: cyan (Deck A) and amber (Deck B).
- NXDECK wordmark and short product descriptor.
- 600 ms fade-in, 1.4 s hold, 600 ms fade-out.

## Start screen
- Framed dark composition with the same dual-channel visual identity.
- Copy: "TWO DECKS. ONE MIX."
- Waits for A on Switch, touch/click, Enter, or Space on desktop.
- 650 ms fade-in; after confirmation, a 520 ms fade-out transitions into the mixer.

## Implementation notes
- Drawn with SDL primitives and the existing bitmap font; no external image assets or runtime file reads.
- Boot flow is isolated from the audio engine. Controller transport and mixer interactions remain gated until the transition completes.
- All timings use SDL's monotonic tick counter and are frame-rate independent.
- Validation still required: Switch cross-compile, docked/handheld layout, controller/touch input, and visual timing on Eden or hardware.
