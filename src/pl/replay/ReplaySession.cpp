/**
 * @file ReplaySession.cpp
 * @brief World-join/world-leave transitions.
 */

#include "pl/replay/ReplaySession.hpp"

#include <utility>

namespace pl::replay {

void ReplaySession::Pump(bool inWorld) {
  if (!enabled_) return;

  if (inWorld) {
    if (state_ != State::Idle) return;
    std::string error;
    if (hooks_.start && hooks_.start(error)) {
      state_ = State::Recording;
      lastError_.clear();
      ++starts_;
    } else {
      state_ = State::Failed;
      lastError_ = error.empty() ? "the recording did not start" : error;
    }
    return;
  }

  if (state_ == State::Recording) {
    std::string error;
    if (hooks_.stop && hooks_.stop(error)) {
      ++stops_;
      lastError_.clear();
    } else {
      lastError_ = error.empty() ? "the recording did not stop" : error;
    }
    state_ = State::Idle;
    return;
  }

  // A failed start returns to Idle once the player has left, so the next world gets a clean attempt
  // instead of inheriting the previous failure.
  if (state_ == State::Failed) {
    state_ = State::Idle;
  }
}

}  // namespace pl::replay
