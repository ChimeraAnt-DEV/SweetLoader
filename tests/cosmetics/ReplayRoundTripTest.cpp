/**
 * @file ReplayRoundTripTest.cpp
 * @brief Records through the real capture path and reads the file back.
 *
 * The recording path is only useful if what it writes is what a player can read, so this drives the
 * whole chain — fake packet, codec, capture, recorder, writer — to a file, then opens that file with
 * the archive reader and compares the timeline, the payloads and the header. A change that breaks
 * the reader or the writer shows up here rather than on a phone.
 */

#include <array>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>

#include "pl/replay/PacketCapture.hpp"
#include "pl/replay/PacketCodec.hpp"
#include "pl/replay/ReplayArchive.hpp"
#include "pl/replay/ReplayRecorder.hpp"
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

struct FakePacket {
  void **vtable;
  std::uint32_t id;
  std::string payload;
};

std::int32_t FakeId(const void *self) {
  return static_cast<std::int32_t>(static_cast<const FakePacket *>(self)->id);
}

void FakeWrite(const void *self, void *stream) {
  static_cast<pl::replay::BinaryStream *>(stream)->base.ownedBuffer =
      static_cast<const FakePacket *>(self)->payload;
}

void Slot0() {}
using Slot = void (*)();
Slot g_fakeVtable[20] = {};

void **FakeVtablePointer() { return reinterpret_cast<void **>(&g_fakeVtable[0]); }

std::uintptr_t FakeVtableOf(std::string_view, std::string_view) {
  return reinterpret_cast<std::uintptr_t>(&g_fakeVtable[0]);
}

std::string MakeTempDir() {
  std::array<char, 64> pattern{};
  std::snprintf(pattern.data(), pattern.size(), "/tmp/replay-roundtrip-XXXXXX");
  const char *dir = ::mkdtemp(pattern.data());
  return dir != nullptr ? std::string(dir) : std::string();
}

std::string ReadWholeFile(const std::string &path) {
  std::ifstream in(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

void recordedFileReadsBack() {
  for (auto &entry : g_fakeVtable) entry = &Slot0;
  g_fakeVtable[2] = reinterpret_cast<Slot>(&FakeId);
  g_fakeVtable[8] = reinterpret_cast<Slot>(&FakeWrite);

  const std::string directory = MakeTempDir();
  expect(!directory.empty(), "a temp directory was created");

  pl::replay::Recorder::Config config;
  config.worldName = "round trip";
  config.levelId = "level-round-trip";
  config.directory = directory;

  pl::replay::Recorder recorder(config, [](std::string_view) { return true; });
  std::string error;
  expect(recorder.Start(1'700'000'000'123ull, error), "the recorder starts");

  const pl::replay::PacketCodec codec({&FakeVtableOf}, "libminecraftpe.so");
  pl::replay::PacketCapture capture(recorder, codec);

  const pl::replay::TickClock clock(10'000);
  std::uint64_t nowMillis = 10'000;
  capture.SetTickSource([&clock, &nowMillis] { return clock.TickAt(nowMillis); });

  FakePacket first{FakeVtablePointer(), 9, "first"};
  FakePacket second{FakeVtablePointer(), 9, "second"};
  FakePacket third{FakeVtablePointer(), 9, "third"};

  expect(capture.OnPacket(&first), "the first packet is recorded");
  nowMillis = 10'100;  // tick 2
  expect(capture.OnPacket(&second), "the second packet is recorded");
  expect(capture.OnPacket(&third), "the third packet is recorded on the same tick");

  std::string outPath;
  expect(recorder.Stop(outPath, error), "the recording finishes");

  const std::string bytes = ReadWholeFile(outPath);
  expect(!bytes.empty(), "the file has content");

  pl::replay::Summary summary;
  std::vector<pl::replay::Record> records;
  expect(pl::replay::Read(bytes, summary, records, error), "the file reads back");

  expect(summary.worldName == "round trip", "the header carries the world name");
  expect(summary.levelId == "level-round-trip", "the header carries the level id");
  expect(summary.startUnixMillis == 1'700'000'000'123ull, "the header carries the start time");
  // tickCount is a count, not the last index: ticks 0..2 span three.
  expect(summary.tickCount == 3, "the timeline spans three ticks");

  // Three packets plus the closing boundary Stop writes.
  expect(records.size() == 4, "three packets and one closing boundary");
  expect(records[0].tick == 0 && records[0].payload == "first", "the first record is intact");
  expect(records[1].tick == 2 && records[1].payload == "second", "the second record kept its tick");
  expect(records[2].tick == 2 && records[2].payload == "third", "the third shares the tick");
  expect(records[3].kind == pl::replay::RecordKind::TickBoundary, "the last record is the boundary");
  expect(records[3].tick == 2, "the boundary sits on the final tick");

  pl::replay::Summary summaryOnly;
  expect(pl::replay::ReadSummary(bytes, summaryOnly, error), "the summary reads without the records");
  expect(summaryOnly.recordCount == summary.recordCount, "both readers agree on the count");
  expect(summaryOnly.tickCount == summary.tickCount, "both readers agree on the timeline");

  std::filesystem::remove_all(directory);
}

}  // namespace

int main() {
  recordedFileReadsBack();
  std::printf("ReplayRoundTripTest: %d checks passed\n", checks);
  return 0;
}
