/**
 * @file MenuFrameGateTest.cpp
 * @brief Host test for the rule that decides when the present hook runs a Mod Menu frame.
 *
 * Regression for a deadlock: the hook used to run the menu frame only when the menu was open or
 * live, but a menu goes live inside that frame and opens only after it is live, so it never ran.
 */

#include <cstdio>
#include <cstdlib>

#include "pl/menu/MenuGate.hpp"

using pl::menu::ShouldRunMenuFrame;

namespace {

int checks = 0;

void expect(bool condition, const char *what) {
  ++checks;
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    std::abort();
  }
}

}  // namespace

int main() {
  // The deadlock: wanted, but neither open nor live yet. The first frame MUST run.
  expect(ShouldRunMenuFrame(true, false, false),
         "a wanted menu that is not live yet runs its first frame");

  // Nothing asked for the menu: no work on every present.
  expect(!ShouldRunMenuFrame(false, false, false), "an unrequested menu costs nothing");

  // Once up, it keeps running so it can draw and so a closed menu still drains stale input.
  expect(ShouldRunMenuFrame(true, false, true), "a live closed menu keeps its frame");
  expect(ShouldRunMenuFrame(true, true, true), "an open menu runs");

  // Open or live on their own still run (defensive: they imply wanted in practice).
  expect(ShouldRunMenuFrame(false, true, false), "open alone runs");
  expect(ShouldRunMenuFrame(false, false, true), "live alone runs");

  std::printf("MenuFrameGateTest: %d checks passed\n", checks);
  return 0;
}
