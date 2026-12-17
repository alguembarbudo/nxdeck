#pragma once

#include <SDL.h>

#include <atomic>
#include <string>

#include "deck.h"
#include "mixer_dsp.h"
#include "util.h"

namespace nx {

// Two-deck mixer rendered into the SDL2 audio callback. SDL2 on Switch uses
// the console's Audio Renderer under the hood (audren). A future backend can
// implement the same render() contract directly on libnx audren, e.g. to
// experiment with independent cue/headphone outputs.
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

  void setCrossfader(float x) { xfade_.store(clampf(x, -1.0f, 1.0f)); }
  float crossfader() const { return xfade_.load(); }
  void setMasterVolume(float v) { masterVolume_.store(clampf(v, 0.0f, 1.0f)); }
  float masterVolume() const { return masterVolume_.load(); }
  float masterPeak() const { return masterPeak_.load(); }

  // Audio thread entry point: interleaved stereo float output.
  void render(float* out, int frames);

 private:
  static constexpr int kChunk = 512;
  static void SDLCALL audioCallback(void* userdata, Uint8* stream, int len);

  Deck decks_[2];
  std::atomic<float> xfade_{0.0f};
  std::atomic<float> masterVolume_{0.9f};
  std::atomic<float> masterPeak_{0.0f};
  SDL_AudioDeviceID device_ = 0;
  std::string status_ = "audio: not started";

  // Audio-thread-only scratch buffers.
  float aL_[kChunk] = {0}, aR_[kChunk] = {0}, bL_[kChunk] = {0}, bR_[kChunk] = {0};
};

}  // namespace nx
