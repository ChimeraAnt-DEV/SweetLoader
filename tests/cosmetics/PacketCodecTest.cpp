/**
 * @file PacketCodecTest.cpp
 * @brief Host test for the packet codec.
 *
 * The game's packets cannot be constructed off-device, so the test stands in a fake packet whose
 * vtable slots behave like the real ones (id, write, read, isValid) and checks that the codec
 * dispatches through the slots it claims, sets the stream up correctly, returns the written bytes,
 * and treats a short or overflowing read as a failure. The layouts are pinned too: if the stream
 * structs drift from the game's, every serialization would corrupt memory silently.
 */

#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>

#include "pl/replay/PacketCodec.hpp"

namespace {

int checks = 0;

void expect(bool condition, const char *what) {
  ++checks;
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    std::abort();
  }
}

// A 256-byte value returned through the hidden sret pointer, matching `Packet::read`.
struct ReadResult {
  std::array<std::byte, 256> bytes{};
};

struct FakePacket {
  void **vtable;
  std::uint32_t id;
  std::string payload;
  bool valid;
  std::size_t readLimit;  // bytes the fake "read" consumes; less than the view means a short read
  bool overflow;
};

std::int32_t FakeId(const void *self) {
  return static_cast<std::int32_t>(static_cast<const FakePacket *>(self)->id);
}

std::string_view FakeName(const void *) { return "FakePacket"; }

void FakeWrite(const void *self, void *stream) {
  const auto *packet = static_cast<const FakePacket *>(self);
  auto *out = static_cast<pl::replay::BinaryStream *>(stream);
  out->base.ownedBuffer = packet->payload;
}

ReadResult FakeRead(void *self, void *stream) {
  auto *packet = static_cast<FakePacket *>(self);
  auto *in = static_cast<pl::replay::ReadOnlyBinaryStream *>(stream);
  const std::size_t consumed = packet->readLimit == 0 ? in->view.size() : packet->readLimit;
  packet->payload.assign(in->view.substr(0, consumed));
  in->readPointer = consumed;
  in->overflow = packet->overflow;
  return ReadResult{};
}

bool FakeIsValid(const void *self) { return static_cast<const FakePacket *>(self)->valid; }

void Slot0() {}

using Slot = void (*)();

Slot g_fakeVtable[20] = {};

void **FakeVtablePointer() { return reinterpret_cast<void **>(&g_fakeVtable[0]); }

void BuildFakeVtable() {
  for (auto &entry : g_fakeVtable) entry = &Slot0;
  g_fakeVtable[2] = reinterpret_cast<Slot>(&FakeId);
  g_fakeVtable[3] = reinterpret_cast<Slot>(&FakeName);
  g_fakeVtable[8] = reinterpret_cast<Slot>(&FakeWrite);
  g_fakeVtable[10] = reinterpret_cast<Slot>(&FakeRead);
  g_fakeVtable[12] = reinterpret_cast<Slot>(&FakeIsValid);
}

std::uintptr_t FakeVtableOf(std::string_view name, std::string_view) {
  if (name == "12BinaryStream" || name == "20ReadOnlyBinaryStream") {
    return reinterpret_cast<std::uintptr_t>(&g_fakeVtable[0]);
  }
  return 0;
}

std::uintptr_t MissingVtableOf(std::string_view, std::string_view) { return 0; }

void layoutsMatchTheGame() {
#if defined(_LIBCPP_VERSION)
  // Only meaningful under the game's standard library; libstdc++ has a 32-byte string, and the
  // layout the game sees is what matters (the header asserts it for the Android build).
  expect(sizeof(pl::replay::ReadOnlyBinaryStream) == 64, "ReadOnlyBinaryStream is 64 bytes");
  expect(sizeof(pl::replay::BinaryStream) == 72, "BinaryStream is 72 bytes");
#endif
  expect(pl::replay::kPacketIdSlot == 2, "id is slot 2");
  expect(pl::replay::kPacketWriteSlot == 8, "write is slot 8");
  expect(pl::replay::kPacketReadSlot == 10, "read is slot 10");
  expect(pl::replay::kPacketIsValidSlot == 12, "isValid is slot 12");
}

void codecFailsClosedWithoutVtables() {
  const pl::replay::PacketCodec noOps({}, "libminecraftpe.so");
  expect(!noOps.ready(), "no ops means no codec");

  FakePacket packet{FakeVtablePointer(), 9, "hello", true, 0, false};
  std::string out = "unchanged";
  expect(!noOps.Serialize(&packet, out), "an unready codec writes nothing");
  expect(out.empty(), "an unready codec clears its output rather than returning stale bytes");
  expect(!noOps.Deserialize(&packet, "abc"), "an unready codec reads nothing");

  const pl::replay::PacketCodec missing({&MissingVtableOf}, "libminecraftpe.so");
  expect(!missing.ready(), "unresolved stream vtables leave the codec unready");
}

void codecDispatchesThroughThePacketVtable() {
  const pl::replay::PacketCodec codec({&FakeVtableOf}, "libminecraftpe.so");
  expect(codec.ready(), "both stream vtables resolved");

  FakePacket packet{FakeVtablePointer(), 9, "the payload", true, 0, false};
  expect(codec.IdOf(&packet) == 9, "the id comes from slot 2");
  expect(codec.IdOf(nullptr) == 0, "a null packet has no id");

  std::string out;
  expect(codec.Serialize(&packet, out), "serialize succeeds");
  expect(out == "the payload", "serialize returns the bytes the packet wrote");

  expect(codec.IsValid(&packet), "isValid comes from slot 12");
  packet.valid = false;
  expect(!codec.IsValid(&packet), "isValid reports what the slot reports");
}

void deserializeRequiresAFullRead() {
  const pl::replay::PacketCodec codec({&FakeVtableOf}, "libminecraftpe.so");

  FakePacket packet{FakeVtablePointer(), 9, "", true, 0, false};
  expect(codec.Deserialize(&packet, "abcdef"), "a full read succeeds");
  expect(packet.payload == "abcdef", "the packet received the bytes");

  packet.readLimit = 3;
  expect(!codec.Deserialize(&packet, "abcdef"), "a short read is a failure");

  packet.readLimit = 0;
  packet.overflow = true;
  expect(!codec.Deserialize(&packet, "abcdef"), "an overflowing read is a failure");
}

}  // namespace

int main() {
  BuildFakeVtable();
  layoutsMatchTheGame();
  codecFailsClosedWithoutVtables();
  codecDispatchesThroughThePacketVtable();
  deserializeRequiresAFullRead();
  std::printf("PacketCodecTest: %d checks passed\n", checks);
  return 0;
}
