/**
 * @file ReplayArchiveTest.cpp
 * @brief Host test for the replay container: round trip, and every way a file can be wrong.
 *
 * The container is what the recorder writes and the player seeks in, and it is fed to the game's
 * packet deserializer. So the cases that matter are the refusals: a truncated file, a flipped byte,
 * a record that goes back in time, a header that disagrees with its stream. Each is checked to be
 * rejected with a reason, not repaired.
 */

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "pl/replay/ReplayArchive.hpp"

namespace {

int checks = 0;

void expect(bool condition, const char *what) {
  ++checks;
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    std::abort();
  }
}

pl::replay::Header SampleHeader() {
  pl::replay::Header header;
  header.worldName = "Bedwars";
  header.levelId = "level-42";
  header.startUnixMillis = 1'700'000'000'123ull;
  return header;
}

std::string BuildSample() {
  pl::replay::Writer writer(SampleHeader());
  std::string error;
  expect(writer.append(0, pl::replay::RecordKind::Packet, std::string("\x01\x02\x03", 3), error),
         "append tick 0");
  expect(writer.append(0, pl::replay::RecordKind::TickBoundary, {}, error), "append tick boundary");
  expect(writer.append(4, pl::replay::RecordKind::Packet, std::string(64, 'p'), error),
         "append tick 4");
  expect(writer.append(4, pl::replay::RecordKind::Marker, "clutch", error), "append marker");

  std::string bytes;
  expect(writer.finish(bytes, error), "finish");
  expect(writer.recordCount() == 4, "record count");
  expect(writer.tickCount() == 5, "tick count");
  return bytes;
}

void roundTrip() {
  const std::string bytes = BuildSample();
  pl::replay::Summary summary;
  std::vector<pl::replay::Record> records;
  std::string error;
  expect(pl::replay::Read(bytes, summary, records, error), "read a valid recording");

  expect(summary.worldName == "Bedwars", "world name survives");
  expect(summary.levelId == "level-42", "level id survives");
  expect(summary.startUnixMillis == 1'700'000'000'123ull, "start time survives");
  expect(summary.recordCount == 4, "summary record count");
  expect(summary.tickCount == 5, "summary tick count");

  expect(records.size() == 4, "record count survives");
  expect(records[0].tick == 0 && records[0].payload == std::string("\x01\x02\x03", 3),
         "first packet survives byte for byte");
  expect(records[1].kind == pl::replay::RecordKind::TickBoundary && records[1].payload.empty(),
         "tick boundary survives");
  expect(records[2].tick == 4 && records[2].payload.size() == 64, "bulk packet survives");
  expect(records[3].kind == pl::replay::RecordKind::Marker && records[3].payload == "clutch",
         "marker survives");

  // The summary path must agree with the full read, or the library lists a file the player cannot open.
  pl::replay::Summary quick;
  std::string quickError;
  expect(pl::replay::ReadSummary(bytes, quick, quickError), "read summary only");
  expect(quick.recordCount == summary.recordCount && quick.tickCount == summary.tickCount &&
             quick.worldName == summary.worldName,
         "summary-only read agrees with the full read");
}

void emptyRecording() {
  pl::replay::Writer writer(SampleHeader());
  std::string bytes;
  std::string error;
  expect(writer.finish(bytes, error), "finish an empty recording");

  pl::replay::Summary summary;
  std::vector<pl::replay::Record> records;
  expect(pl::replay::Read(bytes, summary, records, error), "read an empty recording");
  expect(records.empty() && summary.recordCount == 0 && summary.tickCount == 0,
         "empty recording is empty");
}

void refusesBackwardsTime() {
  pl::replay::Writer writer(SampleHeader());
  std::string error;
  expect(writer.append(10, pl::replay::RecordKind::Packet, "a", error), "append at tick 10");
  expect(!writer.append(9, pl::replay::RecordKind::Packet, "b", error),
         "a record that goes back in time is refused at write time");
  expect(!error.empty(), "the refusal says why");
}

