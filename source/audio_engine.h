#pragma once

#include <SDL.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

#include "audio_command.h"
#include "deck.h"
#include "mixer_dsp.h"
#include "session_registry.h"
#include "stream_deck_renderer.h"
#include "track_session.h"
#include "util.h"

namespace nx {

// Two-deck mixer rendered into the SDL2 audio callback. The original
// whole-track Deck path remains the default/fallback. A bounded streamed path
// can be selected independently per deck through loadStream().
class AudioEngine {
 public:
  AudioEngine() = default;
  ~AudioEngine();

  bool init();
  void shutdown();
  bool running() const { return device_ != 0; }
  const std::string& status() const { return status_; }

  Deck& deck(int index) { return decks_[index]; }
  const Deck& deck(int index) const { return decks_[index]; }

  // Control-thread API for the incremental stream path. loadStream() starts a
  // worker and queues a generation-tagged session; playback remains paused
  // until playStream() is called. Reaping/joining always happens off audio.
  bool loadStream(int deckIndex, const std::string& path);
  bool playStream(int deckIndex);
  bool pauseStream(int deckIndex);
  // Starts a replacement decoder asynchronously. The current stream keeps
  // playing until the new session has prebuffered and is swapped by callback.
  bool seekStream(int deckIndex, double targetSeconds);
  bool setStreamCue(int deckIndex);
  bool cueStream(int deckIndex);
  bool streamCueSet(int deckIndex) const noexcept;
  double streamCueSeconds(int deckIndex) const noexcept;
  bool unloadStream(int deckIndex);
  void reapStreamSessions();
  std::size_t streamBufferedFrames(int deckIndex) const noexcept;
  static constexpr std::size_t streamBufferCapacityFrames() noexcept { return PcmStreamBuffer<>::capacityFrames(); }
  bool streamReady(int deckIndex) const noexcept;
  bool streamSelected(int deckIndex) const noexcept;
  bool streamPlaying(int deckIndex) const noexcept;
  bool streamEnded(int deckIndex) const noexcept;
  bool streamFailed(int deckIndex) const noexcept;
  std::string streamTitle(int deckIndex) const;
  double streamDurationSeconds(int deckIndex) const noexcept;
  double streamPositionSeconds(int deckIndex) const noexcept;

  void setCrossfader(float x) { xfade_.store(clampf(x, -1.0f, 1.0f)); }
  float crossfader() const { return xfade_.load(); }
  void setMasterVolume(float v) { masterVolume_.store(clampf(v, 0.0f, 1.0f)); }
  float masterVolume() const { return masterVolume_.load(); }
  float masterPeak() const { return masterPeak_.load(); }

  // Audio thread entry point: interleaved stereo float output.
  void render(float* out, int frames);

 private:
  static constexpr int kChunk = 512;
  static constexpr std::size_t kStreamSessionCapacity = 8;
  static void SDLCALL audioCallback(void* userdata, Uint8* stream, int len);
  bool queueStreamCommand(int deckIndex, AudioCommandType type);

  Deck decks_[2];
  AudioSessionRegistry<TrackSession, kStreamSessionCapacity> streamRegistry_[2];
  DeckCommandQueue<> streamCommands_[2];
  StreamDeckRenderer streamRenderer_[2];

  // Control-thread-only ownership. The registry exposes raw pointers to the
  // audio callback, but unique_ptr destruction remains on this thread.
  std::array<std::array<std::unique_ptr<TrackSession>, kStreamSessionCapacity>, 2> streamOwners_{};
  std::uint64_t nextStreamGeneration_[2] = {1, 1};
  std::uint64_t requestedStreamGeneration_[2] = {0, 0};
  std::string streamTitles_[2];
  std::string streamPaths_[2];
  double streamDurations_[2] = {0.0, 0.0};
  std::uint16_t pendingSeekSlots_[2] = {AudioSessionRegistry<TrackSession, kStreamSessionCapacity>::kInvalidSlot,
                                        AudioSessionRegistry<TrackSession, kStreamSessionCapacity>::kInvalidSlot};
  std::uint64_t pendingSeekGenerations_[2] = {0, 0};
  std::uint64_t pendingSeekFrames_[2] = {0, 0};
  bool pendingSeekPlaying_[2] = {false, false};
  std::uint64_t streamCueFrames_[2] = {0, 0};
  bool streamCueSet_[2] = {false, false};
  std::atomic<bool> streamRequested_[2] = {false, false};

  std::atomic<float> xfade_{0.0f};
  std::atomic<float> masterVolume_{0.9f};
  std::atomic<float> masterPeak_{0.0f};
  SDL_AudioDeviceID device_ = 0;
  std::string status_ = "audio: not started";

  // Audio-thread-only scratch buffers.
  float aL_[kChunk] = {0}, aR_[kChunk] = {0}, bL_[kChunk] = {0}, bR_[kChunk] = {0};
};

}  // namespace nx
