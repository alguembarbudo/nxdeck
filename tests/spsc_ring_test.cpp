#include "spsc_ring.h"

#include <array>
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <thread>

namespace {

void testEmptyFullAndWraparound() {
  nx::SpscRing<std::uint32_t, 4> ring;
  assert(ring.capacity() == 4);
  assert(ring.readable() == 0);
  assert(ring.writable() == 4);

  std::uint32_t value = 0;
  assert(!ring.tryRead(value));
  assert(ring.write(nullptr, 1) == 0);

  const std::array<std::uint32_t, 3> first{{1, 2, 3}};
  assert(ring.write(first.data(), first.size()) == 3);
  assert(ring.readable() == 3);

  std::array<std::uint32_t, 2> prefix{};
  assert(ring.read(prefix.data(), prefix.size()) == 2);
  assert(prefix[0] == 1 && prefix[1] == 2);

  const std::array<std::uint32_t, 3> second{{4, 5, 6}};
  assert(ring.write(second.data(), second.size()) == 3);
  assert(!ring.tryWrite(7));

  std::array<std::uint32_t, 4> rest{};
  assert(ring.read(rest.data(), rest.size()) == 4);
  assert((rest == std::array<std::uint32_t, 4>{{3, 4, 5, 6}}));
  assert(ring.readable() == 0);
  assert(ring.writable() == 4);
}

void testSingleItemOperations() {
  nx::SpscRing<std::uint32_t, 8> ring;
  for (std::uint32_t i = 0; i < 8; ++i) assert(ring.tryWrite(i + 10));
  assert(!ring.tryWrite(99));
  for (std::uint32_t i = 0; i < 8; ++i) {
    std::uint32_t value = 0;
    assert(ring.tryRead(value));
    assert(value == i + 10);
  }
  std::uint32_t value = 0;
  assert(!ring.tryRead(value));
}

void testConcurrentSequence() {
  constexpr std::uint32_t kItems = 500000;
  nx::SpscRing<std::uint32_t, 1024> ring;
  std::atomic<bool> consumerOk{true};

  std::thread producer([&ring]() {
    for (std::uint32_t expected = 0; expected < kItems; ++expected) {
      while (!ring.tryWrite(expected)) std::this_thread::yield();
    }
  });

  std::thread consumer([&ring, &consumerOk]() {
    for (std::uint32_t expected = 0; expected < kItems; ++expected) {
      std::uint32_t value = 0;
      while (!ring.tryRead(value)) std::this_thread::yield();
      if (value != expected) consumerOk.store(false, std::memory_order_relaxed);
    }
  });

  producer.join();
  consumer.join();
  assert(consumerOk.load(std::memory_order_relaxed));
  assert(ring.readable() == 0);
}

}  // namespace

int main() {
  testEmptyFullAndWraparound();
  testSingleItemOperations();
  testConcurrentSequence();
  std::puts("spsc_ring_test: all checks passed");
  return 0;
}
