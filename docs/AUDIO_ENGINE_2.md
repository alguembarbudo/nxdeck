# Audio Engine 2.0 — design and acceptance criteria

## Goal

Make nxdeck dependable as a live two-deck instrument on Switch. The audio callback must have bounded work and must never wait for file I/O, decoding, UI work, allocation, logging, or a contended mutex.

This document is the target architecture, not a claim that the redesign is already implemented.

## Current risks confirmed in the source

- `Deck::renderAdd()` takes a mutex in the callback path and copies a `shared_ptr`.
- Releasing the final `shared_ptr<TrackPcm>` can free a very large PCM vector on the audio thread.
- A single 20-minute stereo S16 track at 48 kHz is about 230 MiB; two decks can exceed 460 MiB before decoder and UI working memory.
- The current track loader decodes the entire file before playback can begin.
- `AudioEngine::init()` failure was not propagated by `App::init()`.
- The current BPM estimate is a coarse tempo guess, not a beatgrid or phase estimate.

## Implemented first building block on the Audio Engine 2.0 branch

- `source/spsc_ring.h` now provides a bounded, allocation-free SPSC ring primitive with acquire/release publication and non-blocking read/write operations.
- Host tests cover empty/full behavior, wraparound, bulk transfers, and a 500,000-item producer/consumer sequence.
- The ring is not wired into `Deck` yet; decoder integration and audio-thread ownership changes remain separate, hardware-tested steps.

## Target ownership model

1. UI/control thread owns user-facing state and submits small, fixed-size commands.
2. Each deck has one decoder/stream worker. It owns its FFmpeg contexts and file/network source.
3. Each decoder writes decoded PCM to a bounded single-producer/single-consumer ring.
4. The audio callback is the only consumer of those rings. It owns playback cursors, EQ filter state, crossfade interpolation, meters and limiter state.
5. Track metadata and analysis results are immutable snapshots published outside the callback.
6. Track/decoder destruction and memory reclamation happen on a non-audio thread after the callback has acknowledged a generation change.

## Callback rules

Allowed: bounded arithmetic, fixed-size memory copies, lock-free atomic loads/stores with verified target support, reading an SPSC ring, and writing preallocated output.

Forbidden: mutexes, condition variables, heap allocation/deallocation, shared ownership destruction, filesystem/network access, FFmpeg calls, blocking logging, and unbounded loops.

The callback must always fill the complete requested output buffer. On underrun, it writes silence for missing frames, increments an atomic counter, and continues. It must never wait for a decoder.

## PCM ring and memory budget

Start with a per-deck ring holding 2–4 seconds of stereo S16 at 48 kHz. Four seconds is about 768 KiB per deck. Make capacity configurable and report underruns/high-water marks.

The decoder should resample to the engine's canonical format and write sequentially. Seeking and loop changes are commands to the decoder with explicit generation IDs; stale data from an earlier seek must never be played.

Do not silently truncate a track at 20 minutes. Streaming playback should continue to EOF; analysis may have a separate configurable window and memory budget.

## Transport and DSP

- Move all transport state used by the callback into audio-thread-owned state.
- Apply control changes at buffer boundaries through a bounded command queue.
- Smooth gain, EQ, pitch and crossfader changes to avoid zipper noise.
- Implement a real limiter with a documented threshold, release and look-ahead policy; measure latency and CPU cost.
- Use a band-limited resampler for pitch changes. Keep keylock/time-stretch as a separate later processor.
- Add beatgrid/phase analysis as offline worker jobs. BPM confidence and manual correction must be first-class values.
- Quantized loops and phase sync must use a beat position, not the current arbitrary sample position.

## Delivery sequence

### A — safety and observability
- Check audio device initialization and surface failure.
- Add host-side DSP tests and CI.
- Instrument callback duration, decoder underruns, peak level and ring occupancy without logging from the callback.

### B — streaming transport
- Add SPSC PCM rings and generation-tagged transport commands.
- Decode incrementally from local files; preserve the current library/UI while replacing whole-track buffering.
- Verify seek, cue, loop, end-of-track and track replacement under repeated stress.

### C — network sources
- Add a provider-neutral stream source for direct, user-authorized audio URLs and personal media servers.
- Keep provider authentication and metadata out of the real-time callback.
- Add TLS, reconnect, range/seek support and clear unsupported-format errors only after Switch-side tests.

### D — DJ-grade timing
- Beatgrid, phase sync, quantization, keylock and hot cues, each with synthetic audio tests and recorded reference cases.

## Acceptance gates

- Two simultaneous 2-hour tracks do not require whole-track PCM allocation.
- No callback mutex, allocation, deallocation, file/network call, decoder call, or logging.
- No audible gaps in a 30-minute mixed playback stress test.
- Repeated seek/cue/load/loop operations do not play stale audio or deadlock.
- Measure and publish callback worst-case time, underrun count, memory high-water mark and CPU utilization on real Switch hardware.
- TV and handheld modes both pass the same audio stress suite.
