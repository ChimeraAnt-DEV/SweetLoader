/**
 * @file BerryApiJniLocalRefTest.cpp
 * @brief Proves the BerryApi JNI catalog builders release the local references they create.
 *
 * The JVM local reference table is a fixed-size window (typically 512 entries). A builder that
 * creates one jstring per field and never deletes it exhausts that window on a large catalog, and
 * ART aborts the process with `local reference table overflow`. This test compiles the real
 * BerryApiJni.cpp against a counting stub JNIEnv and asserts the live-reference count after each
 * call is exactly the returned array, independent of catalog or preset count.
 */

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <jni.h>

#include "pl/runtime/BerryApiBridge.h"
#include "pl/runtime/BerryCosmeticMirror.hpp"

namespace pl::berry {
namespace {

CosmeticApiMirror g_api{};
bool g_available = true;
std::uint32_t g_assetCount = 0;
std::uint32_t g_presetCount = 0;

std::uint32_t CountAssets() { return g_assetCount; }

std::int32_t ListAssets(CosmeticAssetMirror *out, std::size_t cap, std::size_t *count) {
  const std::size_t n = g_assetCount < cap ? g_assetCount : cap;
  for (std::size_t i = 0; i < n; ++i) {
    CosmeticAssetMirror &a = out[i];
    std::memset(&a, 0, sizeof(a));
    std::snprintf(a.id, sizeof(a.id), "asset_%zu", i);
    std::strncpy(a.animation, "idle", sizeof(a.animation) - 1);
    std::strncpy(a.pack, "pack", sizeof(a.pack) - 1);
    std::strncpy(a.author, "author", sizeof(a.author) - 1);
    a.slot = 1;
    a.scale = 1.0f;
  }
  *count = n;
  return 0;
}

void ReadStats(CosmeticStatsMirror *out) {
  std::memset(out, 0, sizeof(*out));
  out->preset_count = g_presetCount;
}

std::int32_t ListPresets(char *names, std::size_t nameCap, std::size_t cap, std::size_t *count) {
  const std::size_t n = g_presetCount < cap ? g_presetCount : cap;
  for (std::size_t i = 0; i < n; ++i) {
    std::snprintf(names + i * nameCap, nameCap, "preset_%zu", i);
  }
  *count = n;
  return 0;
}

} // namespace

void TestConfigure(std::uint32_t assets, std::uint32_t presets, bool available) {
  g_available = available;
  g_assetCount = assets;
  g_presetCount = presets;
  g_api = CosmeticApiMirror{};
  g_api.list = &ListAssets;
  g_api.registry_count = &CountAssets;
  g_api.stats = &ReadStats;
  g_api.preset_names = &ListPresets;
}

const CosmeticApiMirror *CosmeticApi() { return g_available ? &g_api : nullptr; }

} // namespace pl::berry

extern "C" {
JNIEXPORT jobjectArray JNICALL
Java_org_chimeramc_client_preloader_BerryApi_nativeCosmeticCatalog(JNIEnv *, jclass);
JNIEXPORT jobjectArray JNICALL
Java_org_chimeramc_client_preloader_BerryApi_nativeCosmeticPresetNames(JNIEnv *, jclass);
}

namespace {

int checks = 0;

void expect(bool condition, const char *what) {
  ++checks;
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    std::abort();
  }
}

} // namespace

int main() {
  JNIEnv env;

  // The catalog builder creates 20 strings plus a row array per asset. With no DeleteLocalRef the
  // live count grew by 21 per asset; it must stay at 1 (the returned array) for any size.
  for (std::uint32_t count : {0u, 3u, 200u}) {
    pl::berry::TestConfigure(count, 0, true);
    jnistub::refs().reset();
    jobjectArray out =
        Java_org_chimeramc_client_preloader_BerryApi_nativeCosmeticCatalog(&env, nullptr);
    expect(out != nullptr, "catalog returns an array");
    expect(jnistub::refs().live == 1,
           "catalog leaves exactly the returned array live, regardless of asset count");
    expect(jnistub::refs().created >= static_cast<int>(count),
           "catalog creates references for the assets it reports");
  }

  // The preset builder creates one string per preset; same invariant.
  for (std::uint32_t count : {0u, 5u, 600u}) {
    pl::berry::TestConfigure(0, count, true);
    jnistub::refs().reset();
    jobjectArray out =
        Java_org_chimeramc_client_preloader_BerryApi_nativeCosmeticPresetNames(&env, nullptr);
    expect(out != nullptr, "preset names return an array");
    expect(jnistub::refs().live == 1,
           "preset names leave exactly the returned array live, regardless of preset count");
  }

  // An unavailable surface still takes the empty-array path; the class references must be released
  // there too, or every poll leaks two.
  pl::berry::TestConfigure(0, 0, false);
  jnistub::refs().reset();
  jobjectArray catalog =
      Java_org_chimeramc_client_preloader_BerryApi_nativeCosmeticCatalog(&env, nullptr);
  expect(catalog != nullptr, "an unavailable catalog still returns an empty array");
  expect(jnistub::refs().live == 1, "the empty catalog path releases both class references");

  jnistub::refs().reset();
  jobjectArray presets =
      Java_org_chimeramc_client_preloader_BerryApi_nativeCosmeticPresetNames(&env, nullptr);
  expect(presets != nullptr, "an unavailable preset list still returns an empty array");
  expect(jnistub::refs().live == 1, "the empty preset path releases its class reference");

  std::printf("BerryApiJniLocalRefTest: %d checks passed\n", checks);
  return 0;
}
