/**
 * @file ReplayRecorderTest.cpp
 * @brief Host test for the recording state machine.
 *
 * The recorder is the one place that decides what enters a replay file, and the file is later fed to
 * the game's packet deserializer. So the cases here are the decisions: a packet that fails its round
 * trip is dropped and counted (not written, not fatal), a pause records nothing, a tick cannot go
 * backwards, the record ceiling truncates rather than grows, and a stopped recording reads back with
 * the timeline it actually had.
 */

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

#include "pl/replay/ReplayArchive.hpp"
#include "pl/replay/ReplayRecorder.hpp"

namespace {

int checks = 0;

void expect(bool condition, const char *what) {
  ++checks;
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    std::abort();
  }
}

std::string TempDir() {
  const std::string dir = "/tmp/replay-recorder-test";
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  return dir;
}

pl::replay::Recorder::Config Config(const std::string &dir) {
  pl::replay::Recorder::Config config;
  config.worldName = "Sky Wars #1";
  config.levelId = "level-7";
  config.directory = dir;
  return config;
}

/** Accepts everything except the sentinel that stands for a packet the game could not re-read. */
pl::replay::Recorder::Validator Validator() {
  return [](std::string_view payload) { return payload != "bad"; };
}

void recordsAndWrites() {
  const std::string dir = TempDir();
  pl::replay::Recorder recorder(Config(dir), Validator());
  std::string error;

  expect(!recorder.Capture(pl::replay::RecordKind::Packet, "early", error),
         "capture before start is refused");

  expect(recorder.Start(1'700'000'000'000ull, error), "start");
  expect(recorder.state() == pl::replay::Recorder::State::Recording, "recording after start");

  expect(recorder.Capture(pl::replay::RecordKind::Packet, "p0", error), "capture at tick 0");
  expect(recorder.AdvanceTo(2, error), "advance to tick 2");
  expect(recorder.Capture(pl::replay::RecordKind::Packet, "p2", error), "capture at tick 2");
  expect(recorder.Capture(pl::replay::RecordKind::Marker, "clutch", error), "capture a marker");

  expect(!recorder.AdvanceTo(1, error), "the tick cannot go backwards");
  expect(recorder.tick() == 2, "a refused advance leaves the tick alone");

  std::string path;
  expect(recorder.Stop(path, error), "stop");
  expect(recorder.state() == pl::replay::Recorder::State::Finished, "finished after stop");
  expect(std::filesystem::exists(path), "the recording exists on disk");
  expect(path.find("Sky-Wars--1-") != std::string::npos, "the file name is derived from the world");

  // Read it back the way the player will.
  std::FILE *file = std::fopen(path.c_str(), "rb");
  expect(file != nullptr, "open the recording");
  std::string bytes;
  if (file != nullptr) {
    char buffer[4096];
    std::size_t got = 0;
    while ((got = std::fread(buffer, 1, sizeof(buffer), file)) > 0) bytes.append(buffer, got);
    std::fclose(file);
  }

  pl::replay::Summary summary;
  std::vector<pl::replay::Record> records;
  expect(pl::replay::Read(bytes, summary, records, error), "the recording reads back");

  expect(summary.worldName == "Sky Wars #1", "the world name round trips");
  expect(summary.levelId == "level-7", "the level id round trips");
  expect(summary.startUnixMillis == 1'700'000'000'000ull, "the start time round trips");
  // Two packets, one marker, and the closing boundary that states the real end of the timeline.
  expect(records.size() == 4, "every capture plus the closing boundary is in the file");
  expect(summary.tickCount == 3, "the timeline runs to the last tick, not the last packet");
  expect(records.back().kind == pl::replay::RecordKind::TickBoundary && records.back().tick == 2,
         "the closing boundary is at the final tick");

  expect(recorder.stats().accepted == 3 && recorder.stats().dropped == 0, "stats count the captures");
  expect(recorder.stats().bytes == 2 + 2 + 6, "stats count the payload bytes");
}

