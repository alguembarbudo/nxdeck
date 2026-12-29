#include "stream_deck_renderer.h"

#include <array>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>

namespace {

bool near(float a, float b, float tolerance = 2.0e-4f) {
  return std::fabs(a - b) <= tolerance;
}

void queueLoadAndPlay(nx::DeckCommandQueue<>& commands, std::uint16_t slot,
                      std::uint64_t generation) {
  nx::AudioCommand load{};
  load.type = nx::AudioCommandType::LoadSession;
  load.sessionSlot = slot;
  load.generation = generation;
  assert(commands.tryWrite(load));

  nx::AudioCommand play{};
  play.type = nx::AudioCommandType::Play;
  play.generation = generation;
  assert(commands.tryWrite(play));
}

void testLinearPlaybackAndEofAcknowledgement() {
  nx::AudioSessionRegistry<nx::TrackSession> registry;
  nx::DeckCommandQueue<> commands;
  nx::StreamDeckRenderer renderer;
  auto session = std::make_unique<nx::TrackSession>();

  std::array<nx::PcmFrame, 12> frames{};
  for (std::size_t i = 0; i < frames.size(); ++i) {
    const auto value = static_cast<std::int16_t>((i + 1) * 1000);
    frames[i] = {value, static_cast<std::int16_t>(-value)};
  }
  assert(session->pcm().write(frames.data(), frames.size()) == frames.size());
  session->pcm().finish();

  constexpr std::uint64_t generation = 11;
  const std::uint16_t slot = registry.publish(session.get(), generation);
  assert(slot != nx::AudioSessionRegistry<nx::TrackSession>::kInvalidSlot);
  queueLoadAndPlay(commands, slot, generation);
  renderer.processCommands(registry, commands);
  assert(renderer.hasSession());
  assert(renderer.selected());
  assert(renderer.playing());

  std::array<float, 12> left{};
  std::array<float, 12> right{};
  for (int block = 0; block < 3; ++block) {
    renderer.renderAdd(registry, left.data() + block * 4, right.data() + block * 4,
                       4, 0.5f, 1.0, 0.0f, 0.0f, 0.0f);
  }

  for (std::size_t i = 0; i < frames.size(); ++i) {
    const float expectedLeft = static_cast<float>(frames[i].left) / 32768.0f * 0.5f;
    const float expectedRight = static_cast<float>(frames[i].right) / 32768.0f * 0.5f;
    assert(near(left[i], expectedLeft));
    assert(near(right[i], expectedRight));
  }

  assert(!renderer.hasSession());
  assert(renderer.selected());  // EOF must not reactivate a legacy whole-track deck.
  assert(!renderer.playing());
  assert(renderer.ended());
  assert(renderer.positionSeconds() > 0.0);
  assert(registry.reclaim(slot, generation) == session.get());
}

void testRateTwoAndPause() {
  nx::AudioSessionRegistry<nx::TrackSession> registry;
  nx::DeckCommandQueue<> commands;
  nx::StreamDeckRenderer renderer;
  auto session = std::make_unique<nx::TrackSession>();

  std::array<nx::PcmFrame, 16> frames{};
  for (std::size_t i = 0; i < frames.size(); ++i) {
    const auto value = static_cast<std::int16_t>((i + 1) * 1000);
    frames[i] = {value, static_cast<std::int16_t>(value / 2)};
  }
  assert(session->pcm().write(frames.data(), frames.size()) == frames.size());

  constexpr std::uint64_t generation = 30;
  const auto slot = registry.publish(session.get(), generation);
  assert(slot != nx::AudioSessionRegistry<nx::TrackSession>::kInvalidSlot);
  queueLoadAndPlay(commands, slot, generation);
  renderer.processCommands(registry, commands);

  std::array<float, 4> left{};
  std::array<float, 4> right{};
  renderer.renderAdd(registry, left.data(), right.data(), 4, 1.0f, 2.0,
                     0.0f, 0.0f, 0.0f);
  for (std::size_t i = 0; i < left.size(); ++i) {
    const std::size_t source = i * 2;
    assert(near(left[i], static_cast<float>(frames[source].left) / 32768.0f));
    assert(near(right[i], static_cast<float>(frames[source].right) / 32768.0f));
  }

  nx::AudioCommand pause{};
  pause.type = nx::AudioCommandType::Pause;
  pause.generation = generation;
  assert(commands.tryWrite(pause));
  renderer.processCommands(registry, commands);
  assert(!renderer.playing());

  std::array<float, 4> silentLeft{};
  std::array<float, 4> silentRight{};
  renderer.renderAdd(registry, silentLeft.data(), silentRight.data(), 4, 1.0f, 1.0,
                     0.0f, 0.0f, 0.0f);
  for (std::size_t i = 0; i < silentLeft.size(); ++i) {
    assert(silentLeft[i] == 0.0f && silentRight[i] == 0.0f);
  }

  assert(renderer.hasSession());
  assert(registry.reclaim(slot, generation) == nullptr);  // still active, not yet retired
  nx::AudioCommand unload{};
  unload.type = nx::AudioCommandType::UnloadSession;
  unload.generation = generation;
  assert(commands.tryWrite(unload));
  renderer.processCommands(registry, commands);
  assert(!renderer.selected());
  assert(registry.reclaim(slot, generation) == session.get());
}

void testReplacementAcknowledgesOldSessionAndRejectsStaleCommands() {
  nx::AudioSessionRegistry<nx::TrackSession> registry;
  nx::DeckCommandQueue<> commands;
  nx::StreamDeckRenderer renderer;
  auto first = std::make_unique<nx::TrackSession>();
  auto second = std::make_unique<nx::TrackSession>();

  const auto firstSlot = registry.publish(first.get(), 100);
  const auto secondSlot = registry.publish(second.get(), 101);
  assert(firstSlot != nx::AudioSessionRegistry<nx::TrackSession>::kInvalidSlot);
  assert(secondSlot != nx::AudioSessionRegistry<nx::TrackSession>::kInvalidSlot);

  nx::AudioCommand loadFirst{};
  loadFirst.type = nx::AudioCommandType::LoadSession;
  loadFirst.sessionSlot = firstSlot;
  loadFirst.generation = 100;
  loadFirst.flags = nx::kAudioCommandFlagStartPlaying;
  assert(commands.tryWrite(loadFirst));
  renderer.processCommands(registry, commands);
  assert(renderer.hasSession());

  nx::AudioCommand loadSecond{};
  loadSecond.type = nx::AudioCommandType::LoadSession;
  loadSecond.sessionSlot = secondSlot;
  loadSecond.generation = 101;
  loadSecond.frame = 96000;  // two seconds into the canonical 48 kHz stream
  loadSecond.flags = nx::kAudioCommandFlagStartPlaying;
  assert(commands.tryWrite(loadSecond));

  nx::AudioCommand stalePause{};
  stalePause.type = nx::AudioCommandType::Pause;
  stalePause.generation = 100;
  assert(commands.tryWrite(stalePause));
  renderer.processCommands(registry, commands);

  assert(renderer.hasSession());
  assert(renderer.activeGeneration() == 101);
  assert(renderer.playing());  // replacement preserves the prior playing state
  assert(std::fabs(renderer.positionSeconds() - 2.0) < 1.0e-6);
  assert(registry.reclaim(firstSlot, 100) == first.get());
  assert(registry.reclaim(secondSlot, 101) == nullptr);

  nx::AudioCommand unload{};
  unload.type = nx::AudioCommandType::UnloadSession;
  unload.generation = 101;
  assert(commands.tryWrite(unload));
  renderer.processCommands(registry, commands);
  assert(registry.reclaim(secondSlot, 101) == second.get());
}

}  // namespace

int main() {
  testLinearPlaybackAndEofAcknowledgement();
  testRateTwoAndPause();
  testReplacementAcknowledgesOldSessionAndRejectsStaleCommands();
  std::puts("stream_deck_renderer_test: playback, resampling, absolute-position replacement and lifetime passed");
  return 0;
}
