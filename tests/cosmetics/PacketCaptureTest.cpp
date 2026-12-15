/**
 * @file PacketCaptureTest.cpp
 * @brief Host test for the hook-to-recorder adapter.
 *
 * A fake packet stands in for a game object (its vtable has the id and write slots), and a real
 * Recorder writes to a real temp directory, so the test exercises the actual capture path: unknown
 * ids refused, unserializable packets refused, good packets written and counted, and a null packet
 * seen but not written.
 */

#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <string_view>

#include "pl/replay/PacketCapture.hpp"
#include "pl/replay/PacketCodec.hpp"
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
  const auto *packet = static_cast<const FakePacket *>(self);
  static_cast<pl::replay::BinaryStream *>(stream)->base.ownedBuffer = packet->payload;
}

void Slot0() {}

using Slot = void (*)();

Slot g_fakeVtable[20] = {};

void **FakeVtablePointer() { return reinterpret_cast<void **>(&g_fakeVtable[0]); }

void BuildFakeVtable() {
  for (auto &entry : g_fakeVtable) entry = &Slot0;
  g_fakeVtable[2] = reinterpret_cast<Slot>(&FakeId);
  g_fakeVtable[8] = reinterpret_cast<Slot>(&FakeWrite);
}

std::uintptr_t FakeVtableOf(std::string_view, std::string_view) {
  return reinterpret_cast<std::uintptr_t>(&g_fakeVtable[0]);
}

std::string MakeTempDir() {
  std::array<char, 64> pattern{};
  std::snprintf(pattern.data(), pattern.size(), "/tmp/replay-capture-XXXXXX");
  const char *dir = ::mkdtemp(pattern.data());
  return dir != nullptr ? std::string(dir) : std::string();
}

void captureWritesOnlyKnownSerializablePackets() {
  const std::string directory = MakeTempDir();
  expect(!directory.empty(), "a temp directory was created");

  pl::replay::Recorder::Config config;
  config.worldName = "capture test";
  config.levelId = "level-capture";
  config.directory = directory;

  pl::replay::Recorder recorder(config, [](std::string_view) { return true; });
  std::string error;
  expect(recorder.Start(1'700'000'000'000ull, error), "the recorder starts");

  const pl::replay::PacketCodec codec({&FakeVtableOf}, "libminecraftpe.so");
  expect(codec.ready(), "the codec resolved its stream vtables");

  pl::replay::PacketCapture capture(recorder, codec);

  const pl::replay::TickClock clock(1'000'000);
  std::uint64_t nowMillis = 1'000'000;
  capture.SetTickSource([&clock, &nowMillis] { return clock.TickAt(nowMillis); });

  FakePacket text{FakeVtablePointer(), 9, "text bytes"};
  expect(capture.OnPacket(&text), "a known packet is recorded");
  expect(recorder.tick() == 0, "the first packet lands on tick 0");

  nowMillis = 1'000'149;
  expect(capture.OnPacket(&text), "a packet 149 ms later is recorded");
  expect(recorder.tick() == 2, "149 ms is tick 2");

  nowMillis = 1'000'100;
  expect(capture.OnPacket(&text), "a packet whose clock went backwards is still recorded");
  expect(recorder.tick() == 2, "a regressing clock leaves the tick where it was");

  FakePacket unknown{FakeVtablePointer(), 9999, "unknown bytes"};
  expect(!capture.OnPacket(&unknown), "an id this build has no row for is refused");

  FakePacket empty{FakeVtablePointer(), 9, ""};
  expect(!capture.OnPacket(&empty), "a packet that writes nothing is refused");

  expect(!capture.OnPacket(nullptr), "a null packet is refused");

  const auto &stats = capture.stats();
  expect(stats.seen == 6, "every offered packet is counted as seen");
  expect(stats.recorded == 3, "the good packets were recorded");
  expect(stats.unknownId == 1, "the unknown id is counted separately");
  expect(stats.unserializable == 1, "the empty write is counted separately");
  expect(recorder.stats().accepted == 3, "the recorder accepted exactly three records");

  std::string outPath;
  expect(recorder.Stop(outPath, error), "the recording finishes");
  expect(std::filesystem::exists(outPath), "the recording was written to disk");

  std::filesystem::remove_all(directory);
}

}  // namespace

int main() {
  BuildFakeVtable();
  captureWritesOnlyKnownSerializablePackets();
  std::printf("PacketCaptureTest: %d checks passed\n", checks);
  return 0;
}
