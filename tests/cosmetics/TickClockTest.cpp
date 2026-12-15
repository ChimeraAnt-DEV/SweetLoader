/**
 * @file TickClockTest.cpp
 * @brief Host test for the tick arithmetic the recording timeline rests on.
 */

#include <cstdio>
#include <cstdlib>

#include "pl/replay/TickClock.hpp"

namespace {

int checks = 0;

void expect(bool condition, const char *what) {
  ++checks;
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    std::abort();
  }
}

void ticksAtTheGamesRate() {
  const pl::replay::TickClock clock(5'000);
  expect(clock.TickAt(5'000) == 0, "the start is tick 0");
  expect(clock.TickAt(5'049) == 0, "49 ms is still tick 0");
  expect(clock.TickAt(5'050) == 1, "50 ms is tick 1");
  expect(clock.TickAt(6'000) == 20, "one second is 20 ticks");
  expect(clock.TickAt(4'999) == 0, "a time before the start is tick 0, not a negative tick");
}

void aCustomRateIsHonoured() {
  const pl::replay::TickClock clock(0, 10);
  expect(clock.TickAt(99) == 9, "a 10 ms tick reaches 9 at 99 ms");
  const pl::replay::TickClock zeroRate(0, 0);
  expect(zeroRate.TickAt(100) == 2, "a zero rate falls back to the game's 50 ms tick");
}

}  // namespace

int main() {
  ticksAtTheGamesRate();
  aCustomRateIsHonoured();
  std::printf("TickClockTest: %d checks passed\n", checks);
  return 0;
}
