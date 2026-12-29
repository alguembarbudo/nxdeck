#include "audio_engine.h"

#include <SDL.h>

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <vector>

namespace {

constexpr std::uint32_t kSampleRate = 48000;
constexpr std::uint32_t kFrameCount = 4096;
const char* kWavePath = "nxdeck_audio_engine_stream_test.wav";

void writeU16(std::ofstream& file, std::uint16_t value) {
  const char bytes[2] = {static_cast<char>(value & 0xff),
                         static_cast<char>((value >> 8) & 0xff)};
  file.write(bytes, sizeof(bytes));
}

void writeU32(std::ofstream& file, std::uint32_t value) {
  const char bytes[4] = {static_cast<char>(value & 0xff),
                         static_cast<char>((value >> 8) & 0xff),
                         static_cast<char>((value >> 16) & 0xff),
                         static_cast<char>((value >> 24) & 0xff)};
  file.write(bytes, sizeof(bytes));
}

std::int16_t leftSample(std::uint32_t index) {
  return static_cast<std::int16_t>(static_cast<int>((index * 31u) % 12001u) - 6000);
}

std::int16_t rightSample(std::uint32_t index) {
  return static_cast<std::int16_t>(static_cast<int>((index * 17u) % 8001u) - 4000);
}

bool createWave() {
  const std::uint32_t dataBytes = kFrameCount * 2u * sizeof(std::int16_t);
  std::ofstream file(kWavePath, std::ios::binary | std::ios::trunc);
  if (!file) return false;
  file.write("RIFF", 4);
  writeU32(file, 36u + dataBytes);
  file.write("WAVE", 4);
  file.write("fmt ", 4);
  writeU32(file, 16);
  writeU16(file, 1);
  writeU16(file, 2);
  writeU32(file, kSampleRate);
  writeU32(file, kSampleRate * 2u * sizeof(std::int16_t));
  writeU16(file, 2u * sizeof(std::int16_t));
  writeU16(file, 16);
  file.write("data", 4);
  writeU32(file, dataBytes);
  for (std::uint32_t i = 0; i < kFrameCount; ++i) {
    writeU16(file, static_cast<std::uint16_t>(leftSample(i)));
    writeU16(file, static_cast<std::uint16_t>(rightSample(i)));
  }
  return file.good();
}

bool near(float a, float b, float tolerance = 3.0e-4f) {
  return std::fabs(a - b) <= tolerance;
}

void testAudioEngineRendersIncrementalStream() {
  assert(createWave());
  nx::AudioEngine engine;
  engine.setCrossfader(-1.0f);
  engine.setMasterVolume(1.0f);
  engine.deck(0).setVolume(1.0f);
  auto legacy = std::make_shared<nx::TrackPcm>();
  legacy->valid = true;
  legacy->samples.resize(64);
  legacy->duration = 64.0 / kSampleRate;
  assert(engine.deck(0).load(legacy));
  legacy.reset();
  assert(engine.deck(0).track());
  assert(engine.loadStream(0, kWavePath));
  assert(!engine.deck(0).track());  // Legacy whole-track PCM is released off-callback.
  assert(engine.streamSelected(0));

  for (int attempt = 0; attempt < 3000 &&
       engine.streamBufferedFrames(0) < kFrameCount; ++attempt) {
    SDL_Delay(1);
  }
  assert(engine.streamBufferedFrames(0) >= kFrameCount);
  assert(engine.streamReady(0));
  assert(engine.streamTitle(0) == "nxdeck_audio_engine_stream_test");
  assert(engine.streamDurationSeconds(0) > 0.08);
  assert(engine.playStream(0));

  std::vector<float> interleaved(static_cast<std::size_t>(kFrameCount) * 2, 0.0f);
  std::array<float, 512 * 2> block{};
  std::uint32_t rendered = 0;
  while (rendered < kFrameCount) {
    const int count = static_cast<int>(std::min<std::uint32_t>(512, kFrameCount - rendered));
    block.fill(0.0f);
    engine.render(block.data(), count);
    for (int i = 0; i < count; ++i) {
      interleaved[static_cast<std::size_t>(rendered + i) * 2] = block[static_cast<std::size_t>(i) * 2];
      interleaved[static_cast<std::size_t>(rendered + i) * 2 + 1] = block[static_cast<std::size_t>(i) * 2 + 1];
    }
    rendered += static_cast<std::uint32_t>(count);
  }

  for (std::uint32_t i = 0; i < kFrameCount; ++i) {
    const float expectedL = static_cast<float>(leftSample(i)) / 32768.0f * 1.4f;
    const float expectedR = static_cast<float>(rightSample(i)) / 32768.0f * 1.4f;
    assert(near(interleaved[static_cast<std::size_t>(i) * 2], expectedL));
    assert(near(interleaved[static_cast<std::size_t>(i) * 2 + 1], expectedR));
  }

  assert(engine.streamEnded(0));
  assert(!engine.streamPlaying(0));
  assert(engine.streamPositionSeconds(0) > 0.08);
  engine.reapStreamSessions();
  assert(engine.streamBufferedFrames(0) == 0);
  assert(engine.streamDurationSeconds(0) > 0.08);  // retained after reaping
  assert(engine.streamSelected(0));  // EOF holds the streamed selection; no legacy fallback.

  // Seek stages a replacement decoder and leaves the active transport intact
  // until the replacement has enough PCM (or clean EOF for this short WAV).
  assert(engine.seekStream(0, 0.03));
  for (int attempt = 0; attempt < 3000 && engine.streamBufferedFrames(0) == 0; ++attempt) {
    engine.reapStreamSessions();
    SDL_Delay(1);
  }
  assert(engine.streamBufferedFrames(0) > 0);
  engine.reapStreamSessions();  // promotes the prebuffered replacement
  std::array<float, 16> seekOutput{};
  engine.render(seekOutput.data(), 8);  // callback performs the session swap
  assert(!engine.streamPlaying(0));  // seek from EOF preserves the stopped state
  assert(engine.playStream(0));
  seekOutput.fill(0.0f);
  engine.render(seekOutput.data(), 8);
  constexpr std::uint32_t kSeekFrame = 3136;  // 65.33 ms clamped before EOF
  for (std::uint32_t i = 0; i < 8; ++i) {
    const float expectedL = static_cast<float>(leftSample(kSeekFrame + i)) / 32768.0f * 1.4f;
    const float expectedR = static_cast<float>(rightSample(kSeekFrame + i)) / 32768.0f * 1.4f;
    assert(near(seekOutput[static_cast<std::size_t>(i) * 2], expectedL));
    assert(near(seekOutput[static_cast<std::size_t>(i) * 2 + 1], expectedR));
  }
  assert(std::fabs(engine.streamPositionSeconds(0) -
                   static_cast<double>(kSeekFrame + 8) / kSampleRate) < 1.0e-6);
  assert(engine.setStreamCue(0));
  assert(engine.streamCueSet(0));
  assert(std::fabs(engine.streamCueSeconds(0) -
                   static_cast<double>(kSeekFrame + 8) / kSampleRate) < 1.0e-6);

  // A pending replacement can be cancelled safely by unload before the
  // callback ever sees its registry slot; worker join stays on control side.
  assert(engine.seekStream(0, 0.01));
  assert(engine.unloadStream(0));
  std::array<float, 16> tail{};
  engine.render(tail.data(), 8);
  assert(!engine.streamSelected(0));
  for (float sample : tail) assert(sample == 0.0f);

  // A local whole-track Deck can be loaded again after the stream is retired.
  auto local = std::make_shared<nx::TrackPcm>();
  local->valid = true;
  local->samples.resize(32);
  for (std::size_t i = 0; i < 16; ++i) {
    local->samples[i * 2] = 4000;
    local->samples[i * 2 + 1] = -4000;
  }
  local->duration = 16.0 / kSampleRate;
  assert(engine.deck(0).load(local));
  engine.deck(0).play();
  std::array<float, 16> legacyOutput{};
  engine.render(legacyOutput.data(), 8);
  for (int i = 0; i < 8; ++i) {
    assert(near(legacyOutput[static_cast<std::size_t>(i) * 2], 4000.0f / 32768.0f * 1.4f));
    assert(near(legacyOutput[static_cast<std::size_t>(i) * 2 + 1], -4000.0f / 32768.0f * 1.4f));
  }

  engine.shutdown();
  std::remove(kWavePath);
}

}  // namespace

int main() {
  assert(SDL_Init(0) == 0);
  testAudioEngineRendersIncrementalStream();
  SDL_Quit();
  std::puts("audio_engine_stream_test: AudioEngine callback path passed");
  return 0;
}
