#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

#include "audio_command.h"
#include "mixer_dsp.h"
#include "session_registry.h"
#include "track_session.h"

namespace nx {

// Audio-thread-only consumer for one streamed deck. It owns no sessions: the
// registry keeps them alive until acknowledgeRetired() is published. All
// buffers and filter state are fixed-size; renderAdd() allocates and locks
// nothing. This class is not yet wired to the legacy Deck UI controls.
class StreamDeckRenderer {
 public:
  static constexpr int kMaxRenderFrames = 512;
  static constexpr std::size_t kMaxSourceFrames = 1026;

  StreamDeckRenderer() = default;
  StreamDeckRenderer(const StreamDeckRenderer&) = delete;
  StreamDeckRenderer& operator=(const StreamDeckRenderer&) = delete;

  void processCommands(AudioSessionRegistry<TrackSession>& registry,
                       DeckCommandQueue<>& commands) noexcept {
    // Bound callback work even if the control side floods the command queue.
    constexpr int kMaxCommandsPerCallback = 16;
    for (int processed = 0; processed < kMaxCommandsPerCallback; ++processed) {
      AudioCommand command{};
      if (!commands.tryRead(command)) break;

      if (command.type == AudioCommandType::LoadSession) {
        if (!acceptsGeneration(command, activeGeneration_)) continue;
        TrackSession* next = registry.resolve(command.sessionSlot, command.generation);
        if (next == nullptr) continue;

        const std::uint16_t oldSlot = activeSlot_;
        const std::uint64_t oldGeneration = activeGeneration_;
        const bool hadPrevious = activeSession_ != nullptr;

        activeSession_ = next;
        activeSlot_ = command.sessionSlot;
        activeGeneration_ = command.generation;
        selected_ = true;
        // Replacement can resume at the same callback boundary as the swap.
        // The command carries the absolute 48 kHz source frame and desired
        // play state; no separate Play command can race ahead of the load.
        playing_ = (command.flags & kAudioCommandFlagStartPlaying) != 0;
        endedSnapshot_.store(0, std::memory_order_release);
        resetStreamState(true, command.frame);

        if (hadPrevious) {
          registry.acknowledgeRetired(oldSlot, oldGeneration);
        }
        continue;
      }

      if (command.type == AudioCommandType::UnloadSession) {
        if (!selected_ || command.generation != activeGeneration_) continue;
        retireActive(registry);
        selected_ = false;
        endedSnapshot_.store(0, std::memory_order_release);
        continue;
      }

      if (command.generation != activeGeneration_) continue;
      switch (command.type) {
        case AudioCommandType::Play:
          if (activeSession_ != nullptr) playing_ = true;
          break;
        case AudioCommandType::Pause:
          playing_ = false;
          break;
        default:
          // Seek/loop/scratch are intentionally not accepted here until their
          // generation-aware decoder protocols are implemented.
          break;
      }
    }
    playingSnapshot_.store(playing_ ? 1u : 0u, std::memory_order_release);
  }

  // Adds streamed PCM to an already-zeroed mix buffer. rate and EQ targets are
  // snapshots from the control surface; the callback retains all resampler
  // phase and filter history locally.
  void renderAdd(AudioSessionRegistry<TrackSession>& registry, float* outL, float* outR,
                 int frames, float gain, double rate,
                 float eqLowDb, float eqMidDb, float eqHighDb) noexcept {
    if (activeSession_ == nullptr || !playing_ || outL == nullptr || outR == nullptr ||
        frames <= 0) {
      return;
    }

    rate = std::max(0.5, std::min(2.0, rate));
    updateFilters(eqLowDb, eqMidDb, eqHighDb);

    int done = 0;
    while (done < frames && activeSession_ != nullptr) {
      const int count = std::min(kMaxRenderFrames, frames - done);
      std::size_t inputFrames = carryCount_;
      for (std::size_t i = 0; i < carryCount_; ++i) input_[i] = carry_[i];

      const double lastSourcePosition = phase_ + static_cast<double>(count - 1) * rate;
      const std::size_t requiredFrames = static_cast<std::size_t>(std::floor(lastSourcePosition)) + 2;
      const std::size_t requestFrames = requiredFrames > inputFrames ? requiredFrames - inputFrames : 0;
      // The compile-time capacity covers 512 output frames at 2x rate plus
      // interpolation lookahead and the maximum two-frame carry.
      if (inputFrames + requestFrames > input_.size()) {
        // Defensive guard: never allow a malformed future rate/count change to
        // overrun the preallocated callback scratch buffer.
        playing_ = false;
        return;
      }

      PcmPullResult pulled{};
      if (requestFrames > 0) {
        pulled = activeSession_->pcm().pull(input_.data() + inputFrames, requestFrames);
        inputFrames += requestFrames;  // pull() fills missing frames with silence
      }
      if (inputFrames == 0) {
        playing_ = false;
        playingSnapshot_.store(0, std::memory_order_release);
        return;
      }

      double sourcePosition = phase_;
      for (int i = 0; i < count; ++i) {
        const std::size_t index = static_cast<std::size_t>(sourcePosition);
        const float fraction = static_cast<float>(sourcePosition - static_cast<double>(index));
        const PcmFrame& first = input_[std::min(index, inputFrames - 1)];
        const PcmFrame& second = input_[std::min(index + 1, inputFrames - 1)];
        float left = (static_cast<float>(first.left) +
                      (static_cast<float>(second.left) - first.left) * fraction) * (1.0f / 32768.0f);
        float right = (static_cast<float>(first.right) +
                       (static_cast<float>(second.right) - first.right) * fraction) * (1.0f / 32768.0f);

        left = highL_.process(midL_.process(lowL_.process(left))) * gain;
        right = highR_.process(midR_.process(lowR_.process(right))) * gain;
        outL[done + i] += left;
        outR[done + i] += right;
        sourcePosition += rate;
      }

      const double nextPosition = phase_ + static_cast<double>(count) * rate;
      const std::size_t consumedFrames = static_cast<std::size_t>(std::floor(nextPosition));
      carryCount_ = 0;
      if (consumedFrames < inputFrames) {
        const std::size_t remaining = inputFrames - consumedFrames;
        carryCount_ = std::min<std::size_t>(remaining, carry_.size());
        for (std::size_t i = 0; i < carryCount_; ++i) {
          carry_[i] = input_[consumedFrames + i];
        }
      }
      phase_ = nextPosition - static_cast<double>(consumedFrames);
      done += count;
      playedFrames_ += static_cast<double>(count) * rate;
      const double absoluteFrame = static_cast<double>(baseFrame_) + playedFrames_;
      positionFrames_.store(static_cast<std::uint32_t>(
          std::min<double>(absoluteFrame, 4294967294.0)), std::memory_order_release);

      const bool eof = pulled.endOfStream || activeSession_->pcm().finished();
      if (eof) {
        retireActive(registry);
        endedSnapshot_.store(1, std::memory_order_release);
        // selected_ remains true: EOF must not resume an older legacy track.
      }
    }
    playingSnapshot_.store(playing_ ? 1u : 0u, std::memory_order_release);
  }

