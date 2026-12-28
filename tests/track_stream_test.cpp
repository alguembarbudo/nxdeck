#include "track_stream.h"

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

void testIncrementalDecodeAndBackpressure() {
  assert(createWaveFile());
  nx::PcmStreamBuffer<> stream;
  std::uint32_t received = 0;
  bool samplesMatch = true;
  std::array<nx::PcmFrame, 512> block{};

  // Start the consumer first so the decoder can fill the bounded ring and
  // then experience real back-pressure once the default 2.73s queue is full.
  std::thread consumer([&]() {
    while (!stream.finished()) {
      const nx::PcmPullResult pulled = stream.pull(block.data(), block.size());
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

  nx::StreamDecodeResult decode;
  std::thread decoder([&]() {
    decode = nx::decodeFileToPcmStream(kWavePath, stream);
  });

  decoder.join();
  consumer.join();
  std::remove(kWavePath);

  assert(decode.ok);
  assert(!decode.cancelled);
  assert(decode.error.empty());
  assert(decode.framesDecoded == kFrameCount);
  assert(received == kFrameCount);
  assert(samplesMatch);
  assert(decode.durationSeconds > 3.3 && decode.durationSeconds < 3.4);
  assert(stream.finished());
}

}  // namespace

int main() {
  assert(SDL_Init(0) == 0);
  testIncrementalDecodeAndBackpressure();
  SDL_Quit();
  std::puts("track_stream_test: incremental FFmpeg decode passed");
  return 0;
}
