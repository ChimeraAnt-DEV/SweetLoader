#pragma once

/**
 * @file ReplaySession.hpp
 * @brief The world-join/world-leave state machine for one game session.
 *
 * <p>Pumped once per frame with "is the local player in a world". A join starts a recording, a
 * leave stops it, and a session that has already started never starts again — two recorders writing
 * to the same directory would produce two files and one confusing report. A start that fails is
 * remembered as failed and retried only after the next join, so a build with a broken seam does not
 * retry the hook install sixty times a second on the render thread.
 *
 * <p>Start and stop are injected so the transitions can be tested without a game; the real pair
 * wraps ReplayController.
 */

#include <cstdint>
#include <functional>
#include <string>

namespace pl::replay {

class ReplaySession {
 public:
  enum class State { Idle, Recording, Failed };

  struct Hooks {
    std::function<bool(std::string &)> start;
    std::function<bool(std::string &)> stop;
  };

  ReplaySession(Hooks hooks, bool enabled) : hooks_(std::move(hooks)), enabled_(enabled) {}

  /** Advances the machine. Safe to call every frame; only transitions act. */
  void Pump(bool inWorld);

  State state() const { return state_; }
  const std::string &lastError() const { return lastError_; }
  std::uint64_t starts() const { return starts_; }
  std::uint64_t stops() const { return stops_; }

 private:
  Hooks hooks_;
  bool enabled_{false};
  State state_{State::Idle};
  std::string lastError_;
  std::uint64_t starts_{0};
  std::uint64_t stops_{0};
};

}  // namespace pl::replay
