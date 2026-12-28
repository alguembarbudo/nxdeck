#include "pcm_stream_buffer.h"

#include <array>
#include <atomic>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <thread>
#include <type_traits>

namespace {

void testBoundedPcmAndSilenceFill() {
  nx::PcmStreamBuffer<4> stream;
  static_assert(std::is_trivially_copyable<nx::PcmFrame>::value, "PCM frame is a value type");

  const std::array<nx::PcmFrame, 3> input{{{100, -100}, {200, -200}, {300, -300}}};
  assert(stream.capacityFrames() == 4);
  assert(stream.write(input.data(), input.size()) == 3);
  assert(stream.readableFrames() == 3);

  std::array<nx::PcmFrame, 4> output{};
  const auto pulled = stream.pull(output.data(), output.size());
  assert(pulled.framesRead == 3);
  assert(pulled.framesSilenced == 1);
  assert(!pulled.endOfStream);
  assert(output[0].left == 100 && output[0].right == -100);
  assert(output[2].left == 300 && output[2].right == -300);
  assert(output[3].left == 0 && output[3].right == 0);
  assert(stream.underrunFrames() == 1);
}

void testEofAfterFinalFramesIsNotUnderrun() {
  nx::PcmStreamBuffer<4> stream;
  const nx::PcmFrame finalFrames[] = {{1234, -1234}, {2345, -2345}};
  assert(stream.write(finalFrames, 2) == 2);
  stream.finish();
  assert(!stream.finished());

  std::array<nx::PcmFrame, 4> output{};
  const auto pulled = stream.pull(output.data(), output.size());
  assert(pulled.framesRead == 2);
  assert(pulled.framesSilenced == 2);
  assert(pulled.endOfStream);
  assert(output[2].left == 0 && output[2].right == 0);
  assert(stream.underrunFrames() == 0);
  assert(stream.finished());
  assert(stream.write(finalFrames, 1) == 0);
}

void testFullRingAndWraparound() {
  nx::PcmStreamBuffer<4> stream;
  const nx::PcmFrame first[] = {{1, 11}, {2, 22}, {3, 33}, {4, 44}};
  assert(stream.write(first, 4) == 4);
  assert(stream.write(first, 1) == 0);

  nx::PcmFrame consumed[3]{};
  auto pulled = stream.pull(consumed, 3);
  assert(pulled.framesRead == 3);
  assert(consumed[0].left == 1 && consumed[2].left == 3);

  const nx::PcmFrame second[] = {{5, 55}, {6, 66}, {7, 77}};
  assert(stream.write(second, 3) == 3);

  nx::PcmFrame rest[4]{};
  pulled = stream.pull(rest, 4);
  assert(pulled.framesRead == 4);
  assert(rest[0].left == 4 && rest[1].left == 5 &&
         rest[2].left == 6 && rest[3].left == 7);
  assert(stream.underrunFrames() == 1);
}

void testConcurrentProducerConsumer() {
  constexpr std::uint32_t kFrames = 300000;
  nx::PcmStreamBuffer<1024> stream;
  std::atomic<bool> consumerOk{true};

  std::thread producer([&stream]() {
    std::uint32_t next = 0;
    std::array<nx::PcmFrame, 64> block{};
    while (next < kFrames) {
      const std::size_t count = (kFrames - next < block.size()) ? (kFrames - next) : block.size();
      for (std::size_t i = 0; i < count; ++i) {
        block[i].left = static_cast<std::int16_t>((next + i) & 0x7fff);
        block[i].right = static_cast<std::int16_t>(-block[i].left);
      }
      const std::size_t written = stream.write(block.data(), count);
      next += static_cast<std::uint32_t>(written);
      if (written == 0) std::this_thread::yield();
    }
    stream.finish();
  });

  std::thread consumer([&stream, &consumerOk]() {
    std::uint32_t received = 0;
    std::array<nx::PcmFrame, 64> block{};
    while (!stream.finished()) {
      const auto pulled = stream.pull(block.data(), block.size());
      for (std::size_t i = 0; i < pulled.framesRead; ++i) {
        const auto expected = static_cast<std::int16_t>(received & 0x7fff);
        if (block[i].left != expected || block[i].right != static_cast<std::int16_t>(-expected)) {
          consumerOk.store(false, std::memory_order_relaxed);
        }
        ++received;
      }
      if (pulled.framesRead == 0) std::this_thread::yield();
    }
    if (received != kFrames) consumerOk.store(false, std::memory_order_relaxed);
  });

  producer.join();
  consumer.join();
  assert(consumerOk.load(std::memory_order_relaxed));
  assert(stream.underrunFrames() > 0);  // consumer deliberately polls between producer blocks
}

}  // namespace

int main() {
  testBoundedPcmAndSilenceFill();
  testEofAfterFinalFramesIsNotUnderrun();
  testFullRingAndWraparound();
  testConcurrentProducerConsumer();
  std::puts("pcm_stream_buffer_test: all checks passed");
  return 0;
}
