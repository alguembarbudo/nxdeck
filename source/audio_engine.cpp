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

bool AudioEngine::unloadStream(int deckIndex) {
  if (!queueStreamCommand(deckIndex, AudioCommandType::UnloadSession)) return false;
  streamRequested_[deckIndex].store(false, std::memory_order_release);
  requestedStreamGeneration_[deckIndex] = 0;
  return true;
}

void AudioEngine::reapStreamSessions() {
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
