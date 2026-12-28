#include "track_session.h"

#include <utility>
#include <algorithm>

#include "util.h"

namespace nx {

TrackSession::~TrackSession() {
  requestCancel();
  wait();
}

bool TrackSession::start(std::string path, std::uint64_t generation, std::uint64_t startFrame) {
  if (worker_ != nullptr || state() != TrackSessionState::Idle || path.empty() || generation == 0) {
    return false;
  }

  path_ = std::move(path);
  title_ = sanitizeForDisplay(fileStem(path_));
  if (title_.empty()) title_ = "UNTITLED";
  durationMilliseconds_.store(0, std::memory_order_release);
  generation_ = generation;
  startFrame_ = startFrame;
  cancel_.store(0, std::memory_order_release);
  state_.store(static_cast<std::uint32_t>(TrackSessionState::Starting), std::memory_order_release);

  worker_ = SDL_CreateThread(&TrackSession::workerEntry, "nxdeck-track-decoder", this);
  if (worker_ == nullptr) {
    result_.error = std::string("decoder thread creation failed: ") + SDL_GetError();
    state_.store(static_cast<std::uint32_t>(TrackSessionState::Failed), std::memory_order_release);
    return false;
  }
  return true;
}

void TrackSession::requestCancel() noexcept {
  cancel_.store(1, std::memory_order_release);
}

bool TrackSession::wait() {
  if (worker_ == nullptr) return workerDone() && result_.ok;
  int threadStatus = 0;
  SDL_WaitThread(worker_, &threadStatus);
  worker_ = nullptr;
  return threadStatus == 0 && result_.ok;
}

TrackSessionState TrackSession::state() const noexcept {
  return static_cast<TrackSessionState>(state_.load(std::memory_order_acquire));
}

bool TrackSession::workerDone() const noexcept {
  const TrackSessionState current = state();
  return current == TrackSessionState::Finished ||
         current == TrackSessionState::Failed ||
         current == TrackSessionState::Cancelled;
}

int SDLCALL TrackSession::workerEntry(void* userdata) {
  auto* session = static_cast<TrackSession*>(userdata);
  return session == nullptr ? -1 : session->runWorker();
}

int TrackSession::runWorker() {
  state_.store(static_cast<std::uint32_t>(TrackSessionState::Running), std::memory_order_release);
  result_ = decodeFileToPcmStream(path_, pcm_, &cancel_, &durationMilliseconds_, startFrame_);

  TrackSessionState finalState = TrackSessionState::Failed;
  if (result_.cancelled) {
    finalState = TrackSessionState::Cancelled;
  } else if (result_.ok) {
    finalState = TrackSessionState::Finished;
  }
  // Publish fallback duration if the container did not provide one.
  if (durationMilliseconds_.load(std::memory_order_acquire) == 0 && result_.durationSeconds > 0.0) {
    const double milliseconds = std::min<double>(result_.durationSeconds * 1000.0, 4294967294.0);
    durationMilliseconds_.store(static_cast<std::uint32_t>(milliseconds), std::memory_order_release);
  }
  // Publishes result_ and all worker writes before consumers inspect metadata.
  state_.store(static_cast<std::uint32_t>(finalState), std::memory_order_release);
  return result_.ok ? 0 : (result_.cancelled ? 0 : -1);
}

}  // namespace nx