void dropsBadPackets() {
  const std::string dir = TempDir();
  pl::replay::Recorder recorder(Config(dir), Validator());
  std::string error;
  expect(recorder.Start(42, error), "start");

  expect(recorder.Capture(pl::replay::RecordKind::Packet, "good", error), "a good packet is kept");
  expect(!recorder.Capture(pl::replay::RecordKind::Packet, "bad", error),
         "a packet that fails its round trip is refused");
  expect(!error.empty(), "the refusal says why");
  expect(recorder.Capture(pl::replay::RecordKind::Packet, "good2", error),
         "a later good packet is still kept");

  std::string path;
  expect(recorder.Stop(path, error), "stop");
  expect(recorder.stats().accepted == 2, "two packets were kept");
  expect(recorder.stats().dropped == 1, "the bad packet is counted as dropped");

  std::FILE *file = std::fopen(path.c_str(), "rb");
  std::string bytes;
  if (file != nullptr) {
    char buffer[4096];
    std::size_t got = 0;
    while ((got = std::fread(buffer, 1, sizeof(buffer), file)) > 0) bytes.append(buffer, got);
    std::fclose(file);
  }
  pl::replay::Summary summary;
  std::vector<pl::replay::Record> records;
  expect(pl::replay::Read(bytes, summary, records, error), "the recording reads back");
  for (const auto &record : records) {
    expect(record.payload != "bad", "the dropped packet is not in the file");
  }
}

void pauseRecordsNothing() {
  const std::string dir = TempDir();
  pl::replay::Recorder recorder(Config(dir), Validator());
  std::string error;
  expect(recorder.Start(1, error), "start");
  expect(recorder.Capture(pl::replay::RecordKind::Packet, "a", error), "capture before pause");
  expect(recorder.Pause(), "pause");
  expect(recorder.Capture(pl::replay::RecordKind::Packet, "b", error),
         "capture during a pause is accepted and ignored");
  expect(recorder.Resume(), "resume");
  expect(recorder.Capture(pl::replay::RecordKind::Packet, "c", error), "capture after resume");

  std::string path;
  expect(recorder.Stop(path, error), "stop");
  expect(recorder.stats().accepted == 2 && recorder.stats().dropped == 0,
         "a pause neither records nor counts as a failure");
}

void truncatesAtTheCeiling() {
  const std::string dir = TempDir();
  auto config = Config(dir);
  config.maxRecords = 2;
  pl::replay::Recorder recorder(config, Validator());
  std::string error;
  expect(recorder.Start(1, error), "start");

  expect(recorder.Capture(pl::replay::RecordKind::Packet, "a", error), "first record");
  expect(recorder.Capture(pl::replay::RecordKind::Packet, "b", error), "second record");
  expect(!recorder.Capture(pl::replay::RecordKind::Packet, "c", error), "the ceiling refuses");
  expect(recorder.stats().truncated, "the truncation is reported, not silent");

  std::string path;
  expect(recorder.Stop(path, error), "stop");
}

void refusesMisuse() {
  const std::string dir = TempDir();
  auto config = Config(dir);
  config.directory.clear();
  pl::replay::Recorder recorder(config, Validator());
  std::string error;
  expect(!recorder.Start(1, error), "a recording with no directory is refused");

  pl::replay::Recorder second(Config(dir), Validator());
  expect(second.Start(1, error), "start");
  expect(!second.Start(2, error), "a second start while recording is refused");

  std::string path;
  expect(second.Stop(path, error), "stop");
  expect(!second.Stop(path, error), "a second stop is refused");
  expect(!second.Pause(), "pause after stop is refused");
}

}  // namespace

int main() {
  recordsAndWrites();
  dropsBadPackets();
  pauseRecordsNothing();
  truncatesAtTheCeiling();
  refusesMisuse();
  std::printf("ReplayRecorderTest: %d checks passed\n", checks);
  return 0;
}
