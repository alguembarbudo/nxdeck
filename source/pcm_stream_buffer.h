#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <type_traits>

#include "spsc_ring.h"

namespace nx {

// Interleaved stereo S16 at the engine's canonical 48 kHz rate.
// A frame is the indivisible publication/consumption unit.
struct PcmFrame {
  std::int16_t left = 0;
  std::int16_t right = 0;
};

static_assert(std::is_trivially_copyable<PcmFrame>::value,
              "PCM frames must be safe for lock-free ring transfer");
static_assert(sizeof(PcmFrame) == sizeof(std::int16_t) * 2,
              "PCM frames must not contain padding");

struct PcmPullResult {
  std::size_t framesRead = 0;
  std::size_t framesSilenced = 0;
  bool endOfStream = false;
};

// The default 131072-frame queue holds about 2.73 seconds / 512 KiB per deck.
// Choose another power-of-two capacity when a different latency/memory tradeoff
// is measured on the target hardware.
template <std::size_t CapacityFrames = (1u << 17)>
class PcmStreamBuffer {
  static_assert(CapacityFrames >= 2, "PCM stream capacity must be at least two frames");
  static_assert((CapacityFrames & (CapacityFrames - 1)) == 0,
                "PCM stream capacity must be a power of two");
  static_assert(std::atomic<std::uint32_t>::is_always_lock_free,
                "PCM stream requires lock-free 32-bit atomics on this target");

 public:
  PcmStreamBuffer() = default;
  PcmStreamBuffer(const PcmStreamBuffer&) = delete;
  PcmStreamBuffer& operator=(const PcmStreamBuffer&) = delete;

  // Decoder-worker side. Partial writes are expected when the bounded ring is
  // full; the producer must wait/retry off the audio thread. Only the producer
  // may call write() and finish(), in that order.
  std::size_t write(const PcmFrame* frames, std::size_t count) noexcept {
    if (ended_.load(std::memory_order_acquire)) return 0;
    return ring_.write(frames, count);
  }

  // Publish EOF only after the decoder has submitted every final frame.
  void finish() noexcept { ended_.store(1, std::memory_order_release); }

  // Audio-callback side. Always fills the requested output span. Missing
  // frames become silence; the callback never waits for the decoder.
  PcmPullResult pull(PcmFrame* destination, std::size_t count) noexcept {
    PcmPullResult result;
    if (destination == nullptr || count == 0) {
      result.endOfStream = ended_.load(std::memory_order_acquire) != 0 && ring_.readable() == 0;
      return result;
    }

    result.framesRead = ring_.read(destination, count);
    result.framesSilenced = count - result.framesRead;
    for (std::size_t i = result.framesRead; i < count; ++i) {
      destination[i] = PcmFrame{};
    }

    const bool ended = ended_.load(std::memory_order_acquire) != 0;
    if (result.framesSilenced != 0 && !ended) {
      underrunFrames_.fetch_add(static_cast<std::uint32_t>(result.framesSilenced),
                                std::memory_order_relaxed);
    }
    result.endOfStream = ended && ring_.readable() == 0;
    return result;
  }

  std::size_t readableFrames() const noexcept { return ring_.readable(); }
  std::size_t writableFrames() const noexcept { return ring_.writable(); }
  static constexpr std::size_t capacityFrames() noexcept { return CapacityFrames; }

  std::uint32_t underrunFrames() const noexcept {
    return underrunFrames_.load(std::memory_order_relaxed);
  }

  bool finished() const noexcept {
    return ended_.load(std::memory_order_acquire) != 0 && ring_.readable() == 0;
  }

 private:
  SpscRing<PcmFrame, CapacityFrames> ring_;
  alignas(64) std::atomic<std::uint32_t> underrunFrames_{0};
  alignas(64) std::atomic<std::uint32_t> ended_{0};
};

}  // namespace nx
