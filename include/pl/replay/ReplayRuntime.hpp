#pragma once

/**
 * @file ReplayRuntime.hpp
 * @brief The game-process side of recording: read the launcher's note, then watch for world joins.
 *
 * <p>The recorder cannot be driven from the launcher, so this runs inside the game process: it reads
 * the config once and then pumps a ReplaySession from a background thread at the game's tick rate.
 * The thread exists so the file write at the end of a recording never happens on the render or
 * network thread.
 *
 * <p>The config path comes from `CARAMEL_REPLAY_CONFIG`. With no path the runtime is inert and says
 * so once — most launches are not recordings.
 */

#include <cstdint>
#include <string>

namespace pl::replay {

/**
 * Tells the runtime where the launcher's note is. Called from the launcher before the game
 * libraries load, in the same process; `StartReplayRuntime` falls back to `CARAMEL_REPLAY_CONFIG`
 * when this was never called.
 */
void ConfigureReplayRuntime(std::string configPath);

/** Starts the runtime. Idempotent; safe to call from the hook install path. */
void StartReplayRuntime();

struct ReplayRuntimeStatus {
  bool configured{false};
  bool enabled{false};
  std::string state;      // "idle", "recording", "failed"
  std::string lastError;
  std::string lastFile;   // the most recently finished recording
  std::uint64_t accepted{0};
  std::uint64_t dropped{0};
  std::uint64_t bytes{0};
  std::uint64_t starts{0};
  std::uint64_t stops{0};
};

/** A snapshot for diagnostics. Never blocks on the pump. */
ReplayRuntimeStatus ReadReplayRuntimeStatus();

}  // namespace pl::replay
