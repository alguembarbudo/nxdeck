#include "deck.h"

#include <algorithm>
#include <cmath>

#include "util.h"

namespace nx {

namespace {

constexpr float kEqLowHz = 140.0f;
constexpr float kEqMidHz = 1000.0f;
constexpr float kEqMidQ = 0.9f;
constexpr float kEqHighHz = 4000.0f;
constexpr double kMinRate = 0.5;
constexpr double kMaxRate = 2.0;
constexpr double kMaxScratchStep = 4.0;  // max playback speed while scratching

}  // namespace

Deck::Deck() = default;

bool Deck::load(std::shared_ptr<const TrackPcm> track) {
  if (!track || !track->valid) return false;
  {
    std::lock_guard<std::mutex> lock(mtx_);
    track_ = std::move(track);
    pos_ = 0.0;
    cuePoint_ = 0.0;
    playing_ = false;
    loopActive_ = false;
    scratching_ = false;
    loopStart_ = loopEnd_ = 0.0;
    scratchTarget_ = 0.0;
    ++gen_;
  }
  loopEnabled_.store(false);
  resetFilters_.store(true);
  return true;
}

void Deck::unload() {
  {
    std::lock_guard<std::mutex> lock(mtx_);
    track_.reset();
    pos_ = 0.0;
    cuePoint_ = 0.0;
    playing_ = false;
    loopActive_ = false;
    scratching_ = false;
    loopStart_ = loopEnd_ = 0.0;
    scratchTarget_ = 0.0;
    ++gen_;
  }
  loopEnabled_.store(false);
  resetFilters_.store(true);
}

std::shared_ptr<const TrackPcm> Deck::track() const {
  std::lock_guard<std::mutex> lock(mtx_);
  return track_;
}

void Deck::play() {
  std::lock_guard<std::mutex> lock(mtx_);
  if (!track_) return;
  const double total = static_cast<double>(track_->frames());
  if (pos_ >= total - 16.0) pos_ = 0.0;
  if (loopActive_ && loopEnd_ > loopStart_ + 8.0 && (pos_ < loopStart_ || pos_ >= loopEnd_)) pos_ = loopStart_;
  playing_ = true;
}

void Deck::pause() {
  std::lock_guard<std::mutex> lock(mtx_);
  playing_ = false;
  ++gen_;
}

void Deck::togglePlay() {
  if (isPlaying()) {
    pause();
  } else {
    play();
  }
}

void Deck::stop() {
  std::lock_guard<std::mutex> lock(mtx_);
  playing_ = false;
  scratching_ = false;
  pos_ = cuePoint_;
  ++gen_;
}

void Deck::cue() {
  std::lock_guard<std::mutex> lock(mtx_);
  if (!track_) return;
  playing_ = false;
  scratching_ = false;
  pos_ = cuePoint_;
  ++gen_;
}

void Deck::setCuePointHere() {
  std::lock_guard<std::mutex> lock(mtx_);
  if (!track_) return;
  cuePoint_ = clampd(pos_, 0.0, std::max(0.0, static_cast<double>(track_->frames()) - 1.0));
}

void Deck::seekSeconds(double sec) {
  std::lock_guard<std::mutex> lock(mtx_);
  if (!track_) return;
  const double total = static_cast<double>(track_->frames());
  pos_ = clampd(sec * kSampleRate, 0.0, std::max(0.0, total - 1.0));
  scratching_ = false;
  ++gen_;
}

void Deck::nudgeSeek(double deltaSec) { seekSeconds(positionSeconds() + deltaSec); }

double Deck::normalizeScratchPosLocked(double p) const {
  const double total = track_ ? static_cast<double>(track_->frames()) : 0.0;
  if (total <= 2.0) return 0.0;
  const double maxPos = total - 2.0;
  if (loopActive_ && loopEnd_ > loopStart_ + 8.0) {
    const double len = loopEnd_ - loopStart_;
    double rel = std::fmod(p - loopStart_, len);
    if (rel < 0.0) rel += len;
    return clampd(loopStart_ + rel, 0.0, maxPos);
  }
  return clampd(p, 0.0, maxPos);
}

void Deck::beginScratch() {
  std::lock_guard<std::mutex> lock(mtx_);
  if (!track_) return;
  scratching_ = true;
  scratchTarget_ = normalizeScratchPosLocked(pos_);
  ++gen_;  // invalidate any in-flight audio-thread snapshot
}

void Deck::scratchMoveSeconds(double deltaSeconds) {
  std::lock_guard<std::mutex> lock(mtx_);
  if (!track_ || !scratching_) return;
  scratchTarget_ = normalizeScratchPosLocked(scratchTarget_ + deltaSeconds * kSampleRate);
}

void Deck::endScratch() {
  std::lock_guard<std::mutex> lock(mtx_);
  if (!scratching_) return;
  pos_ = scratchTarget_;
  scratching_ = false;
  ++gen_;
}

bool Deck::isScratching() const {
  std::lock_guard<std::mutex> lock(mtx_);
  return scratching_;
}

void Deck::setRate(double rate) { rate_.store(clampd(rate, kMinRate, kMaxRate)); }

void Deck::setBpmScale(double scale) { bpmScale_.store(clampd(scale, 0.125, 8.0)); }
void Deck::halveBpm() { setBpmScale(bpmScale() * 0.5); }
void Deck::doubleBpm() { setBpmScale(bpmScale() * 2.0); }

void Deck::syncToBpm(double otherBaseBpm) {
  const double mine = baseBpm();
  if (mine <= 0.0 || otherBaseBpm <= 0.0) return;
  setRate(clampd(otherBaseBpm / mine, kMinRate, kMaxRate));
}

void Deck::setLoop4(bool on) {
  std::lock_guard<std::mutex> lock(mtx_);
  if (!track_) return;
  if (on) {
    double bpm = track_->bpm * bpmScale_.load();
    if (bpm <= 1.0) bpm = 120.0;
    const double beatFrames = 60.0 / bpm * kSampleRate;
    const double total = static_cast<double>(track_->frames());
    const double len = 4.0 * beatFrames;
    double start = pos_;
    if (len >= total) {
      start = 0.0;
    } else if (start + len > total) {
      start = total - len;
    }
    loopStart_ = start;
    loopEnd_ = std::min(total, start + len);
    loopActive_ = true;
    if (pos_ < loopStart_ || pos_ >= loopEnd_) pos_ = loopStart_;
  } else {
    loopActive_ = false;
  }
  loopEnabled_.store(loopActive_);
  ++gen_;
}

void Deck::toggleLoop4() { setLoop4(!loopEnabled()); }

void Deck::setVolume(float v) { volume_.store(clampf(v, 0.0f, 1.0f)); }

void Deck::setEq(float lowDb, float midDb, float highDb) {
  eqLowDb_.store(clampf(lowDb, -40.0f, 12.0f));
  eqMidDb_.store(clampf(midDb, -40.0f, 12.0f));
  eqHighDb_.store(clampf(highDb, -40.0f, 12.0f));
}

bool Deck::isPlaying() const {
  std::lock_guard<std::mutex> lock(mtx_);
  return playing_;
}

double Deck::positionSeconds() const {
  std::lock_guard<std::mutex> lock(mtx_);
  return pos_ / kSampleRate;
}

double Deck::duration() const {
  std::lock_guard<std::mutex> lock(mtx_);
  return track_ ? track_->duration : 0.0;
}

double Deck::cuePointSeconds() const {
  std::lock_guard<std::mutex> lock(mtx_);
  return cuePoint_ / kSampleRate;
}

double Deck::loopStartSeconds() const {
  std::lock_guard<std::mutex> lock(mtx_);
  return loopStart_ / kSampleRate;
}

double Deck::loopEndSeconds() const {
  std::lock_guard<std::mutex> lock(mtx_);
  return loopEnd_ / kSampleRate;
}

double Deck::baseBpm() const {
  std::lock_guard<std::mutex> lock(mtx_);
  if (!track_ || track_->bpm <= 0.0) return 0.0;
  return track_->bpm * bpmScale();
}

double Deck::effectiveBpm() const { return baseBpm() * rate_.load(); }

float Deck::meterPeak() const { return std::max(meterL_.load(), meterR_.load()); }

void Deck::renderAdd(float* outL, float* outR, int frames, float channelGain) {
  if (resetFilters_.exchange(false)) {
    lowL_.reset(); lowR_.reset();
    midL_.reset(); midR_.reset();
    highL_.reset(); highR_.reset();
    appliedLow_ = appliedMid_ = appliedHigh_ = 999.0f;
  }

  std::shared_ptr<const TrackPcm> track;
  double pos = 0.0, loopStart = 0.0, loopEnd = 0.0;
  uint64_t gen = 0;
  bool playing = false, loopActive = false, scratching = false;
  double scratchTarget = 0.0;
  {
    std::lock_guard<std::mutex> lock(mtx_);
    track = track_;
    pos = pos_;
    playing = playing_;
    loopActive = loopActive_;
    loopStart = loopStart_;
    loopEnd = loopEnd_;
    scratching = scratching_;
    scratchTarget = scratchTarget_;
    gen = gen_;
  }

  if (!track || (!playing && !scratching) || !track->valid) {
    meterL_.store(meterL_.load() * 0.7f);
    meterR_.store(meterR_.load() * 0.7f);
    return;
  }

  const double rate = clampd(rate_.load(), kMinRate, kMaxRate);
  double step = rate;
  bool scratchStill = false;
  if (scratching) {
    const double delta = scratchTarget - pos;
    if (std::fabs(delta) < 0.5) {
      // Platter held still: like a vinyl record not moving, output silence.
      scratchStill = true;
      pos = scratchTarget;
      step = 0.0;
    } else {
      // Chase the platter target across this buffer so the audio pitch follows
      // the drag speed (clamped so wild flicks stay listenable).
      step = clampd(delta / static_cast<double>(frames), -kMaxScratchStep, kMaxScratchStep);
    }
  }
  const float gain = channelGain;

  // Smoothly move EQ gains toward their targets to avoid clicks/zipper noise.
  const float targetLow = eqLowDb_.load();
  const float targetMid = eqMidDb_.load();
  const float targetHigh = eqHighDb_.load();
  smLow_ += (targetLow - smLow_) * 0.3f;
  smMid_ += (targetMid - smMid_) * 0.3f;
  smHigh_ += (targetHigh - smHigh_) * 0.3f;
  if (std::fabs(smLow_ - appliedLow_) > 0.02f) {
    lowL_.setLowShelf(kSampleRate, kEqLowHz, smLow_);
    lowR_.setLowShelf(kSampleRate, kEqLowHz, smLow_);
    appliedLow_ = smLow_;
  }
  if (std::fabs(smMid_ - appliedMid_) > 0.02f) {
    midL_.setPeaking(kSampleRate, kEqMidHz, kEqMidQ, smMid_);
    midR_.setPeaking(kSampleRate, kEqMidHz, kEqMidQ, smMid_);
    appliedMid_ = smMid_;
  }
  if (std::fabs(smHigh_ - appliedHigh_) > 0.02f) {
    highL_.setHighShelf(kSampleRate, kEqHighHz, smHigh_);
    highR_.setHighShelf(kSampleRate, kEqHighHz, smHigh_);
    appliedHigh_ = smHigh_;
  }

  const int total = track->frames();
  const int16_t* pcm = track->samples.data();
  const bool looping = loopActive && loopEnd > loopStart + 8.0;
  const double loopLen = looping ? (loopEnd - loopStart) : 0.0;
  bool finished = false;
  float peakL = 0.0f, peakR = 0.0f;

  for (int i = 0; i < frames; ++i) {
    if (scratchStill) break;
    if (looping && pos >= loopEnd) pos = loopStart + std::fmod(pos - loopEnd, loopLen);
    if (looping && pos < loopStart) pos = loopEnd - std::fmod(loopStart - pos, loopLen);
    int idx = static_cast<int>(pos);
    if (idx < 0) {
      pos = 0.0;
      idx = 0;
    }
    if (idx >= total - 1) {
      if (scratching) {
        // Clamp at the very end of the track while scratching instead of
        // treating it as playback finished.
        pos = std::max(0.0, static_cast<double>(total - 2));
        idx = total - 2;
      } else {
        finished = true;
        break;
      }
    }
    const float frac = static_cast<float>(pos - idx);
    const float l0 = pcm[2 * idx] * (1.0f / 32768.0f);
    const float l1 = pcm[2 * (idx + 1)] * (1.0f / 32768.0f);
    const float r0 = pcm[2 * idx + 1] * (1.0f / 32768.0f);
    const float r1 = pcm[2 * (idx + 1) + 1] * (1.0f / 32768.0f);
    float l = l0 + (l1 - l0) * frac;
    float r = r0 + (r1 - r0) * frac;

    l = highL_.process(midL_.process(lowL_.process(l)));
    r = highR_.process(midR_.process(lowR_.process(r)));

    l *= gain;
    r *= gain;
    outL[i] += l;
    outR[i] += r;
    const float al = std::fabs(l), ar = std::fabs(r);
    if (al > peakL) peakL = al;
    if (ar > peakR) peakR = ar;

    pos += step;
  }

  if (finished) {
    pos = 0.0;
  }

  {
    std::lock_guard<std::mutex> lock(mtx_);
    if (gen_ == gen) {
      pos_ = pos;
      if (finished) playing_ = false;
    }
  }

  // Peak meters with a short hold/decay so the UI can display them.
  meterL_.store(std::max(peakL, meterL_.load() * 0.86f));
  meterR_.store(std::max(peakR, meterR_.load() * 0.86f));
}

}  // namespace nx
