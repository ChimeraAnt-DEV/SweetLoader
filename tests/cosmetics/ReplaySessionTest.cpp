/**
 * @file ReplaySessionTest.cpp
 * @brief Host test for the world-join/world-leave transitions.
 */

#include <cstdio>
#include <cstdlib>
#include <string>

#include "pl/replay/ReplaySession.hpp"

namespace {

int checks = 0;

void expect(bool condition, const char *what) {
  ++checks;
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    std::abort();
  }
}

struct Fake {
  int starts = 0;
  int stops = 0;
  bool startSucceeds = true;
};

pl::replay::ReplaySession::Hooks HooksFor(Fake &fake) {
  return {[&fake](std::string &error) {
            if (!fake.startSucceeds) {
              error = "no seam";
              return false;
            }
            ++fake.starts;
            return true;
          },
          [&fake](std::string &) {
            ++fake.stops;
            return true;
          }};
}

void aDisabledSessionDoesNothing() {
  Fake fake;
  pl::replay::ReplaySession session(HooksFor(fake), false);
  for (int i = 0; i < 5; ++i) session.Pump(true);
  session.Pump(false);
  expect(fake.starts == 0 && fake.stops == 0, "a disabled session never starts or stops");
  expect(session.state() == pl::replay::ReplaySession::State::Idle, "and stays idle");
}

void aJoinStartsExactlyOneRecording() {
  Fake fake;
  pl::replay::ReplaySession session(HooksFor(fake), true);

  session.Pump(false);
  expect(fake.starts == 0, "standing in a menu starts nothing");

  session.Pump(true);
  expect(fake.starts == 1, "a join starts one recording");
  expect(session.state() == pl::replay::ReplaySession::State::Recording, "and reports recording");

  for (int i = 0; i < 100; ++i) session.Pump(true);
  expect(fake.starts == 1, "staying in the world does not start a second recording");

  session.Pump(false);
  expect(fake.stops == 1, "leaving the world stops it");
  expect(session.state() == pl::replay::ReplaySession::State::Idle, "and returns to idle");
  expect(session.starts() == 1 && session.stops() == 1, "the counters agree");
}

void aFailedStartIsRetriedOnlyAfterTheNextJoin() {
  Fake fake;
  fake.startSucceeds = false;
  pl::replay::ReplaySession session(HooksFor(fake), true);

  session.Pump(true);
  expect(session.state() == pl::replay::ReplaySession::State::Failed, "a refused start is a failure");
  expect(session.lastError() == "no seam", "the reason is kept");

  for (int i = 0; i < 100; ++i) session.Pump(true);
  expect(fake.starts == 0, "a failed session does not retry every frame");

  fake.startSucceeds = true;
  session.Pump(false);
  session.Pump(true);
  expect(fake.starts == 1, "the next join gets a clean attempt");
  expect(session.state() == pl::replay::ReplaySession::State::Recording, "and records");
}

// A player asking for a recording mid-world (`/replay start`) must not need the launcher's
// auto-record switch: that switch is about joins, not about the recorder existing.
void aManualStartWorksWithAutoRecordOff() {
  Fake fake;
  pl::replay::ReplaySession session(HooksFor(fake), false);
  session.Pump(true);
  expect(fake.starts == 0, "auto-record off means a join records nothing");

  std::string error;
  expect(session.StartNow(error), "a manual start is accepted");
  expect(fake.starts == 1, "and installs the recorder");
  expect(session.state() == pl::replay::ReplaySession::State::Recording, "and reports recording");

  expect(!session.StartNow(error), "a second start is refused");
  expect(fake.starts == 1, "and installs nothing");
}

void aManualStartCanBeStoppedByHandOrByLeaving() {
  Fake fake;
  pl::replay::ReplaySession session(HooksFor(fake), false);
  std::string error;
  expect(session.StartNow(error), "start");
  expect(session.StopNow(error), "stop by hand");
  expect(fake.stops == 1, "the recorder stopped once");
  expect(!session.StopNow(error), "a second stop is refused");
  expect(fake.stops == 1, "and stops nothing");

  expect(session.StartNow(error), "start again");
  session.Pump(false);
  expect(fake.stops == 2, "leaving the world stops a manual recording too");
  expect(session.state() == pl::replay::ReplaySession::State::Idle, "and returns to idle");
}

void aManualStartFailureIsReportedAndRetryable() {
  Fake fake;
  fake.startSucceeds = false;
  pl::replay::ReplaySession session(HooksFor(fake), false);
  std::string error;
  expect(!session.StartNow(error), "a refused start is a failure");
  expect(error == "no seam", "the reason is the hook's own");
  expect(session.state() == pl::replay::ReplaySession::State::Failed, "and the state says so");
  expect(!session.StopNow(error), "nothing is recording to stop");

  fake.startSucceeds = true;
  expect(session.StartNow(error), "the next attempt can succeed");
  expect(session.state() == pl::replay::ReplaySession::State::Recording, "and records");
}

}  // namespace

int main() {
  aDisabledSessionDoesNothing();
  aJoinStartsExactlyOneRecording();
  aFailedStartIsRetriedOnlyAfterTheNextJoin();
  aManualStartWorksWithAutoRecordOff();
  aManualStartCanBeStoppedByHandOrByLeaving();
  aManualStartFailureIsReportedAndRetryable();
  std::printf("ReplaySessionTest: %d checks passed\n", checks);
  return 0;
}
