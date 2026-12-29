#include "track_session.h"

#include <SDL.h>

#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <thread>

namespace {

constexpr std::uint32_t kSampleRate = 48000;
constexpr std::uint32_t kFrameCount = 160000;
const char* kWavePath = "nxdeck_track_stream_test.wav";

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

std::int16_t expectedLeft(std::uint32_t frame) {
  return static_cast<std::int16_t>(static_cast<int>((frame * 37u) % 40001u) - 20000);
}

std::int16_t expectedRight(std::uint32_t frame) {
  return static_cast<std::int16_t>(static_cast<int>((frame * 13u) % 30001u) - 15000);
}

bool createWaveFile() {
  const std::uint32_t dataBytes = kFrameCount * 2u * sizeof(std::int16_t);
  std::ofstream file(kWavePath, std::ios::binary | std::ios::trunc);
  if (!file) return false;

  file.write("RIFF", 4);
  writeU32(file, 36u + dataBytes);
  file.write("WAVE", 4);
  file.write("fmt ", 4);
  writeU32(file, 16);
  writeU16(file, 1);  // PCM
  writeU16(file, 2);  // stereo
  writeU32(file, kSampleRate);
  writeU32(file, kSampleRate * 2u * sizeof(std::int16_t));
  writeU16(file, 2u * sizeof(std::int16_t));
  writeU16(file, 16);
  file.write("data", 4);
  writeU32(file, dataBytes);

  for (std::uint32_t frame = 0; frame < kFrameCount; ++frame) {
    writeU16(file, static_cast<std::uint16_t>(expectedLeft(frame)));
    writeU16(file, static_cast<std::uint16_t>(expectedRight(frame)));
  }
  return file.good();
}

void drainAfterCancellation(nx::TrackSession& session) {
  std::array<nx::PcmFrame, 512> discard{};
  while (!session.pcm().finished()) {
    const auto pulled = session.pcm().pull(discard.data(), discard.size());
    if (pulled.framesRead == 0) std::this_thread::yield();
  }
}

void testIncrementalDecodeAndBackpressure() {
  assert(createWaveFile());
  nx::TrackSession session;
  assert(session.start(kWavePath, 21));
  assert(session.generation() == 21);
  assert(session.title() == "nxdeck_track_stream_test");

  std::uint32_t received = 0;
  bool samplesMatch = true;
  std::array<nx::PcmFrame, 512> block{};

  // Consumer drains while the decoder publishes more than the ring can hold.
  std::thread consumer([&]() {
    while (!session.pcm().finished()) {
      const nx::PcmPullResult pulled = session.pcm().pull(block.data(), block.size());
      for (std::size_t i = 0; i < pulled.framesRead; ++i) {
        if (received >= kFrameCount ||
            block[i].left != expectedLeft(received) ||
            block[i].right != expectedRight(received)) {
          samplesMatch = false;
        }
        ++received;
      }
      if (pulled.framesRead == 0) std::this_thread::yield();
    }
  });

  const bool decoded = session.wait();
  consumer.join();
  const nx::StreamDecodeResult& result = session.result();
  std::remove(kWavePath);

  assert(decoded);
  assert(session.state() == nx::TrackSessionState::Finished);
  assert(result.ok && !result.cancelled && result.error.empty());
  assert(result.framesDecoded == kFrameCount);
  assert(received == kFrameCount);
  assert(samplesMatch);
  assert(result.title == "nxdeck_track_stream_test");
  assert(result.durationSeconds > 3.3 && result.durationSeconds < 3.4);
  assert(session.durationSeconds() > 3.3 && session.durationSeconds() < 3.4);
  assert(session.pcm().finished());
}

void testExactOutputFrameStartOffset() {
  assert(createWaveFile());
  constexpr std::uint32_t kStartFrame = 12345;
  nx::TrackSession session;
  assert(session.start(kWavePath, 23, kStartFrame));
  assert(session.startFrame() == kStartFrame);

  std::uint32_t received = 0;
  bool samplesMatch = true;
  std::array<nx::PcmFrame, 512> block{};
  while (!session.pcm().finished()) {
    const nx::PcmPullResult pulled = session.pcm().pull(block.data(), block.size());
    for (std::size_t i = 0; i < pulled.framesRead; ++i) {
      const std::uint32_t expectedFrame = kStartFrame + received;
      if (expectedFrame >= kFrameCount ||
          block[i].left != expectedLeft(expectedFrame) ||
          block[i].right != expectedRight(expectedFrame)) {
        samplesMatch = false;
      }
      ++received;
    }
    if (pulled.framesRead == 0) std::this_thread::yield();
  }

  assert(session.wait());
  assert(session.result().ok);
  assert(samplesMatch);
  assert(received == kFrameCount - kStartFrame);
  std::remove(kWavePath);
}

void testCancelWhileRingIsFull() {
  assert(createWaveFile());
  nx::TrackSession session;
  assert(session.start(kWavePath, 22));

  // No consumer: wait until the bounded ring is full and the worker is forced
  // to apply back-pressure, then cancel it. The worker must poll cancellation
  // off the audio thread and the reaper-side join must complete cleanly.
  for (int attempt = 0; attempt < 2000 &&
       session.pcm().readableFrames() < session.pcm().capacityFrames(); ++attempt) {
    assert(!session.workerDone());
    SDL_Delay(1);
  }
  assert(session.pcm().readableFrames() == session.pcm().capacityFrames());

  session.requestCancel();
  assert(!session.wait());
  assert(session.state() == nx::TrackSessionState::Cancelled);
  assert(session.result().cancelled);
  drainAfterCancellation(session);
  assert(session.pcm().finished());
  std::remove(kWavePath);
}

}  // namespace

int main() {
  assert(SDL_Init(0) == 0);
  testIncrementalDecodeAndBackpressure();
  testExactOutputFrameStartOffset();
  testCancelWhileRingIsFull();
  SDL_Quit();
  std::puts("track_session_test: decode, exact frame offset, back-pressure and cancellation passed");
  return 0;
}
