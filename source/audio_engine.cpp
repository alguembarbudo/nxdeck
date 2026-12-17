#include "audio_engine.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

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
}

void AudioEngine::render(float* out, int totalFrames) {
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
    decks_[0].renderAdd(aL_, aR_, n, gainA * volA * volA * 1.4f);
    decks_[1].renderAdd(bL_, bR_, n, gainB * volB * volB * 1.4f);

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
