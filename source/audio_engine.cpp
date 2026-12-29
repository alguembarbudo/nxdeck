#include "audio_engine.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <new>

#include "util.h"

namespace nx {

AudioEngine::~AudioEngine() { shutdown(); }

bool AudioEngine::init() {
  SDL_AudioSpec want;
  SDL_AudioSpec have;
  SDL_zero(want);
  want.freq = kSampleRate;
  want.format = AUDIO_F32SYS;
  want.channels = 2;
  want.samples = 1024;
  want.callback = &AudioEngine::audioCallback;
  want.userdata = this;

  device_ = SDL_OpenAudioDevice(nullptr, 0, &want, &have, 0);
  if (device_ == 0) {
    status_ = std::string("audio error: ") + SDL_GetError();
    logMsg("%s", status_.c_str());
    return false;
  }
  char info[160];
  std::snprintf(info, sizeof(info), "audio: %d Hz, %d ch, %d frames/buffer, driver %s", have.freq, have.channels,
                have.samples, SDL_GetCurrentAudioDriver());
  status_ = info;
  logMsg("%s", status_.c_str());
  SDL_PauseAudioDevice(device_, 0);
  return true;
}

void AudioEngine::shutdown() {
  if (device_ != 0) {
    SDL_PauseAudioDevice(device_, 1);
    SDL_CloseAudioDevice(device_);
    device_ = 0;
  }

  // The SDL callback is stopped before any TrackSession can be destroyed.
  for (int deckIndex = 0; deckIndex < 2; ++deckIndex) {
    streamRequested_[deckIndex].store(false, std::memory_order_release);
    for (auto& owner : streamOwners_[deckIndex]) {
      if (owner) owner->requestCancel();
    }
    for (auto& owner : streamOwners_[deckIndex]) {
      if (owner) {
        owner->wait();
        owner.reset();
      }
    }
  }
}

bool AudioEngine::loadStream(int deckIndex, const std::string& path) {
  if (deckIndex < 0 || deckIndex > 1 || path.empty()) return false;

  reapStreamSessions();
  DeckCommandQueue<>& commands = streamCommands_[deckIndex];
  if (commands.writable() == 0) return false;

  std::unique_ptr<TrackSession> session(new (std::nothrow) TrackSession());
  if (!session) return false;

  std::uint64_t generation = nextStreamGeneration_[deckIndex]++;
  if (generation == 0) generation = nextStreamGeneration_[deckIndex]++;
  if (generation == 0 || !session->start(path, generation)) {
    session->requestCancel();
    session->wait();
    return false;
  }

  const std::uint16_t slot = streamRegistry_[deckIndex].publish(session.get(), generation);
  if (slot == AudioSessionRegistry<TrackSession, kStreamSessionCapacity>::kInvalidSlot) {
    session->requestCancel();
    session->wait();
    return false;
  }

  if (streamOwners_[deckIndex][slot]) {
    streamRegistry_[deckIndex].discardUnqueued(slot, generation);
    session->requestCancel();
    session->wait();
    return false;
  }
  streamTitles_[deckIndex] = session->title();
  streamPaths_[deckIndex] = path;
  streamDurations_[deckIndex] = 0.0;
  streamOwners_[deckIndex][slot] = std::move(session);

  AudioCommand load{};
  load.type = AudioCommandType::LoadSession;
  load.sessionSlot = slot;
  load.generation = generation;
  if (!commands.tryWrite(load)) {
    streamRegistry_[deckIndex].discardUnqueued(slot, generation);
    streamOwners_[deckIndex][slot]->requestCancel();
    streamOwners_[deckIndex][slot]->wait();
    streamOwners_[deckIndex][slot].reset();
    return false;
  }

  requestedStreamGeneration_[deckIndex] = generation;
  streamRequested_[deckIndex].store(true, std::memory_order_release);

  // Stop the legacy callback path at a buffer boundary, then release any
  // whole-track PCM on this control thread. SDL_LockAudioDevice guarantees
  // that a callback which was still rendering the old deck has returned.
  if (device_ != 0) SDL_LockAudioDevice(device_);
  decks_[deckIndex].unload();
  if (device_ != 0) SDL_UnlockAudioDevice(device_);
  return true;
}

bool AudioEngine::queueStreamCommand(int deckIndex, AudioCommandType type) {
  if (deckIndex < 0 || deckIndex > 1 ||
      !streamRequested_[deckIndex].load(std::memory_order_acquire)) {
    return false;
  }

  AudioCommand command{};
  command.type = type;
  command.generation = requestedStreamGeneration_[deckIndex];
  if (type == AudioCommandType::LoadSession) return false;
  return streamCommands_[deckIndex].tryWrite(command);
}

bool AudioEngine::playStream(int deckIndex) {
  if (!streamReady(deckIndex)) return false;
  return queueStreamCommand(deckIndex, AudioCommandType::Play);
}

bool AudioEngine::pauseStream(int deckIndex) {
  return queueStreamCommand(deckIndex, AudioCommandType::Pause);
}

bool AudioEngine::seekStream(int deckIndex, double targetSeconds) {
  if (deckIndex < 0 || deckIndex > 1 ||
      !streamRequested_[deckIndex].load(std::memory_order_acquire) ||
      pendingSeekGenerations_[deckIndex] != 0 || streamPaths_[deckIndex].empty() ||
      !std::isfinite(targetSeconds) || targetSeconds < 0.0) {
    return false;
  }

  reapStreamSessions();
  const double duration = streamDurationSeconds(deckIndex);
  if (duration > 0.0) targetSeconds = std::min(targetSeconds, std::max(0.0, duration - 0.02));
  const std::uint64_t targetFrame = static_cast<std::uint64_t>(
      std::llround(targetSeconds * static_cast<double>(kSampleRate)));

  std::unique_ptr<TrackSession> replacement(new (std::nothrow) TrackSession());
  if (!replacement) return false;
  std::uint64_t generation = nextStreamGeneration_[deckIndex]++;
  if (generation == 0) generation = nextStreamGeneration_[deckIndex]++;
  if (generation == 0 || !replacement->start(streamPaths_[deckIndex], generation, targetFrame)) {
    replacement->requestCancel();
    replacement->wait();
    return false;
  }

  const std::uint16_t slot = streamRegistry_[deckIndex].publish(replacement.get(), generation);
  if (slot == AudioSessionRegistry<TrackSession, kStreamSessionCapacity>::kInvalidSlot ||
      streamOwners_[deckIndex][slot]) {
    if (slot != AudioSessionRegistry<TrackSession, kStreamSessionCapacity>::kInvalidSlot)
      streamRegistry_[deckIndex].discardUnqueued(slot, generation);
    replacement->requestCancel();
    replacement->wait();
    return false;
  }

  streamOwners_[deckIndex][slot] = std::move(replacement);
  pendingSeekSlots_[deckIndex] = slot;
  pendingSeekGenerations_[deckIndex] = generation;
  pendingSeekFrames_[deckIndex] = targetFrame;
  pendingSeekPlaying_[deckIndex] = streamPlaying(deckIndex);
  return true;
}

bool AudioEngine::setStreamCue(int deckIndex) {
  if (deckIndex < 0 || deckIndex > 1 ||
      !streamRequested_[deckIndex].load(std::memory_order_acquire)) return false;
  streamCueFrames_[deckIndex] = static_cast<std::uint64_t>(
      std::llround(std::max(0.0, streamPositionSeconds(deckIndex)) * kSampleRate));
  streamCueSet_[deckIndex] = true;
  return true;
}

bool AudioEngine::cueStream(int deckIndex) {
  if (deckIndex < 0 || deckIndex > 1 || !streamCueSet_[deckIndex]) return false;
  return seekStream(deckIndex, static_cast<double>(streamCueFrames_[deckIndex]) / kSampleRate);
}

bool AudioEngine::streamCueSet(int deckIndex) const noexcept {
  return deckIndex >= 0 && deckIndex < 2 && streamCueSet_[deckIndex];
}

double AudioEngine::streamCueSeconds(int deckIndex) const noexcept {
  if (deckIndex < 0 || deckIndex > 1 || !streamCueSet_[deckIndex]) return 0.0;
  return static_cast<double>(streamCueFrames_[deckIndex]) / kSampleRate;
}

bool AudioEngine::unloadStream(int deckIndex) {
  if (!queueStreamCommand(deckIndex, AudioCommandType::UnloadSession)) return false;
  streamRequested_[deckIndex].store(false, std::memory_order_release);
  requestedStreamGeneration_[deckIndex] = 0;
  streamPaths_[deckIndex].clear();
  streamCueFrames_[deckIndex] = 0;
  streamCueSet_[deckIndex] = false;
  if (pendingSeekGenerations_[deckIndex] != 0) {
    const auto slot = pendingSeekSlots_[deckIndex];
    const auto generation = pendingSeekGenerations_[deckIndex];
    TrackSession* discarded = streamRegistry_[deckIndex].discardUnqueued(slot, generation);
    if (discarded != nullptr && streamOwners_[deckIndex][slot]) {
      streamOwners_[deckIndex][slot]->requestCancel();
      streamOwners_[deckIndex][slot]->wait();
      streamOwners_[deckIndex][slot].reset();
    }
    pendingSeekSlots_[deckIndex] = AudioSessionRegistry<TrackSession, kStreamSessionCapacity>::kInvalidSlot;
    pendingSeekGenerations_[deckIndex] = 0;
  }
  return true;
}

void AudioEngine::reapStreamSessions() {
  // Promote a staged seek only after enough PCM is ready. The active session
  // remains untouched while the replacement worker decodes in the background.
  constexpr std::size_t kSeekPrebufferFrames = 4096;
  for (int deckIndex = 0; deckIndex < 2; ++deckIndex) {
    const std::uint64_t pendingGeneration = pendingSeekGenerations_[deckIndex];
    if (pendingGeneration == 0) continue;
    const std::uint16_t pendingSlot = pendingSeekSlots_[deckIndex];
    auto& pendingOwner = streamOwners_[deckIndex][pendingSlot];
    if (!pendingOwner || pendingOwner->generation() != pendingGeneration) {
      pendingSeekGenerations_[deckIndex] = 0;
      pendingSeekSlots_[deckIndex] = AudioSessionRegistry<TrackSession, kStreamSessionCapacity>::kInvalidSlot;
      continue;
    }

    const std::size_t buffered = pendingOwner->pcm().readableFrames();
    const bool ready = buffered >= kSeekPrebufferFrames ||
        (pendingOwner->workerDone() && pendingOwner->result().ok && buffered > 0);
    if (pendingOwner->workerDone() && !pendingOwner->result().ok) {
      TrackSession* discarded = streamRegistry_[deckIndex].discardUnqueued(pendingSlot, pendingGeneration);
      if (discarded == pendingOwner.get()) {
        pendingOwner->requestCancel();
        pendingOwner->wait();
        pendingOwner.reset();
      }
      pendingSeekGenerations_[deckIndex] = 0;
      pendingSeekSlots_[deckIndex] = AudioSessionRegistry<TrackSession, kStreamSessionCapacity>::kInvalidSlot;
      continue;
    }
    if (!ready || streamCommands_[deckIndex].writable() == 0) continue;

    AudioCommand replace{};
    replace.type = AudioCommandType::LoadSession;
    replace.sessionSlot = pendingSlot;
    replace.generation = pendingGeneration;
    replace.frame = pendingSeekFrames_[deckIndex];
    replace.flags = pendingSeekPlaying_[deckIndex] ? kAudioCommandFlagStartPlaying : 0;
    if (!streamCommands_[deckIndex].tryWrite(replace)) continue;

    requestedStreamGeneration_[deckIndex] = pendingGeneration;
    streamTitles_[deckIndex] = pendingOwner->title();
    streamDurations_[deckIndex] = pendingOwner->durationSeconds();
    pendingSeekGenerations_[deckIndex] = 0;
    pendingSeekSlots_[deckIndex] = AudioSessionRegistry<TrackSession, kStreamSessionCapacity>::kInvalidSlot;
  }

  // Control/UI thread only. A retired session may still have a decoder worker
  // blocked on a full ring; its destructor cancels and joins here, never in
  // render() or the SDL callback.
  for (int deckIndex = 0; deckIndex < 2; ++deckIndex) {
    for (std::size_t slot = 0; slot < kStreamSessionCapacity; ++slot) {
      auto& owner = streamOwners_[deckIndex][slot];
      if (!owner) continue;
      TrackSession* retired =
          streamRegistry_[deckIndex].reclaim(static_cast<std::uint16_t>(slot), owner->generation());
      if (retired == owner.get()) {
        streamDurations_[deckIndex] = owner->durationSeconds();
        owner.reset();
      }
    }
  }
}

std::size_t AudioEngine::streamBufferedFrames(int deckIndex) const noexcept {
  if (deckIndex < 0 || deckIndex > 1) return 0;
  const std::uint64_t generation = requestedStreamGeneration_[deckIndex];
  if (generation == 0) return 0;
  for (const auto& owner : streamOwners_[deckIndex]) {
    if (owner && owner->generation() == generation) return owner->pcm().readableFrames();
  }
  return 0;
}

bool AudioEngine::streamReady(int deckIndex) const noexcept {
  if (deckIndex < 0 || deckIndex > 1) return false;
  const std::uint64_t generation = requestedStreamGeneration_[deckIndex];
  if (generation == 0) return false;

  constexpr std::size_t kPrebufferFrames = 4096;  // ~85 ms at 48 kHz.
  for (const auto& owner : streamOwners_[deckIndex]) {
    if (!owner || owner->generation() != generation) continue;
    const std::size_t buffered = owner->pcm().readableFrames();
    if (buffered >= kPrebufferFrames) return true;
    // Short files may never reach the normal prebuffer threshold; allow them
    // only once the decoder has successfully published EOF.
    return owner->workerDone() && owner->result().ok && buffered > 0;
  }
  return false;
}

bool AudioEngine::streamSelected(int deckIndex) const noexcept {
  if (deckIndex < 0 || deckIndex > 1) return false;
  return streamRequested_[deckIndex].load(std::memory_order_acquire);
}

bool AudioEngine::streamPlaying(int deckIndex) const noexcept {
  if (deckIndex < 0 || deckIndex > 1) return false;
  return streamRenderer_[deckIndex].playing();
}

bool AudioEngine::streamEnded(int deckIndex) const noexcept {
  if (deckIndex < 0 || deckIndex > 1) return false;
  return streamRenderer_[deckIndex].ended();
}

std::string AudioEngine::streamTitle(int deckIndex) const {
  if (deckIndex < 0 || deckIndex > 1 || !streamRequested_[deckIndex].load(std::memory_order_acquire)) return {};
  return streamTitles_[deckIndex];
}

double AudioEngine::streamDurationSeconds(int deckIndex) const noexcept {
  if (deckIndex < 0 || deckIndex > 1) return 0.0;
  const std::uint64_t generation = requestedStreamGeneration_[deckIndex];
  if (generation == 0) return 0.0;
  for (const auto& owner : streamOwners_[deckIndex]) {
    if (owner && owner->generation() == generation) return owner->durationSeconds();
  }
  return streamDurations_[deckIndex];
}

double AudioEngine::streamPositionSeconds(int deckIndex) const noexcept {
  if (deckIndex < 0 || deckIndex > 1) return 0.0;
  return streamRenderer_[deckIndex].positionSeconds();
}

bool AudioEngine::streamFailed(int deckIndex) const noexcept {
  if (deckIndex < 0 || deckIndex > 1) return false;
  const std::uint64_t generation = requestedStreamGeneration_[deckIndex];
  if (generation == 0) return false;
  for (const auto& owner : streamOwners_[deckIndex]) {
    if (owner && owner->generation() == generation) {
      return owner->workerDone() && !owner->result().ok && !owner->result().cancelled;
    }
  }
  return false;
}

void AudioEngine::render(float* out, int totalFrames) {
  // Command consumption occurs on the audio thread at buffer boundaries.
  streamRenderer_[0].processCommands(streamRegistry_[0], streamCommands_[0]);
  streamRenderer_[1].processCommands(streamRegistry_[1], streamCommands_[1]);

  const float xf = xfade_.load();
  float gA = 0.0f, gB = 0.0f;
  crossfaderGains(xf, gA, gB);
  const float master = masterVolume_.load();
  const float gainA = gA * master;
  const float gainB = gB * master;
  const float volA = decks_[0].volume();
  const float volB = decks_[1].volume();
  float peak = 0.0f;

  int done = 0;
  while (done < totalFrames) {
    const int n = std::min(kChunk, totalFrames - done);
    std::memset(aL_, 0, sizeof(float) * n);
    std::memset(aR_, 0, sizeof(float) * n);
    std::memset(bL_, 0, sizeof(float) * n);
    std::memset(bR_, 0, sizeof(float) * n);

    // Perceptual-ish fader curve (square law), with some gain for hot tracks.
    const float gainDeckA = gainA * volA * volA * 1.4f;
    const float gainDeckB = gainB * volB * volB * 1.4f;
    if (streamRenderer_[0].selected()) {
      streamRenderer_[0].renderAdd(streamRegistry_[0], aL_, aR_, n, gainDeckA,
                                   decks_[0].rate(), decks_[0].eqLowDb(),
                                   decks_[0].eqMidDb(), decks_[0].eqHighDb());
    } else {
      decks_[0].renderAdd(aL_, aR_, n, gainDeckA);
    }

    if (streamRenderer_[1].selected()) {
      streamRenderer_[1].renderAdd(streamRegistry_[1], bL_, bR_, n, gainDeckB,
                                   decks_[1].rate(), decks_[1].eqLowDb(),
                                   decks_[1].eqMidDb(), decks_[1].eqHighDb());
    } else {
      decks_[1].renderAdd(bL_, bR_, n, gainDeckB);
    }

    float* dst = out + static_cast<size_t>(done) * 2;
    for (int i = 0; i < n; ++i) {
      const float l = softClip(aL_[i] + bL_[i]);
      const float r = softClip(aR_[i] + bR_[i]);
      dst[2 * i] = l;
      dst[2 * i + 1] = r;
      const float al = std::fabs(l), ar = std::fabs(r);
      if (al > peak) peak = al;
      if (ar > peak) peak = ar;
    }
    done += n;
  }
  masterPeak_.store(std::max(peak, masterPeak_.load() * 0.90f));
}

void SDLCALL AudioEngine::audioCallback(void* userdata, Uint8* stream, int len) {
  auto* engine = static_cast<AudioEngine*>(userdata);
  const int frames = len / static_cast<int>(sizeof(float) * 2);
  if (frames > 0) engine->render(reinterpret_cast<float*>(stream), frames);
}

}  // namespace nx
