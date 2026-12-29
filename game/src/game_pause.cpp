#include "game_pause.h"

#include <condition_variable>
#include <mutex>
#include <utility>

#include <rex/logging/log_category.h>

namespace crackdown {
namespace {

struct Pause {
  std::mutex mutex;
  std::condition_variable changed;
  uint32_t reasons = 0;
  bool ended = false;
  std::function<void(bool)> handler;
};

// Never destroyed: the game's thread may still wait on it while the process exits.
Pause& State() {
  static Pause* pause = new Pause;
  return *pause;
}

}  // namespace

void SetGamePaused(PauseReason reason, bool paused) {
  Pause& state = State();
  std::lock_guard lock(state.mutex);
  if (state.ended) {
    return;
  }
  const bool was_paused = state.reasons != 0;
  if (paused) {
    state.reasons |= uint32_t(reason);
  } else {
    state.reasons &= ~uint32_t(reason);
  }
  const bool now_paused = state.reasons != 0;
  if (now_paused != was_paused) {
    // A pause shows up in the GPU log as one long frame with the GPU idle; this line tells it from a real stall.
    REXLOG_INFO("Game {} by the app", now_paused ? "paused" : "resumed");
  }
  if (now_paused != was_paused && state.handler) {
    state.handler(now_paused);
  }
  state.changed.notify_all();
}

bool GamePaused() {
  Pause& state = State();
  std::lock_guard lock(state.mutex);
  return state.reasons != 0;
}

bool GameRunning() {
  Pause& state = State();
  std::lock_guard lock(state.mutex);
  return bool(state.handler);
}

void WaitWhileGamePaused() {
  Pause& state = State();
  std::unique_lock lock(state.mutex);
  state.changed.wait(lock, [&state] { return state.reasons == 0; });
}

void EndGamePauses() {
  Pause& state = State();
  std::lock_guard lock(state.mutex);
  if (state.reasons != 0 && state.handler) {
    state.handler(false);
  }
  state.reasons = 0;
  state.ended = true;
  state.changed.notify_all();
}

void SetGamePauseHandler(std::function<void(bool paused)> handler) {
  Pause& state = State();
  std::lock_guard lock(state.mutex);
  state.handler = std::move(handler);
}

}  // namespace crackdown
