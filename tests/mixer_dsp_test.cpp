#include "mixer_dsp.h"

#include <cassert>
#include <cmath>
#include <cstdio>

namespace {

bool near(float a, float b, float eps = 1.0e-4f) {
  return std::fabs(a - b) <= eps;
}

void testCrossfaderEndpointsAndPower() {
  float a = 0.0f;
  float b = 0.0f;
  nx::crossfaderGains(-1.0f, a, b);
  assert(near(a, 1.0f));
  assert(near(b, 0.0f));

  nx::crossfaderGains(1.0f, a, b);
  assert(near(a, 0.0f));
  assert(near(b, 1.0f));

  for (int i = 0; i <= 200; ++i) {
    const float x = -1.0f + static_cast<float>(i) / 100.0f;
    nx::crossfaderGains(x, a, b);
    assert(near(a * a + b * b, 1.0f, 2.0e-4f));
  }
}

void testSoftClip() {
  assert(near(nx::softClip(0.0f), 0.0f));
  assert(near(nx::softClip(0.25f), 0.25f));
  assert(near(nx::softClip(0.5f), 0.5f));
  assert(near(nx::softClip(0.75f), 0.75f));
  assert(near(nx::softClip(-0.5f), -0.5f));
  assert(near(nx::softClip(1.25f), 1.0f));
  assert(near(nx::softClip(-1.25f), -1.0f));
  assert(near(nx::softClip(4.0f), 1.0f));
  assert(near(nx::softClip(-4.0f), -1.0f));

  float previous = -1.0f;
  for (int i = -400; i <= 400; ++i) {
    const float input = static_cast<float>(i) / 200.0f;
    const float output = nx::softClip(input);
    assert(std::isfinite(output));
    assert(output >= -1.0f && output <= 1.0f);
    assert(output >= previous - 1.0e-6f);
    assert(near(output, -nx::softClip(-input)));
    previous = output;
  }
}

}  // namespace

int main() {
  testCrossfaderEndpointsAndPower();
  testSoftClip();
  std::puts("mixer_dsp_test: all checks passed");
  return 0;
}
