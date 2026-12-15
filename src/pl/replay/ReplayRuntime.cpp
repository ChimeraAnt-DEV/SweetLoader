/**
 * @file ReplayRuntime.cpp
 * @brief Reads the recording note and pumps the session from a background thread.
 */

#include "pl/replay/ReplayRuntime.hpp"

#include <chrono>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <thread>

#include "pl/Logger.hpp"
#include "pl/memory/Vtable.hpp"
#include "pl/replay/PacketCaptureHook.hpp"
#include "pl/replay/PacketCodec.hpp"
#include "pl/replay/ReplayConfig.hpp"
#include "pl/replay/ReplayController.hpp"
#include "pl/replay/ReplaySession.hpp"
#include "pl/replay/TickClock.hpp"

namespace pl::runtime {
/** Defined in GameLocalPlayer.cpp: true while a world has a local player to read. */
bool IsLocalPlayerAvailable();
}  // namespace pl::runtime

namespace pl::replay {
namespace {

constexpr const char *kModuleName = "libminecraftpe.so";
constexpr auto kPumpInterval = std::chrono::milliseconds(50);

std::once_flag g_started;
std::mutex g_statusMutex;
std::string g_lastError;
std::string g_lastFile;
std::string g_state = "idle";
bool g_configured = false;
bool g_enabled = false;
std::uint64_t g_starts = 0;
std::uint64_t g_stops = 0;
std::string g_configPath;

// Owned by the pump thread once it starts; the packet hook holds a raw capture pointer that lives
// inside the controller, and the controller is never destroyed while the hook is installed.
std::unique_ptr<ReplayController> g_controller;
std::unique_ptr<ReplaySession> g_session;

std::uint64_t NowUnixMillis() {
  return static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::system_clock::now().time_since_epoch())
          .count());
}

std::uint64_t SteadyMillis() {
  return static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now().time_since_epoch())
          .count());
}

void SetStatus(const char *state, std::string error) {
  std::lock_guard<std::mutex> lock(g_statusMutex);
  g_state = state;
  if (!error.empty()) g_lastError = std::move(error);
}

void PumpLoop() {
  while (true) {
    const bool inWorld = pl::runtime::IsLocalPlayerAvailable();
    g_session->Pump(inWorld);

    const auto state = g_session->state();
    if (state == ReplaySession::State::Recording) {
      SetStatus("recording", {});
    } else if (state == ReplaySession::State::Failed) {
      SetStatus("failed", g_session->lastError());
    } else {
      SetStatus("idle", {});
    }

    std::this_thread::sleep_for(kPumpInterval);
  }
}

}  // namespace

void ConfigureReplayRuntime(std::string configPath) {
  std::lock_guard<std::mutex> lock(g_statusMutex);
  g_configPath = std::move(configPath);
}

void StartReplayRuntime() {
  std::call_once(g_started, [] {
    std::string path;
    {
      std::lock_guard<std::mutex> lock(g_statusMutex);
      path = g_configPath;
    }
    if (path.empty()) {
      const char *fromEnv = std::getenv("CARAMEL_REPLAY_CONFIG");
      if (fromEnv != nullptr) path = fromEnv;
    }
    if (path.empty()) {
      sweetLoaderLogger.info("Replay: no recording requested for this launch");
      return;
    }

    ReplayConfig config;
    std::string error;
    if (!ReadReplayConfig(path, config, error)) {
      // A missing file is the normal case; a malformed one is the launcher's bug and is named.
      if (error != "missing") {
        sweetLoaderLogger.warn("Replay: the config at {} is unusable: {}", path, error);
        std::lock_guard<std::mutex> lock(g_statusMutex);
        g_lastError = error;
      }
      return;
    }

    g_configured = true;
    g_enabled = config.enabled;
    if (!config.enabled) {
      sweetLoaderLogger.info("Replay: recording is switched off");
      return;
    }

    const PacketCodec codec({&pl::memory::resolveVtable}, kModuleName);
    if (!codec.ready()) {
      sweetLoaderLogger.warn(
          "Replay: the packet stream vtables did not resolve; recording is unavailable");
      std::lock_guard<std::mutex> lock(g_statusMutex);
      g_lastError = "the packet stream vtables did not resolve";
      return;
    }

    Recorder::Config recorderConfig;
    recorderConfig.worldName = config.worldName;
    recorderConfig.levelId = config.levelId;
    recorderConfig.directory = config.directory;

    g_controller = std::make_unique<ReplayController>(
        recorderConfig, [](std::string_view) { return true; }, codec,
        ReplayController::Hooks{&InstallPacketCaptureHook, &RemovePacketCaptureHook});

    ReplaySession::Hooks hooks;
    hooks.start = [](std::string &why) {
      if (!g_controller->Start(NowUnixMillis(), why)) return false;
      // The capture only exists after Start, so the tick source is attached here.
      auto clock = std::make_shared<TickClock>(SteadyMillis());
      g_controller->SetTickSource([clock] { return clock->TickAt(SteadyMillis()); });
      {
        std::lock_guard<std::mutex> lock(g_statusMutex);
        ++g_starts;
      }
      return true;
    };
    hooks.stop = [](std::string &why) {
      std::string outPath;
      if (!g_controller->Stop(outPath, why)) return false;
      {
        std::lock_guard<std::mutex> lock(g_statusMutex);
        ++g_stops;
        g_lastFile = outPath;
      }
      const auto stats = g_controller->recorderStats();
      sweetLoaderLogger.info("Replay: wrote {} ({} records, {} dropped, {} bytes)", outPath,
                             stats.accepted, stats.dropped, stats.bytes);
      return true;
    };

    g_session = std::make_unique<ReplaySession>(std::move(hooks), true);
    sweetLoaderLogger.info("Replay: armed; recording into {}", config.directory);

    std::thread(PumpLoop).detach();
  });
}

ReplayRuntimeStatus ReadReplayRuntimeStatus() {
  ReplayRuntimeStatus status;
  std::lock_guard<std::mutex> lock(g_statusMutex);
  status.configured = g_configured;
  status.enabled = g_enabled;
  status.state = g_state;
  status.lastError = g_lastError;
  status.lastFile = g_lastFile;
  status.starts = g_starts;
  status.stops = g_stops;
  if (g_controller != nullptr) {
    const auto stats = g_controller->recorderStats();
    status.accepted = stats.accepted;
    status.dropped = stats.dropped;
    status.bytes = stats.bytes;
  }
  return status;
}

}  // namespace pl::replay
