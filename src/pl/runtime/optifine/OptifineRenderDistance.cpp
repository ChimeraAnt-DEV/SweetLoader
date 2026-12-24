#include <atomic>
#include <mutex>
#include <string>

#include "pl/runtime/OptifineMode.h"
#include "pl/runtime/optifine/OptifineGovernor.h"

/**
 * @file OptifineRenderDistance.cpp
 * @brief Tier-2 dynamic render distance: step the distance down under sustained low FPS.
 *
 * The hysteresis rule lives in {@link OptifineGovernor} and is unit-tested. This file is the
 * item wiring: it owns the state and the bounds, and exposes a sample entry point the game tick
 * (or the launcher, when it has a frame-rate reading) can feed.
 *
 * **Honest limitation.** Actually changing the game's render distance needs a native setter on
 * the options object, which this build does not expose (game classes export no symbols). So this
 * item computes the distance the governor *would* choose and reports it; it does not yet push it
 * into the game. The UI labels it accordingly, and it defaults OFF so a user is never told a
 * distance changed when it did not. The moment a verified options setter exists, it is one call
 * from here.
 *
 * Fail-safe: with no FPS feed the governor never steps and the item reports "waiting for a
 * frame-rate reading".
 */

namespace pl::runtime {
namespace {

std::mutex gMutex;
RenderDistanceState gState{};
RenderDistanceConfig gConfig{};
bool gHasReading = false;
int gLastDistance = 0;
int gLastFps = 0;
// Set by the item handler: the governor only samples while the item is on, so a disabled item
// costs one relaxed load per presented frame instead of a lock.
std::atomic_bool gGovernorEnabled{false};
// The previous present timestamp, at file scope so a reconfigure can clear it. A function-static
// could not be reset, so the first delta after a pause/resume or a reconfigure could be stale.
std::atomic<long long> gLastPresentUs{0};

struct Registrar {
  Registrar() {
    RegisterOptifineItem(OptifineItem::DynamicRenderDistance, true, &ApplyRenderDistance);
  }

  static void ApplyRenderDistance(bool enabled, OptifineItemState &state) {
    gGovernorEnabled.store(enabled, std::memory_order_relaxed);
    if (!enabled) return;
    std::lock_guard<std::mutex> lock(gMutex);
    if (!gHasReading) {
      MarkOptifineSkipped(state, "waiting for a frame-rate reading");
      return;
    }
    // The detail carries the current distance and how many times the governor has
    // moved it, so the Settings row reports each change rather than only the latest value.
    MarkOptifineActive(state, "render distance governor: " +
                                  std::to_string(gLastDistance) + " chunks at " +
                                  std::to_string(gLastFps) + " fps, " +
                                  std::to_string(gState.changeCount) + " changes");
  }
};
Registrar gRegistrar;

} // namespace

/** @brief Feeds one FPS sample; returns the effective distance the governor chose. */
int SampleOptifineRenderDistance(int fps, long long nowMs) {
  std::lock_guard<std::mutex> lock(gMutex);
  gHasReading = true;
  gLastFps = fps;
  gLastDistance = StepRenderDistance(gConfig, gState, fps, nowMs);
  return gLastDistance;
}

/**
 * @brief Feeds the governor from the present hook: one sample per presented frame.
 *
 * This is what makes the item an in-game item. Before it existed nothing called
 * {@link SampleOptifineRenderDistance}, so the governor never ran and the Settings row could only
 * ever say "waiting for a frame-rate reading" - the launcher had no way to supply a frame rate
 * from inside the game.
 *
 * @param nowUs The present timestamp the swap veneer already stamped, in microseconds.
 */
void NotePresentFrame(long long nowUs) {
  if (!gGovernorEnabled.load(std::memory_order_relaxed)) return;
  const long long previous = gLastPresentUs.exchange(nowUs, std::memory_order_relaxed);
  if (previous <= 0 || nowUs <= previous) return;
  const long long deltaUs = nowUs - previous;
  // A frame interval, not a pause: the first present after a resume, a loading screen or a
  // backgrounded app is hundreds of milliseconds long, and feeding that as "0 fps" would step the
  // distance down for a stall that was not a rendering cost.
  if (deltaUs < 4000 || deltaUs > 250000) return;
  const int fps = static_cast<int>((1000000LL + deltaUs / 2) / deltaUs);
  SampleOptifineRenderDistance(fps, nowUs / 1000);
}

/** @brief Configures the governor bounds and step rule from the launcher's sub-option values. */
void ConfigureOptifineRenderDistance(int minDistance, int maxDistance, int fpsThreshold,
                                     int stepSize, long long minDwellMs) {
  std::lock_guard<std::mutex> lock(gMutex);
  gConfig.minDistance = minDistance;
  gConfig.maxDistance = maxDistance;
  gConfig.fpsThreshold = fpsThreshold;
  gConfig.stepSize = stepSize;
  gConfig.minDwellMs = minDwellMs;
  gState = RenderDistanceState{};
  gLastPresentUs.store(0, std::memory_order_relaxed);
}

/** @brief The number of accepted render-distance changes so far. */
int RenderDistanceChangeCount() {
  std::lock_guard<std::mutex> lock(gMutex);
  return gState.changeCount;
}

} // namespace pl::runtime
