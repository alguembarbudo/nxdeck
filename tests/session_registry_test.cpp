#include "audio_command.h"
#include "session_registry.h"

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <thread>

namespace {

struct FakeSession {
  int id = 0;
};

void testCannotReclaimBeforeAudioAcknowledges() {
  nx::AudioSessionRegistry<FakeSession, 2> registry;
  FakeSession first{1};

  const std::uint16_t slot = registry.publish(&first, 10);
  assert((slot != nx::AudioSessionRegistry<FakeSession, 2>::kInvalidSlot));
  assert(registry.resolve(slot, 10) == &first);
  assert(registry.resolve(slot, 9) == nullptr);
  assert(registry.reclaim(slot, 10) == nullptr);

  assert(registry.acknowledgeRetired(slot, 10));
  assert(registry.reclaim(slot, 10) == &first);
  assert(registry.resolve(slot, 10) == nullptr);
}

void testSlotCannotBeReusedUntilReclaimed() {
  nx::AudioSessionRegistry<FakeSession, 1> registry;
  FakeSession first{1};
  FakeSession second{2};

  const auto firstSlot = registry.publish(&first, 100);
  assert(firstSlot == 0);
  assert((registry.publish(&second, 101) ==
          nx::AudioSessionRegistry<FakeSession, 1>::kInvalidSlot));

  assert(registry.acknowledgeRetired(firstSlot, 100));
  assert(registry.reclaim(firstSlot, 100) == &first);

  const auto secondSlot = registry.publish(&second, 101);
  assert(secondSlot == firstSlot);
  assert(registry.resolve(secondSlot, 100) == nullptr);
  assert(registry.resolve(secondSlot, 101) == &second);
  assert(!registry.acknowledgeRetired(secondSlot, 100));
  assert(registry.acknowledgeRetired(secondSlot, 101));
  assert(registry.reclaim(secondSlot, 101) == &second);
}

void testSpscPublicationToAudioThreadAndAckBackToReaper() {
  nx::AudioSessionRegistry<FakeSession, 2> registry;
  nx::DeckCommandQueue<4> commands;
  FakeSession session{42};

  const std::uint64_t generation = 77;
  const std::uint16_t slot = registry.publish(&session, generation);
  assert((slot != nx::AudioSessionRegistry<FakeSession, 2>::kInvalidSlot));

  nx::AudioCommand load{};
  load.type = nx::AudioCommandType::LoadSession;
  load.generation = generation;
  load.sessionSlot = slot;
  assert(commands.tryWrite(load));

  bool consumerSawSession = false;
  std::thread audioThread([&]() {
    nx::AudioCommand received{};
    while (!commands.tryRead(received)) std::this_thread::yield();
    FakeSession* active = registry.resolve(received.sessionSlot, received.generation);
    consumerSawSession = active != nullptr && active->id == 42;
    assert(registry.acknowledgeRetired(received.sessionSlot, received.generation));
  });
  audioThread.join();

  assert(consumerSawSession);
  assert(registry.reclaim(slot, generation) == &session);
}

}  // namespace

int main() {
  testCannotReclaimBeforeAudioAcknowledges();
  testSlotCannotBeReusedUntilReclaimed();
  testSpscPublicationToAudioThreadAndAckBackToReaper();
  std::puts("session_registry_test: all checks passed");
  return 0;
}
