#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace nx {

// A fully decoded track: interleaved stereo signed 16-bit PCM at 48 kHz.
// Decoding to memory (instead of streaming) keeps the audio callback simple
// and deterministic, makes seeking sample-accurate, and lets us compute the
// waveform overview and BPM estimate once at load time.
struct TrackPcm {
  std::string path;
  std::string title;
  std::vector<int16_t> samples;  // L,R,L,R,... at kSampleRate
  double duration = 0.0;         // seconds
  double bpm = 0.0;              // estimated base BPM, 0 if unknown
  std::vector<float> peaks;      // normalized 0..1 waveform overview
  std::vector<float> lowPeaks;   // low-frequency band overview (for colored waveform)
  bool valid = false;

  int frames() const { return static_cast<int>(samples.size() / 2); }
};

struct LoadResult {
  std::shared_ptr<TrackPcm> track;
  std::string error;
};

// Decodes an audio file with FFmpeg (libavformat/libavcodec/libswresample).
// If cancel is non-null and becomes true, decoding aborts early.
LoadResult loadTrackPcm(const std::string& path, const std::atomic<bool>* cancel = nullptr);

}  // namespace nx
