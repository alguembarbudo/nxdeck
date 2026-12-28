# Audio-thread ownership and safe track replacement

This document specifies the staged Deck refactor. The completed pieces are deliberately separate from the active playback path: they are not evidence that the current callback is already real-time safe.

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

Important: this protocol is currently a tested building block, not yet connected to `Deck` or `AudioEngine`. The current mutex/shared_ptr playback path remains active until the complete handoff and reclamation protocol is integrated.

### Track lifetime and generation handoff

The lifetime protocol is built from three separate pieces:

1. `TrackSession` owns one incremental decoder worker, its cancellation flag, result metadata and bounded PCM ring. It uses SDL's thread API; `start()`, `requestCancel()`, `wait()` and destruction are control/reaper-thread operations only.
2. `AudioSessionRegistry` is a fixed-capacity table. The control thread publishes a stable slot before queuing LoadSession. After consuming the command, the audio thread resolves the pointer through the registry. It does not receive an owning pointer in the command itself.
3. When playback stops dereferencing an old session, the audio thread acknowledges that slot. Only after an acquire-load sees the acknowledgement may the control/reaper thread reclaim the pointer, join the worker and delete the session. A slot cannot be reused before this point, and its generation is checked to reject stale commands.

The registry deliberately returns reclaimed pointers to its caller; it does not run destructors itself. This keeps all joining, FFmpeg cleanup and large memory release off the callback. These pieces are currently tested independently and are not yet wired into `Deck` or `AudioEngine`.

### PCM ring and incremental FFmpeg decoder

The PCM transfer layer lives in `source/pcm_stream_buffer.h` as `PcmStreamBuffer`, built on the tested SPSC primitive:

- Stereo signed 16-bit frames at the engine's canonical 48 kHz rate.
- Default capacity: 131072 frames (about 2.73 seconds / 512 KiB per deck); other capacities must be powers of two.
- Decoder-worker `write()` is bounded and may accept only a partial block when full. Waiting/retry belongs only on the worker, never in the audio callback.
- Audio-thread `pull()` always fills the requested span. If PCM is missing before EOF, it writes silence and increments a lock-free 32-bit underrun counter.
- Decoder calls `finish()` only after publishing all final frames. A short final pull after EOF is silence, not an underrun; EOF is reported once the ring drains.
- `source/track_stream.cpp` contains `decodeFileToPcmStream()`: it uses FFmpeg custom AVIO for local files, decodes/resamples incrementally and publishes converted blocks directly to the ring.
- If the ring fills, only the decoder worker waits/retries; cancellation is checked during file reads and while applying back-pressure. On exit the decoder publishes EOF after the last accepted PCM frames.
- The TrackSession integration test creates a synthetic 160000-frame WAV (larger than the default ring), validates every stereo sample and forces back-pressure. A second scenario fills the ring without a consumer, cancels the blocked worker and verifies that it joins and the remaining PCM can be drained.

The new `StreamDeckRenderer` consumes generation-tagged Load/Unload/Play/Pause commands, renders from the bounded ring with fixed scratch arrays and linear resampling (0.5x–2x), applies the three Biquad EQ bands, and acknowledges retirement on replacement, unload or EOF. It limits command processing to 16 items per callback and renders in bounded 512-frame blocks. It publishes playing, elapsed sample-frame position and end-of-stream telemetry through lock-free snapshots; frame-based position preserves sub-millisecond movement without overflow during normal track lengths. Tests validate exact-rate playback, 2x resampling, pause, EOF, replacement acknowledgement and stale-command rejection.

`AudioEngine` now owns per-deck registries, command queues and `TrackSession` owners. Its real render/callback path consumes commands at the buffer boundary and routes each selected stream through `StreamDeckRenderer`; decks without a streamed selection continue through the original `Deck::renderAdd()` path. The control-thread API includes `loadStream()`, `playStream()`, `pauseStream()`, `unloadStream()`, `streamBufferedFrames()`, `streamReady()`, `streamSelected()`, title/duration/position telemetry and `reapStreamSessions()`. `playStream()` refuses to queue Play until at least 4096 frames (~85 ms) are buffered, or the decoder has completed a shorter file successfully. A stream's title is immutable; duration and playhead are published through small lock-free telemetry values. The main UI loop reaps retired sessions off the audio thread. On stream activation, the audio device is locked at a buffer boundary before legacy whole-track PCM is unloaded, so its final release occurs on the control thread.

The UI now has an opt-in `STREAM/LOCAL` mode switch in the top bar (or both stick clicks together on a controller). Library loading uses incremental decoding only when STREAM is selected; LOCAL retains the original whole-track decoder. Stream mode displays the track title, elapsed/duration time and bounded ring occupancy. Play/Pause, pitch, volume, EQ and crossfader work on the streamed branch. Cue/seek, loop, scratch, BPM sync and detailed waveform are intentionally disabled and labelled until generation-safe decoder transport and analysis are implemented. Loading a local track after a stream queues an unload before returning the deck to the legacy path.

Important: the streamed branch is designed to avoid callback locks, allocation and ownership destruction, but the legacy `Deck::renderAdd()` fallback still takes a mutex and copies a `shared_ptr`. Do not claim the complete AudioEngine is real-time safe until that fallback is retired after equivalent transport tests.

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

1. [x] Add fixed-size command types, a per-deck SPSC queue alias, generation filtering and host tests.
2. [x] Add bounded stereo PCM stream buffer, silence-on-underrun behavior, EOF publication and host concurrency tests.
3. [x] Add worker-side incremental local-file FFmpeg decode into the PCM ring and host integration tests that force back-pressure.
4. [x] Add TrackSession start/cancel/join lifecycle and cancellation-under-full-ring tests.
5. [x] Add fixed-capacity session registry with slot-generation validation and explicit audio-thread retirement acknowledgement.
6. [x] Add a streamed-deck consumer with bounded resampling/EQ and lifetime acknowledgements.
7. [x] Connect per-deck registries, command queues and renderer to the real AudioEngine render/callback path; retain legacy playback as fallback.
8. [x] Add opt-in STREAM/LOCAL UI mode, stream metadata, prebuffer gate, Play/Pause and pitch/EQ/volume/crossfader routing. Local files remain available through the legacy mode.
9. Add generation-aware seek/cue, loop and scratch commands; add streamed waveform/BPM analysis only when its incremental analysis budget is defined.
10. Test two streamed decks simultaneously, repeated replace/unload, starvation recovery, callback timing and memory high-water on Switch.
11. Remove the old mutex/shared_ptr callback path only after both modes pass the full stress suite.
12. Add authorized network sources by implementing a new TrackSession source; do not create a separate mixer or callback.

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
