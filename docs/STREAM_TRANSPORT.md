# Incremental Stream Transport

Status: decoder frame-offset primitive implemented; deck seek, cue and loop are not yet exposed. This document remains the design contract for Issue #5.

## Constraints

The current STREAM path is a bounded single-producer/single-consumer PCM ring. The decoder worker owns FFmpeg and writes the ring; the SDL audio callback owns the renderer and reads it. The callback must not call FFmpeg, join a worker, allocate, take a control mutex, or release a session owner. Resetting a live ring from the consumer side is invalid because it races the worker's producer index.

A LoadSession replacement now carries the absolute 48 kHz source frame in command.frame and the desired playing state in kAudioCommandFlagStartPlaying. The callback applies both at the same boundary where it switches registry slots. Renderer position telemetry is absolute (baseFrame + frames rendered after replacement), so a future seek does not make the playhead jump back to zero. This is the callback-side primitive only; the control side must still stage and prebuffer the replacement before enqueueing the command.

## Seek and cue: replacement session, not ring rewind

1. UI/control thread stores the target frame and current playing state in a request object owned by the control side.
2. It starts a new TrackSession with a fresh generation and decoder start-frame request. Until the new session reaches the prebuffer threshold (or clean EOF for a short track), the old session remains active.
3. A fixed-size ReplaceSession command identifies the new registry slot/generation and target transport state.
4. At a callback boundary, renderer switches to the new session, resets only its own resampler/filter/carry state, and acknowledges retirement of the previous session.
5. The main/UI thread reaps the old owner after acknowledgement. Stale generation commands are discarded.
6. For a stopped deck, replacement stays paused. For a playing deck, switch at a buffer boundary with a short bounded fade to reduce clicks; callback work remains fixed and bounded.

The decoder API now accepts a 48 kHz output-frame start offset on `TrackSession::start`. The worker decodes and discards output PCM before that offset, so the first frame published to the replacement ring is sample-exact even when a codec has timestamp/preroll quirks. This first implementation scans from the beginning; seek latency therefore grows with the target offset. A timestamp/index-based fast path is a later optimization and must preserve the same output-frame contract. Duration fallback estimation includes the discarded prefix, so metadata remains total-track duration rather than remaining-stream duration. Host coverage compares arbitrary-offset output against a reference slice of a synthetic WAV.

## Cue

Cue is a stored output-frame offset per deck, control-thread/UI-owned. SET CUE updates the stored offset from atomic renderer playhead telemetry. Pressing CUE submits a replacement-session request at that frame. It is not a request to mutate the active ring.

## Loop

A loop is a start/end output-frame range. It cannot be implemented by resetting the SPSC ring from the callback or by waiting for the worker at loop end. The first implementation should use a worker-managed loop handoff: decode/prebuffer the loop start into a replacement session before the current session reaches loop end, then switch at a callback boundary. If prebuffer misses, fail open by continuing playback and surface a loop-missed status rather than blocking or emitting a callback stall. A later implementation may use a second bounded ring for seamless overlap, but memory and worker scheduling must be measured.

## Host acceptance before Switch test

- Seek to 0, middle, near EOF and arbitrary frame offsets; compare against a reference PCM decode.
- Cue set/replay while playing and paused.
- Loop at short and long ranges; loop end with prebuffer ready and deliberately starved.
- Replace/unload while decoder is blocked on full ring.
- Stale generation rejection, EOF and failure transitions.
- Two decks transport concurrently; randomized play/pause/seek/replace stress.
- Callback instrumentation confirms no allocation, blocking call, lock or owner destruction.
- Track bounded memory and worker CPU for long files.

## UI contract

STREAM exposes SET CUE, CUE, -10s/+10s and LOOP 4 once the transport API is integrated. Until then these controls remain disabled and the legacy LOCAL controls are unaffected.
