#include "audio_command.h"

#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <type_traits>

namespace {

void testCommandIsPlainData() {
  static_assert(std::is_trivially_copyable<nx::AudioCommand>::value, "plain-data command");
  static_assert(std::is_standard_layout<nx::AudioCommand>::value, "standard layout");

  nx::AudioCommand command;
  command.type = nx::AudioCommandType::SetLoop;
  command.generation = 42;
  command.frame = 1200;
  command.frameEnd = 2400;
  command.flags = 1;

  nx::AudioCommand copy{};
  copy = command;
  assert(copy.type == nx::AudioCommandType::SetLoop);
  assert(copy.generation == 42);
  assert(copy.frame == 1200);
  assert(copy.frameEnd == 2400);
  assert(copy.flags == 1);
}

void testQueueIsBoundedAndFifo() {
  nx::DeckCommandQueue<4> queue;
  std::array<nx::AudioCommand, 4> commands{};
  for (std::uint64_t i = 0; i < commands.size(); ++i) {
    commands[i].type = nx::AudioCommandType::Seek;
    commands[i].generation = 7;
    commands[i].frame = i * 100;
    assert(queue.tryWrite(commands[i]));
  }
  nx::AudioCommand overflow{};
  assert(!queue.tryWrite(overflow));

  for (std::uint64_t i = 0; i < commands.size(); ++i) {
    nx::AudioCommand received{};
    assert(queue.tryRead(received));
    assert(received.frame == i * 100);
    assert(received.generation == 7);
  }
  assert(!queue.tryRead(overflow));
}

void testGenerationFiltering() {
  nx::AudioCommand seek{};
  seek.type = nx::AudioCommandType::Seek;
  seek.generation = 10;
  assert(nx::acceptsGeneration(seek, 10));
  assert(!nx::acceptsGeneration(seek, 11));

  nx::AudioCommand unload{};
  unload.type = nx::AudioCommandType::UnloadSession;
  unload.generation = 10;
  assert(nx::acceptsGeneration(unload, 10));
  assert(!nx::acceptsGeneration(unload, 9));

  nx::AudioCommand load{};
  load.type = nx::AudioCommandType::LoadSession;
  load.generation = 11;
  load.sessionSlot = 3;
  assert(nx::acceptsGeneration(load, 10));
  assert(!nx::acceptsGeneration(load, 11));
  assert(!nx::acceptsGeneration(load, 12));
}

}  // namespace

int main() {
  testCommandIsPlainData();
  testQueueIsBoundedAndFifo();
  testGenerationFiltering();
  std::puts("audio_command_test: all checks passed");
  return 0;
}
