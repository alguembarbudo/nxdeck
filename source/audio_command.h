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

inline bool isGenerationScoped(AudioCommandType type) noexcept {
  switch (type) {
    case AudioCommandType::Play:
    case AudioCommandType::Pause:
    case AudioCommandType::Stop:
    case AudioCommandType::Cue:
    case AudioCommandType::Seek:
    case AudioCommandType::SetLoop:
    case AudioCommandType::SetScratch:
    case AudioCommandType::SetRate:
    case AudioCommandType::SetVolume:
    case AudioCommandType::SetEq:
      return true;
    case AudioCommandType::LoadSession:
    case AudioCommandType::UnloadSession:
      return false;
  }
  return false;
}

inline bool targetsGeneration(const AudioCommand& command,
                              std::uint64_t activeGeneration) noexcept {
  return !isGenerationScoped(command.type) || command.generation == activeGeneration;
}

}  // namespace nx
