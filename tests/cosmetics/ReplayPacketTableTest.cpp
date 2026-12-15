/**
 * @file ReplayPacketTableTest.cpp
 * @brief Host test for the generated packet table and the seam's fail-closed contract.
 *
 * The table is generated data, so the test pins the invariants a generator can break: sorted and
 * unique ids, every row named, every size plausible, and an unknown id refused. The seam is the
 * other half: it must ask for the slot indices the offsets archive names, and it must come back
 * incomplete when either slot fails to resolve — a hook without a round trip would record packets
 * nobody has verified.
 */

#include <cstdio>
#include <cstdlib>
#include <string_view>

#include "pl/replay/PacketSeam.hpp"
#include "pl/replay/ReplayPacketTable.hpp"

namespace {

int checks = 0;

void expect(bool condition, const char *what) {
  ++checks;
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    std::abort();
  }
}

void tableIsWellFormed() {
  expect(pl::replay::PacketSpecCount() > 200, "the table covers the packet set");
  expect(!pl::replay::PacketTableVersion().empty(), "the table names the build it came from");

  std::uint32_t previous = 0;
  for (std::size_t i = 0; i < pl::replay::PacketSpecCount(); ++i) {
    const pl::replay::PacketSpec *spec = pl::replay::PacketSpecAt(i);
    expect(spec != nullptr, "every index in range has a row");
    expect(spec->id > previous, "ids are sorted and unique");
    expect(spec->name != nullptr && spec->name[0] != '\0', "every row is named");
    expect(spec->size >= 32, "every packet object is at least a vtable pointer and a handler");
    expect(pl::replay::FindPacket(spec->id) == spec, "every row is reachable by its id");
    previous = spec->id;
  }
  expect(pl::replay::PacketSpecAt(pl::replay::PacketSpecCount()) == nullptr, "the table ends");

  const pl::replay::PacketSpec *text = pl::replay::FindPacket(9);
  expect(text != nullptr, "packet id 9 is in the table");
  expect(std::string_view(text->name) == "TextPacket", "id 9 is TextPacket");
}

void unknownIdsAreRefused() {
  expect(pl::replay::FindPacket(0) == nullptr, "id 0 is not a packet");
  expect(pl::replay::FindPacket(9999) == nullptr, "an id beyond the table is refused");
}

std::size_t g_askedSlot = 0;
std::string_view g_askedType;

std::uintptr_t StubResolver(std::string_view typeInfoName, std::size_t slot, std::string_view) {
  g_askedType = typeInfoName;
  g_askedSlot = slot;
  if (slot == pl::replay::HandleSlot()) return 0x1000;
  if (slot == pl::replay::DeserializeSlot()) return 0x2000;
  return 0;
}

std::uintptr_t HalfResolver(std::string_view, std::size_t slot, std::string_view) {
  return slot == pl::replay::HandleSlot() ? 0x1000 : 0;
}

void seamAsksForTheVerifiedSlots() {
  const pl::replay::PacketSeam seam =
      pl::replay::ResolvePacketSeamWith(&StubResolver, "libminecraftpe.so");

  expect(std::string_view(g_askedType) == "19ClientNetworkHandler",
         "the seam resolves the ClientNetworkHandler RTTI name");
  expect(pl::replay::HandleSlot() == 30, "handle is slot 30 on the verified build");
  expect(pl::replay::DeserializeSlot() == 92, "deserialize is slot 92 on the verified build");
  expect(seam.complete(), "a seam with both slots is complete");
  expect(seam.handle == 0x1000 && seam.deserialize == 0x2000, "the addresses are the resolved ones");
}

void seamIsAllOrNothing() {
  const pl::replay::PacketSeam half =
      pl::replay::ResolvePacketSeamWith(&HalfResolver, "libminecraftpe.so");
  expect(!half.complete(), "a seam missing deserialize is incomplete");
  expect(half.handle == 0 && half.deserialize == 0,
         "an incomplete seam exposes no address, so no caller can hook half of it");

  const pl::replay::PacketSeam none = pl::replay::ResolvePacketSeamWith(nullptr, "libminecraftpe.so");
  expect(!none.complete(), "no resolver means no seam");
}

}  // namespace

int main() {
  tableIsWellFormed();
  unknownIdsAreRefused();
  seamAsksForTheVerifiedSlots();
  seamIsAllOrNothing();
  std::printf("ReplayPacketTableTest: %d checks passed\n", checks);
  return 0;
}