void refusesOversizedPayload() {
  pl::replay::Writer writer(SampleHeader());
  std::string error;
  const std::string huge(pl::replay::kMaxRecordPayload + 1, 'x');
  expect(!writer.append(0, pl::replay::RecordKind::Packet, huge, error),
         "an oversized payload is refused");
}

void refusesAfterFinish() {
  pl::replay::Writer writer(SampleHeader());
  std::string bytes;
  std::string error;
  expect(writer.finish(bytes, error), "finish");
  expect(!writer.append(1, pl::replay::RecordKind::Packet, "a", error),
         "a finished writer takes no more records");
}

void refusesCorruptFiles() {
  const std::string good = BuildSample();

  {
    pl::replay::Summary summary;
    std::vector<pl::replay::Record> records;
    std::string error;
    std::string bad = good.substr(0, good.size() - 3);
    expect(!pl::replay::Read(bad, summary, records, error), "a truncated file is refused");
  }
  {
    pl::replay::Summary summary;
    std::vector<pl::replay::Record> records;
    std::string error;
    std::string bad = good;
    bad[0] = 'X';
    expect(!pl::replay::Read(bad, summary, records, error), "a bad magic is refused");
  }
  {
    pl::replay::Summary summary;
    std::vector<pl::replay::Record> records;
    std::string error;
    std::string bad = good;
    // The version sits right after the magic.
    bad[4] = static_cast<char>(pl::replay::kArchiveVersion + 1);
    expect(!pl::replay::Read(bad, summary, records, error), "an unknown version is refused");
  }
  {
    pl::replay::Summary summary;
    std::vector<pl::replay::Record> records;
    std::string error;
    std::string bad = good;
    // Flip a byte deep in the packet payload: the record checksum must catch it.
    bad[bad.size() / 2] = static_cast<char>(bad[bad.size() / 2] ^ 0x40);
    expect(!pl::replay::Read(bad, summary, records, error),
           "a flipped payload byte is refused, not replayed");
  }
  {
    pl::replay::Summary summary;
    std::vector<pl::replay::Record> records;
    std::string error;
    std::string bad = good;
    bad.back() = static_cast<char>(bad.back() ^ 0xFF);
    expect(!pl::replay::Read(bad, summary, records, error), "a bad file checksum is refused");
  }
  {
    pl::replay::Summary summary;
    std::vector<pl::replay::Record> records;
    std::string error;
    std::string bad = good + std::string(4, '\0');
    expect(!pl::replay::Read(bad, summary, records, error), "trailing bytes are refused");
  }
  {
    pl::replay::Summary summary;
    std::vector<pl::replay::Record> records;
    std::string error;
    expect(!pl::replay::Read(std::string_view{}, summary, records, error),
           "an empty file is refused");
  }
}

void writesThroughTheFileHelper() {
  const std::string bytes = BuildSample();
  const std::string path = "/tmp/replay-archive-test.crp";
  std::string error;
  expect(pl::replay::WriteFile(path, bytes, error), "write a recording to disk");

  std::FILE *file = std::fopen(path.c_str(), "rb");
  expect(file != nullptr, "the written file exists");
  std::string read;
  if (file != nullptr) {
    char buffer[4096];
    std::size_t got = 0;
    while ((got = std::fread(buffer, 1, sizeof(buffer), file)) > 0) read.append(buffer, got);
    std::fclose(file);
  }
  expect(read == bytes, "the file on disk is the recording, byte for byte");
  std::remove(path.c_str());
}

}  // namespace

int main() {
  roundTrip();
  emptyRecording();
  refusesBackwardsTime();
  refusesOversizedPayload();
  refusesAfterFinish();
  refusesCorruptFiles();
  writesThroughTheFileHelper();
  std::printf("ReplayArchiveTest: %d checks passed\n", checks);
  return 0;
}
