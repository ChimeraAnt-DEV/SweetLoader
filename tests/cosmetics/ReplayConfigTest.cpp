/**
 * @file ReplayConfigTest.cpp
 * @brief Host test for the recording note the launcher leaves for the game process.
 */

#include <array>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

#include "pl/replay/ReplayConfig.hpp"

namespace {

int checks = 0;

void expect(bool condition, const char *what) {
  ++checks;
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    std::abort();
  }
}

std::string MakeTempDir() {
  std::array<char, 64> pattern{};
  std::snprintf(pattern.data(), pattern.size(), "/tmp/replay-config-XXXXXX");
  const char *dir = ::mkdtemp(pattern.data());
  return dir != nullptr ? std::string(dir) : std::string();
}

void aFullDocumentParses() {
  pl::replay::ReplayConfig config;
  std::string error;
  const bool ok = pl::replay::ParseReplayConfig(
      R"({"enabled":true,"directory":"/data/replays","worldName":"Survival","levelId":"abc"})",
      config, error);
  expect(ok, "a full document parses");
  expect(config.enabled, "enabled is read");
  expect(config.directory == "/data/replays", "the directory is read");
  expect(config.worldName == "Survival", "the world name is read");
  expect(config.levelId == "abc", "the level id is read");
}

void theDefaultIsOff() {
  pl::replay::ReplayConfig config;
  std::string error;
  expect(pl::replay::ParseReplayConfig("{}", config, error), "an empty object parses");
  expect(!config.enabled, "recording defaults to off");
  expect(config.directory.empty(), "with no directory");
}

void malformedInputIsNamed() {
  pl::replay::ReplayConfig config;
  std::string error;

  expect(!pl::replay::ParseReplayConfig("not json", config, error), "garbage is refused");
  expect(error.find("JSON object") != std::string::npos, "and the reason names the problem");

  expect(!pl::replay::ParseReplayConfig(R"({"enabled":"yes"})", config, error),
         "a non-boolean enabled is refused");
  expect(error.find("'enabled'") != std::string::npos, "and names the key");

  expect(!pl::replay::ParseReplayConfig(R"({"enabled":true})", config, error),
         "enabling without a directory is refused");
  expect(error.find("directory") != std::string::npos, "and names the missing field");

  expect(!pl::replay::ParseReplayConfig(R"({"directory":7})", config, error),
         "a non-string directory is refused");
}

void aMissingFileIsNotAnError() {
  pl::replay::ReplayConfig config;
  std::string error;
  const std::string directory = MakeTempDir();
  expect(!pl::replay::ReadReplayConfig(directory + "/nope.json", config, error),
         "a missing file reads as false");
  expect(error == "missing", "and says so");
  expect(!config.enabled, "leaving recording off");
  std::filesystem::remove_all(directory);
}

void aWrittenFileReadsBack() {
  const std::string directory = MakeTempDir();
  const std::string path = directory + "/config.json";
  {
    std::ofstream out(path, std::ios::binary);
    out << R"({"enabled":true,"directory":"/data/replays"})";
  }

  pl::replay::ReplayConfig config;
  std::string error;
  expect(pl::replay::ReadReplayConfig(path, config, error), "the written file reads back");
  expect(config.enabled && config.directory == "/data/replays", "with its values");

  std::filesystem::remove_all(directory);
}

}  // namespace

int main() {
  aFullDocumentParses();
  theDefaultIsOff();
  malformedInputIsNamed();
  aMissingFileIsNotAnError();
  aWrittenFileReadsBack();
  std::printf("ReplayConfigTest: %d checks passed\n", checks);
  return 0;
}
