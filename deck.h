#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>

#include "mixer_dsp.h"
#include "track.h"

namespace nx {

// One virtual turntable / CDJ:
//  - owns a decoded track (shared, immutable PCM)
//  - transport: play/pause/cue/seek, 4-beat loop
//  - pitch: resampling rate (changes tempo and pitch, turntable style)
//  - channel strip: 3-band EQ (low shelf / peaking / high shelf) + volume
//
// Threading: renderAdd() runs on the SDL audio thread; every other method is
// called from the UI thread. A small mutex guards the transport snapshot; the
// per-sample loop runs without holding any lock.
class Deck {
 public:
  Deck();

  // --- Control (UI thread) ---
  bool load(std::shared_ptr<const TrackPcm> track);
  void unload();
  std::shared_ptr<const TrackPcm> track() const;

  void play();
  void pause();
  void togglePlay();
  void stop();                 // pause and return to cue point
  void cue();                  // jump to cue point (and stop if playing)
  void setCuePointHere();
  void seekSeconds(double sec);
  void nudgeSeek(double deltaSec);

  // Virtual platter / scratch. beginScratch grabs the virtual vinyl, then
  // scratchMoveSeconds() moves it by deltaSeconds of audio (positive =
  // forward), and endScratch() lets go: resumes playback if it was playing,
  // or stays paused at the new position.
  void beginScratch();
  void scratchMoveSeconds(double deltaSeconds);
  void endScratch();
  bool isScratching() const;

  void setRate(double rate);
  double rate() const { return rate_.load(); }
  void setBpmScale(double scale);
  void halveBpm();
  void doubleBpm();
  void syncToBpm(double otherBaseBpm);

  void setLoop4(bool on);
  void toggleLoop4();

  void setVolume(float v);
  float volume() const { return volume_.load(); }
  void setEq(float lowDb, float midDb, float highDb);
  float eqLowDb() const { return eqLowDb_.load(); }
  float eqMidDb() const { return eqMidDb_.load(); }
  float eqHighDb() const { return eqHighDb_.load(); }

  // --- Queries (UI thread) ---
  bool isPlaying() const;
  double positionSeconds() const;
  double duration() const;
  double cuePointSeconds() const;
  double loopStartSeconds() const;
  double loopEndSeconds() const;
  bool loopEnabled() const { return loopEnabled_.load(); }
  double bpmScale() const { return bpmScale_.load(); }
  double baseBpm() const;       // track BPM * bpmScale (no pitch rate)
  double effectiveBpm() const;  // baseBpm * rate
  float meterPeak() const;

  // --- Audio thread ---
  // Adds this deck's EQ'd, gain-scaled signal into outL/outR (frames samples).
  void renderAdd(float* outL, float* outR, int frames, float channelGain);

 private:
  mutable std::mutex mtx_;
  std::shared_ptr<const TrackPcm> track_;
  double pos_ = 0.0;          // source position in frames
  double cuePoint_ = 0.0;     // frames
  bool playing_ = false;
  bool loopActive_ = false;
  bool scratching_ = false;
  double loopStart_ = 0.0;    // frames
  double loopEnd_ = 0.0;      // frames
  double scratchTarget_ = 0.0;  // frames, where the virtual platter points
  uint64_t gen_ = 0;          // bumped by every transport discontinuity
  std::atomic<bool> resetFilters_{true};

  double normalizeScratchPosLocked(double pos) const;

  std::atomic<double> rate_{1.0};
  std::atomic<double> bpmScale_{1.0};
  std::atomic<bool> loopEnabled_{false};
  std::atomic<float> volume_{0.85f};
  std::atomic<float> eqLowDb_{0.0f};
  std::atomic<float> eqMidDb_{0.0f};
  std::atomic<float> eqHighDb_{0.0f};
  std::atomic<float> meterL_{0.0f};
  std::atomic<float> meterR_{0.0f};

  // Audio-thread-only state.
  Biquad lowL_, lowR_, midL_, midR_, highL_, highR_;
  float smLow_ = 0.0f, smMid_ = 0.0f, smHigh_ = 0.0f;
  float appliedLow_ = 999.0f, appliedMid_ = 999.0f, appliedHigh_ = 999.0f;
};

}  // namespace nx
