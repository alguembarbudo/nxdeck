#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace nx {

// Fixed-capacity ownership table for decoder sessions. The control thread
// publishes a session before enqueueing its LoadSession command. The audio
// thread resolves it only after consuming that command through the SPSC queue.
// A slot cannot be reused until the audio thread acknowledges retirement.
template <typename Session, std::size_t Capacity = 8>
class AudioSessionRegistry {
  static_assert(Capacity > 0, "Session registry must have at least one slot");
  static_assert(Capacity < std::numeric_limits<std::uint16_t>::max(),
                "Session registry capacity must fit the command slot field");
  static_assert(std::atomic<std::uint32_t>::is_always_lock_free,
                "Audio session acknowledgements require lock-free 32-bit atomics");

 public:
  static constexpr std::uint16_t kInvalidSlot = std::numeric_limits<std::uint16_t>::max();

  AudioSessionRegistry() = default;
  AudioSessionRegistry(const AudioSessionRegistry&) = delete;
  AudioSessionRegistry& operator=(const AudioSessionRegistry&) = delete;

  // Control/reaper thread only. Publish before enqueueing the command that
  // carries this slot and generation. Returns kInvalidSlot when all slots are
  // occupied; it never evicts a session still visible to the audio thread.
  std::uint16_t publish(Session* session, std::uint64_t generation) noexcept {
    if (session == nullptr || generation == 0) return kInvalidSlot;
    for (std::size_t i = 0; i < Capacity; ++i) {
      Slot& slot = slots_[i];
      if (slot.session == nullptr) {
        slot.generation = generation;
        slot.acknowledged.store(0, std::memory_order_relaxed);
        slot.session = session;
        return static_cast<std::uint16_t>(i);
      }
    }
    return kInvalidSlot;
  }

  // Audio thread only, after it has consumed the matching LoadSession command
  // from the UI-to-audio SPSC queue. The release/acquire edge on that queue
  // makes the preceding publish() writes visible here.
  Session* resolve(std::uint16_t index, std::uint64_t generation) noexcept {
    if (index >= Capacity) return nullptr;
    Slot& slot = slots_[index];
    if (slot.generation != generation) return nullptr;
    return slot.session;
  }

  // Audio thread only. Call only after playback has stopped dereferencing the
  // session. The acknowledgement is the ownership boundary for reclamation.
  bool acknowledgeRetired(std::uint16_t index, std::uint64_t generation) noexcept {
    if (index >= Capacity) return false;
    Slot& slot = slots_[index];
    if (slot.session == nullptr || slot.generation != generation) return false;
    slot.acknowledged.store(1, std::memory_order_release);
    return true;
  }

  // Control thread only, and only when the matching LoadSession command was
  // never enqueued. This rolls back a publication after a queue-capacity error;
  // it must never be used for a session visible to the audio thread.
  Session* discardUnqueued(std::uint16_t index, std::uint64_t generation) noexcept {
    if (index >= Capacity) return nullptr;
    Slot& slot = slots_[index];
    if (slot.session == nullptr || slot.generation != generation ||
        slot.acknowledged.load(std::memory_order_relaxed) != 0) {
      return nullptr;
    }
    Session* discarded = slot.session;
    slot.session = nullptr;
    slot.generation = 0;
    return discarded;
  }

  // Control/reaper thread only. Returns ownership to the caller once the
  // callback has acknowledged retirement; deletion/joining happens off audio.
  Session* reclaim(std::uint16_t index, std::uint64_t generation) noexcept {
    if (index >= Capacity) return nullptr;
    Slot& slot = slots_[index];
    if (slot.session == nullptr || slot.generation != generation ||
        slot.acknowledged.load(std::memory_order_acquire) == 0) {
      return nullptr;
    }

    Session* retired = slot.session;
    slot.session = nullptr;
    slot.generation = 0;
    slot.acknowledged.store(0, std::memory_order_relaxed);
    return retired;
  }

  static constexpr std::size_t capacity() noexcept { return Capacity; }

 private:
  struct Slot {
    Session* session = nullptr;
    std::uint64_t generation = 0;
    std::atomic<std::uint32_t> acknowledged{0};
  };

  std::array<Slot, Capacity> slots_{};
};

}  // namespace nx