  bool selected() const noexcept { return selected_; }
  bool playing() const noexcept { return playingSnapshot_.load(std::memory_order_acquire) != 0; }
  double positionSeconds() const noexcept {
    return static_cast<double>(positionFrames_.load(std::memory_order_acquire)) /
           static_cast<double>(kSampleRate);
  }
  bool ended() const noexcept { return endedSnapshot_.load(std::memory_order_acquire) != 0; }
  bool hasSession() const noexcept { return activeSession_ != nullptr; }
  std::uint64_t activeGeneration() const noexcept { return activeGeneration_; }

 private:
  void resetStreamState(bool resetPosition, std::uint64_t baseFrame = 0) noexcept {
    carryCount_ = 0;
    phase_ = 0.0;
    playedFrames_ = 0.0;
    baseFrame_ = baseFrame;
    if (resetPosition) {
      positionFrames_.store(static_cast<std::uint32_t>(
          std::min<std::uint64_t>(baseFrame_, 4294967294ull)), std::memory_order_release);
    }
    lowL_.reset(); lowR_.reset();
    midL_.reset(); midR_.reset();
    highL_.reset(); highR_.reset();
    smLow_ = smMid_ = smHigh_ = 0.0f;
    appliedLow_ = appliedMid_ = appliedHigh_ = 999.0f;
  }

  void retireActive(AudioSessionRegistry<TrackSession>& registry) noexcept {
    TrackSession* retired = activeSession_;
    const std::uint16_t retiredSlot = activeSlot_;
    const std::uint64_t retiredGeneration = activeGeneration_;

    activeSession_ = nullptr;
    activeSlot_ = AudioSessionRegistry<TrackSession>::kInvalidSlot;
    playing_ = false;
    resetStreamState(false);
    playingSnapshot_.store(0, std::memory_order_release);

    if (retired != nullptr) {
      registry.acknowledgeRetired(retiredSlot, retiredGeneration);
    }
  }

  void updateFilters(float targetLow, float targetMid, float targetHigh) noexcept {
    smLow_ += (targetLow - smLow_) * 0.3f;
    smMid_ += (targetMid - smMid_) * 0.3f;
    smHigh_ += (targetHigh - smHigh_) * 0.3f;
    if (std::fabs(smLow_ - appliedLow_) > 0.02f) {
      lowL_.setLowShelf(kSampleRate, 140.0f, smLow_);
      lowR_.setLowShelf(kSampleRate, 140.0f, smLow_);
      appliedLow_ = smLow_;
    }
    if (std::fabs(smMid_ - appliedMid_) > 0.02f) {
      midL_.setPeaking(kSampleRate, 1000.0f, 0.9f, smMid_);
      midR_.setPeaking(kSampleRate, 1000.0f, 0.9f, smMid_);
      appliedMid_ = smMid_;
    }
    if (std::fabs(smHigh_ - appliedHigh_) > 0.02f) {
      highL_.setHighShelf(kSampleRate, 4000.0f, smHigh_);
      highR_.setHighShelf(kSampleRate, 4000.0f, smHigh_);
      appliedHigh_ = smHigh_;
    }
  }

  TrackSession* activeSession_ = nullptr;
  std::uint16_t activeSlot_ = AudioSessionRegistry<TrackSession>::kInvalidSlot;
  std::uint64_t activeGeneration_ = 0;
  bool selected_ = false;
  bool playing_ = false;

  std::array<PcmFrame, kMaxSourceFrames> input_{};
  std::array<PcmFrame, 2> carry_{};
  std::size_t carryCount_ = 0;
  double phase_ = 0.0;
  double playedFrames_ = 0.0;
  std::uint64_t baseFrame_ = 0;
  std::atomic<std::uint32_t> positionFrames_{0};
  std::atomic<std::uint32_t> playingSnapshot_{0};
  std::atomic<std::uint32_t> endedSnapshot_{0};

  Biquad lowL_, lowR_, midL_, midR_, highL_, highR_;
  float smLow_ = 0.0f, smMid_ = 0.0f, smHigh_ = 0.0f;
  float appliedLow_ = 999.0f, appliedMid_ = 999.0f, appliedHigh_ = 999.0f;
};

}  // namespace nx
