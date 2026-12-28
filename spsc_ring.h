#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace nx {

// Bounded single-producer/single-consumer ring. One thread may call write()
// and one other thread may call read(); multiple producers or consumers are
// not supported. The ring never allocates, blocks, or takes a mutex.
template <typename T, std::size_t Capacity>
class SpscRing {
  static_assert(Capacity >= 2, "SpscRing capacity must be at least two");
  static_assert((Capacity & (Capacity - 1)) == 0, "SpscRing capacity must be a power of two");
  static_assert(Capacity < (std::size_t{1} << 31), "SpscRing capacity must be below 2^31");
  static_assert(std::is_trivially_copyable<T>::value, "SpscRing items must be trivially copyable");
  static_assert(std::atomic<std::uint32_t>::is_always_lock_free,
                "SpscRing requires lock-free 32-bit atomics on this target");

 public:
  SpscRing() = default;
  SpscRing(const SpscRing&) = delete;
  SpscRing& operator=(const SpscRing&) = delete;

  // Producer side. Returns the number of items accepted; a full ring never
  // blocks the producer, so the caller can apply its own back-pressure policy.
  std::size_t write(const T* source, std::size_t count) noexcept {
    if (source == nullptr || count == 0) return 0;

    const std::uint32_t writeIndex = writeIndex_.load(std::memory_order_relaxed);
    const std::uint32_t readIndex = readIndex_.load(std::memory_order_acquire);
    const std::uint32_t used = writeIndex - readIndex;
    if (used >= Capacity) return 0;

    const std::size_t accepted = std::min(count, Capacity - used);
    for (std::size_t i = 0; i < accepted; ++i) {
      items_[(writeIndex + static_cast<std::uint32_t>(i)) & kMask] = source[i];
    }
    writeIndex_.store(writeIndex + static_cast<std::uint32_t>(accepted), std::memory_order_release);
    return accepted;
  }

  bool tryWrite(const T& item) noexcept { return write(&item, 1) == 1; }

  // Consumer side. Returns the number of items read; an empty ring never
  // blocks the consumer. Audio callbacks should output silence on underrun.
  std::size_t read(T* destination, std::size_t count) noexcept {
    if (destination == nullptr || count == 0) return 0;

    const std::uint32_t readIndex = readIndex_.load(std::memory_order_relaxed);
    const std::uint32_t writeIndex = writeIndex_.load(std::memory_order_acquire);
    const std::uint32_t available = writeIndex - readIndex;
    if (available == 0 || available > Capacity) return 0;

    const std::size_t taken = std::min(count, static_cast<std::size_t>(available));
    for (std::size_t i = 0; i < taken; ++i) {
      destination[i] = items_[(readIndex + static_cast<std::uint32_t>(i)) & kMask];
    }
    readIndex_.store(readIndex + static_cast<std::uint32_t>(taken), std::memory_order_release);
    return taken;
  }

  bool tryRead(T& item) noexcept { return read(&item, 1) == 1; }

  // Approximate diagnostic snapshots. Do not use these to make correctness
  // decisions; read()/write() perform their own ownership-safe checks.
  std::size_t readable() const noexcept {
    const std::uint32_t writeIndex = writeIndex_.load(std::memory_order_acquire);
    const std::uint32_t readIndex = readIndex_.load(std::memory_order_acquire);
    const std::uint32_t count = writeIndex - readIndex;
    return count <= Capacity ? count : 0;
  }

  std::size_t writable() const noexcept {
    const std::size_t count = readable();
    return Capacity - count;
  }

  static constexpr std::size_t capacity() noexcept { return Capacity; }

 private:
  static constexpr std::uint32_t kMask = static_cast<std::uint32_t>(Capacity - 1);
  alignas(64) std::atomic<std::uint32_t> writeIndex_{0};
  alignas(64) std::atomic<std::uint32_t> readIndex_{0};
  alignas(64) std::array<T, Capacity> items_{};
};

}  // namespace nx
