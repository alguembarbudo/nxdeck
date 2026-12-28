#pragma once

#include <cmath>

namespace nx {

constexpr float kPi = 3.14159265358979323846f;
constexpr int kSampleRate = 48000;

struct StereoSample {
  float l;
  float r;
};

// Transposed Direct Form II biquad.
struct Biquad {
  float b0 = 1.0f, b1 = 0.0f, b2 = 0.0f, a1 = 0.0f, a2 = 0.0f;
  float z1 = 0.0f, z2 = 0.0f;

  inline float process(float x) {
    float y = b0 * x + z1;
    z1 = b1 * x - a1 * y + z2;
    z2 = b2 * x - a2 * y;
    return y;
  }

  void reset() {
    z1 = 0.0f;
    z2 = 0.0f;
  }

  void setIdentity() {
    b0 = 1.0f;
    b1 = b2 = a1 = a2 = 0.0f;
  }

  // RBJ low shelf, slope S = 1.
  void setLowShelf(float sampleRate, float freq, float gainDb) {
    const float A = std::pow(10.0f, gainDb / 40.0f);
    const float w0 = 2.0f * kPi * freq / sampleRate;
    const float cosw = std::cos(w0);
    const float sinw = std::sin(w0);
    const float alpha = sinw * 0.5f * 1.41421356237f;
    const float sqrtA = std::sqrt(A);
    const float a0 = (A + 1.0f) + (A - 1.0f) * cosw + 2.0f * sqrtA * alpha;
    b0 = A * ((A + 1.0f) - (A - 1.0f) * cosw + 2.0f * sqrtA * alpha) / a0;
    b1 = 2.0f * A * ((A - 1.0f) - (A + 1.0f) * cosw) / a0;
    b2 = A * ((A + 1.0f) - (A - 1.0f) * cosw - 2.0f * sqrtA * alpha) / a0;
    a1 = -2.0f * ((A - 1.0f) + (A + 1.0f) * cosw) / a0;
    a2 = ((A + 1.0f) + (A - 1.0f) * cosw - 2.0f * sqrtA * alpha) / a0;
  }

  // RBJ high shelf, slope S = 1.
  void setHighShelf(float sampleRate, float freq, float gainDb) {
    const float A = std::pow(10.0f, gainDb / 40.0f);
    const float w0 = 2.0f * kPi * freq / sampleRate;
    const float cosw = std::cos(w0);
    const float sinw = std::sin(w0);
    const float alpha = sinw * 0.5f * 1.41421356237f;
    const float sqrtA = std::sqrt(A);
    const float a0 = (A + 1.0f) - (A - 1.0f) * cosw + 2.0f * sqrtA * alpha;
    b0 = A * ((A + 1.0f) + (A - 1.0f) * cosw + 2.0f * sqrtA * alpha) / a0;
    b1 = -2.0f * A * ((A - 1.0f) + (A + 1.0f) * cosw) / a0;
    b2 = A * ((A + 1.0f) + (A - 1.0f) * cosw - 2.0f * sqrtA * alpha) / a0;
    a1 = 2.0f * ((A - 1.0f) - (A + 1.0f) * cosw) / a0;
    a2 = ((A + 1.0f) - (A - 1.0f) * cosw - 2.0f * sqrtA * alpha) / a0;
  }

  // RBJ peaking EQ.
  void setPeaking(float sampleRate, float freq, float q, float gainDb) {
    const float A = std::pow(10.0f, gainDb / 40.0f);
    const float w0 = 2.0f * kPi * freq / sampleRate;
    const float cosw = std::cos(w0);
    const float sinw = std::sin(w0);
    const float alpha = sinw / (2.0f * q);
    const float a0 = 1.0f + alpha / A;
    b0 = (1.0f + alpha * A) / a0;
    b1 = (-2.0f * cosw) / a0;
    b2 = (1.0f - alpha * A) / a0;
    a1 = (-2.0f * cosw) / a0;
    a2 = (1.0f - alpha / A) / a0;
  }
};

// Constant-power crossfader gains for xfade in [-1 (A), +1 (B)].
inline void crossfaderGains(float xfade, float& gainA, float& gainB) {
  const float t = (xfade + 1.0f) * 0.25f * kPi;
  gainA = std::cos(t);
  gainB = std::sin(t);
}

inline float softClip(float x) {
  // Symmetric, bounded soft knee. Keep the normal operating range linear;
  // transition smoothly to unity at |x| == 1.25.
  constexpr float kLinearLimit = 0.75f;
  constexpr float kKneeWidth = 0.5f;
  const float magnitude = std::fabs(x);
  if (magnitude <= kLinearLimit) return x;
  if (magnitude >= kLinearLimit + kKneeWidth) return x < 0.0f ? -1.0f : 1.0f;

  const float u = magnitude - kLinearLimit;
  const float limited = kLinearLimit + u - (u * u) / (2.0f * kKneeWidth);
  return x < 0.0f ? -limited : limited;
}

}  // namespace nx
