#pragma once

#include <SDL.h>

#include <atomic>
#include <cstdint>
#include <string>

#include "track_stream.h"

namespace nx {

enum class TrackSessionState : std::uint32_t {
  Idle = 0,
  Starting = 1,
  Running = 2,
  Finished = 3,
  Failed = 4,
  Cancelled = 5,
};

// Non-real-time owner for one local-file decoder and its bounded PCM ring.
// Construct/allocate, start, cancel and wait on a control/reaper thread only.
// The audio callback may only read pcm().pull() while the registry guarantees
// this object's lifetime; it must never destroy or join this object.
class TrackSession {
 public:
  TrackSession() = default;
  ~TrackSession();

  TrackSession(const TrackSession&) = delete;
  TrackSession& operator=(const TrackSession&) = delete;

  bool start(std::string path, std::uint64_t generation, std::uint64_t startFrame = 0);
  void requestCancel() noexcept;
  bool wait();  // Joins the worker. Never call from the audio callback.

  TrackSessionState state() const noexcept;
  bool workerDone() const noexcept;
  std::uint64_t generation() const noexcept { return generation_; }
  std::uint64_t startFrame() const noexcept { return startFrame_; }
  const std::string& title() const noexcept { return title_; }
  double durationSeconds() const noexcept {
    return static_cast<double>(durationMilliseconds_.load(std::memory_order_acquire)) / 1000.0;
  }

  PcmStreamBuffer<>& pcm() noexcept { return pcm_; }
  const PcmStreamBuffer<>& pcm() const noexcept { return pcm_; }

  // Read only after workerDone() returns true (acquire semantics).
  const StreamDecodeResult& result() const noexcept { return result_; }

 private:
  static int SDLCALL workerEntry(void* userdata);
  int runWorker();

  PcmStreamBuffer<> pcm_;
  std::atomic<std::uint32_t> cancel_{0};
  std::atomic<std::uint32_t> state_{static_cast<std::uint32_t>(TrackSessionState::Idle)};
  SDL_Thread* worker_ = nullptr;
  std::string path_;
  std::uint64_t generation_ = 0;
  std::uint64_t startFrame_ = 0;
  std::string title_;
  std::atomic<std::uint32_t> durationMilliseconds_{0};
  StreamDecodeResult result_;
};

}  // namespace nx
