# Audio-thread ownership and safe track replacement

This document specifies the next Deck refactor. A ring buffer or decoder by itself does not make the current callback real-time safe.

## Current callback hazards

The current `Deck::renderAdd()`:

1. Takes `mtx_` to copy transport state.
2. Copies `std::shared_ptr<const TrackPcm>` while holding that mutex.
3. Reads the whole-track PCM vector directly.
4. Takes the same mutex again to publish position/end-of-track state.
5. May release the final shared owner of a very large PCM allocation when its local shared_ptr leaves scope.

The callback must not be able to block behind the UI, and it must not be the thread that destroys a track or decoder.

## Required ownership model

### Audio thread owns playback state

The SDL callback is the sole writer of:
- source sample cursor;
- playing/paused state as applied to playback;
- active loop boundaries;
- scratch interpolation state;
- EQ biquad history and smoothed EQ values;
- current stream generation and underrun counters.

The UI reads telemetry through atomics or a small snapshot published by the callback. It does not mutate callback-owned fields directly.

### UI-to-audio command channel

Use one bounded SPSC queue per deck. The UI thread is its only producer; the SDL callback is its only consumer. Commands are fixed-size, trivially copyable values. The first protocol implementation now lives in `source/audio_command.h`:

- `LoadSession(generation, sessionSlot)`
- `UnloadSession(generation)`
- `Play / Pause / Stop / Cue`
- `Seek(frame, generation)`
- `SetLoop(startFrame, endFrame, enabled, generation)`
- `SetScratchTarget(frame, enabled)`
- `SetRate / SetVolume / SetEq`

The command carries only scalar values and a registry slot index: no string, STL container, owning pointer or `shared_ptr` crosses into the callback. `DeckCommandQueue` aliases the existing SPSC ring, with one instance per deck. `acceptsGeneration()` only admits a strictly newer LoadSession; unload and transport/control commands must match the active generation, rejecting stale or replayed commands.

Queue writes must be non-blocking. Coalesce high-frequency controls such as rate, volume, EQ and scratch target into atomic latest-value mailboxes, rather than allowing slider motion to fill the command queue. Discrete transport changes remain ordered commands. If the queue is full, the UI retains/retries the discrete command; the audio callback never waits.

Important: this protocol is currently a tested building block, not yet connected to `Deck` or `AudioEngine`. The current mutex/shared_ptr playback path remains active until the complete handoff and reclamation protocol is implemented.

### Track lifetime and generation handoff

Do not put `shared_ptr` in the callback. A session slot is a stable index into an engine-owned registry. The registry owner must keep the session alive until the callback has acknowledged that it no longer reads that slot.

The required TrackSession design:
1. The UI/loader creates a TrackSession on a non-audio thread. It owns FFmpeg contexts, file/network source, decoder worker, metadata and the PCM ring.
2. A stable TrackSession handle is registered in an engine-owned fixed slot before the Load command is submitted.
3. The callback resolves the slot only when it consumes LoadSession and records the active generation.
4. On replacement/unload, the UI marks the old session retired and submits a generation change. It does not destroy the old session.
5. The callback acknowledges the generation after it has stopped reading the old ring/session.
6. A non-audio reaper observes the acknowledgement and joins/stops the decoder worker, closes FFmpeg/file/network resources and frees the session.
7. Stale decoder output is tagged with its generation and discarded by the worker/session boundary. The callback never follows stale data.

The reaper must not infer safety from a shared_ptr count read in the callback. A single explicit audio-thread acknowledgement is the ownership boundary.

### PCM ring and incremental FFmpeg decoder

The PCM transfer layer lives in `source/pcm_stream_buffer.h` as `PcmStreamBuffer`, built on the tested SPSC primitive:

- Stereo signed 16-bit frames at the engine's canonical 48 kHz rate.
- Default capacity: 131072 frames (about 2.73 seconds / 512 KiB per deck); other capacities must be powers of two.
- Decoder-worker `write()` is bounded and may accept only a partial block when full. Waiting/retry belongs only on the worker, never in the audio callback.
- Audio-thread `pull()` always fills the requested span. If PCM is missing before EOF, it writes silence and increments a lock-free 32-bit underrun counter.
- Decoder calls `finish()` only after publishing all final frames. A short final pull after EOF is silence, not an underrun; EOF is reported once the ring drains.
- `source/track_stream.cpp` now contains `decodeFileToPcmStream()`: it reuses FFmpeg's local-file custom AVIO approach, decodes and resamples incrementally, and publishes small converted blocks directly to the ring.
- If the ring fills, only the decoder worker waits/retries; cancellation is checked during file reads and while applying back-pressure. On exit it publishes EOF after the last accepted PCM frames.
- Host tests cover full/empty, wraparound, stereo ordering, silence fill, EOF and a 300000-frame producer/consumer run.
- A second CI job compiles the real FFmpeg decoder against SDL2/FFmpeg development libraries and decodes a generated 160000-frame WAV (longer than the default ring), checking every output sample and exact frame count.

The decoder function is worker-side plumbing only. It is not yet wrapped in a TrackSession, called by the UI, or read by the active Deck callback. Each stream object is single-use for one generation; do not reset its ring concurrently. A seek/replacement creates a new session/generation and follows the acknowledgement path above.

## Callback budget

The callback may perform only bounded work:
- consume a bounded number of commands;
- read available PCM frames from each ring;
- apply bounded interpolation/resampling and DSP;
- write the full output buffer;
- publish atomic telemetry.

Forbidden in callback:
- mutexes/condition variables;
- allocation or deallocation;
- shared_ptr/unique_ptr ownership changes that may destroy objects;
- FFmpeg calls;
- filesystem/network I/O;
- logging, string formatting or UI calls;
- unbounded retry loops or waits.

All atomics used by the callback must be verified lock-free for the Switch target. A host test is not a substitute for an AArch64 Switch compile-time/runtime check.

## Migration sequence

1. [x] Add fixed-size command types, a per-deck SPSC queue alias, generation filtering and host tests. This step does not change active playback.
2. [x] Add bounded stereo PCM stream buffer, silence-on-underrun behavior, EOF publication and host concurrency tests.
3. [x] Add worker-side incremental local-file FFmpeg decode into the PCM ring and a host integration test that forces ring back-pressure. Still not called by the application.
4. Implement TrackSession start/cancel/join, metadata handoff and explicit worker ownership.
5. Add an opt-in streamed Deck path while retaining the existing whole-track path as a fallback.
6. Switch one deck at a time only after seek, cue, pause, EOF and replacement tests pass.
7. Remove the old mutex/shared_ptr callback path after both decks pass the stress suite.
8. Add authorized network sources by implementing a new TrackSession source; do not create a separate mixer or callback.

## Required tests before removing the fallback

- producer/consumer sequence and wraparound under ThreadSanitizer on host;
- decoder starvation and callback underrun: callback returns promptly and fills silence;
- EOF and decoder flush;
- seek while playing, repeated seeks, cue, loop and scratch;
- replace/unload while callback is active, including rapid A/B replacements;
- cancel decode while decoder is blocked on a full ring;
- two decks streaming simultaneously for at least 30 minutes;
- memory high-water remains bounded as source duration increases;
- callback worst-case duration and underrun counters measured on Switch in TV and handheld modes.

Do not mark the engine real-time safe until the Switch build and hardware stress tests pass.
