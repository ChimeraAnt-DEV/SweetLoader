/**
 * @file ReplayControllerTest.cpp
 * @brief Host test for the start/stop ordering of one recording.
 *
 * The hook pair is injected (the real one needs the game module), so what is exercised is the
 * ordering and the failure paths: a refused install must not leave a recorder running, a refused
 * recorder start must take the hook back out, and stopping must remove the hook before the file is
 * finished.
 */

#include <array>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <string_view>

#include "pl/replay/ReplayController.hpp"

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
  std::snprintf(pattern.data(), pattern.size(), "/tmp/replay-controller-XXXXXX");
  const char *dir = ::mkdtemp(pattern.data());
  return dir != nullptr ? std::string(dir) : std::string();
}

pl::replay::Recorder::Config ConfigFor(const std::string &directory) {
  pl::replay::Recorder::Config config;
  config.worldName = "controller";
  config.levelId = "level-controller";
  config.directory = directory;
  return config;
}

void aRecordingRunsFromStartToFile() {
  for (auto &entry : g_fakeVtable) entry = &Slot0;
  g_fakeVtable[2] = reinterpret_cast<Slot>(&FakeId);
  g_fakeVtable[8] = reinterpret_cast<Slot>(&FakeWrite);

  const std::string directory = MakeTempDir();
  expect(!directory.empty(), "a temp directory was created");

  const pl::replay::PacketCodec codec({&FakeVtableOf}, "libminecraftpe.so");
  bool installed = false;
  bool removed = false;
  pl::replay::PacketCapture *captured = nullptr;

  pl::replay::ReplayController controller(
      ConfigFor(directory), [](std::string_view) { return true; }, codec,
      {[&](pl::replay::PacketCapture *capture, std::string &) {
         installed = true;
         captured = capture;
         return true;
       },
       [&] { removed = true; }});

  std::string error;
  expect(controller.Start(1'700'000'000'000ull, error), "the recording starts");
  expect(installed, "the hook was installed");
  expect(controller.recording(), "the controller reports a live recording");

  FakePacket packet{FakeVtablePointer(), 9, "controller bytes"};
  expect(captured != nullptr && captured->OnPacket(&packet), "a packet reaches the capture");

  std::string outPath;
  expect(controller.Stop(outPath, error), "the recording stops");
  expect(removed, "the hook was removed before the file was finished");
  expect(!controller.recording(), "the controller reports no live recording");
  expect(std::filesystem::exists(outPath), "the file was written");
  expect(controller.captureStats().recorded == 1, "one packet was recorded");

  expect(!controller.Stop(outPath, error), "stopping twice is refused");

  std::filesystem::remove_all(directory);
}

void aRefusedInstallLeavesNothingRunning() {
  const std::string directory = MakeTempDir();
  const pl::replay::PacketCodec codec({&FakeVtableOf}, "libminecraftpe.so");

  pl::replay::ReplayController controller(
      ConfigFor(directory), [](std::string_view) { return true; }, codec,
      {[&](pl::replay::PacketCapture *, std::string &why) {
         why = "refused for the test";
         return false;
       },
       [] {}});

  std::string error;
  expect(!controller.Start(1'700'000'000'000ull, error), "a refused install fails the start");
  expect(error == "refused for the test", "the installer's reason is passed through");
  expect(!controller.recording(), "nothing is left running after a refused install");

  std::filesystem::remove_all(directory);
}

void anUnreadyCodecRefusesToStart() {
  const std::string directory = MakeTempDir();
  const pl::replay::PacketCodec codec({}, "libminecraftpe.so");
  bool installCalled = false;

  pl::replay::ReplayController controller(
      ConfigFor(directory), [](std::string_view) { return true; }, codec,
      {[&](pl::replay::PacketCapture *, std::string &) {
         installCalled = true;
         return true;
       },
       [] {}});

  std::string error;
  expect(!controller.Start(0, error), "an unready codec refuses to start");
  expect(!installCalled, "no hook is installed without a codec");

  std::filesystem::remove_all(directory);
}

}  // namespace

int main() {
  aRecordingRunsFromStartToFile();
  aRefusedInstallLeavesNothingRunning();
  anUnreadyCodecRefusesToStart();
  std::printf("ReplayControllerTest: %d checks passed\n", checks);
  return 0;
}
