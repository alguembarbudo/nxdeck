#pragma once

#include <cstdint>
#include <type_traits>

#include "spsc_ring.h"

namespace nx {

// Commands crossing from the UI/control thread to one deck's audio callback.
// This is a value-only protocol: never put strings, owning pointers, STL
// containers, or shared_ptrs in this structure.
enum class AudioCommandType : std::uint8_t {
  LoadSession,
  UnloadSession,
  Play,
  Pause,
  Stop,
  Cue,
  Seek,
  SetLoop,
  SetScratch,
  SetRate,
  SetVolume,
  SetEq,
};

// LoadSession.flags bit 0 requests playback immediately after the callback
// swaps to the prebuffered replacement session.
inline constexpr std::uint8_t kAudioCommandFlagStartPlaying = 1u << 0;

struct AudioCommand {
  std::uint64_t generation = 0;
  std::uint64_t frame = 0;
  std::uint64_t frameEnd = 0;
  float value = 0.0f;
  float value2 = 0.0f;
  float value3 = 0.0f;
  std::uint16_t sessionSlot = 0;
  AudioCommandType type = AudioCommandType::Pause;
  std::uint8_t flags = 0;
};

static_assert(std::is_trivially_copyable<AudioCommand>::value,
              "Audio commands must be safe to copy through the SPSC queue");
static_assert(std::is_standard_layout<AudioCommand>::value,
              "Audio commands must have a stable plain-data layout");

// One queue per deck: exactly one UI producer and one audio-callback consumer.
// Session slots are indices into an engine-owned registry; generation numbers
// provide stale-command rejection and safe replacement acknowledgement.
template <std::size_t Capacity = 64>
using DeckCommandQueue = SpscRing<AudioCommand, Capacity>;

inline bool acceptsGeneration(const AudioCommand& command,
                              std::uint64_t activeGeneration) noexcept {
  // A load is the only forward transition. Reject old/replayed loads; unload
  // and all transport/control commands must target the currently active deck.
  if (command.type == AudioCommandType::LoadSession) {
    return command.generation > activeGeneration;
  }
  return command.generation == activeGeneration;
}

}  // namespace nx
