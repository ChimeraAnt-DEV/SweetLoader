// Host-test stand-in for the Android-only GlossHook header.
//
// VtableResolveTest compiles the real src/pl/memory/Vtable.cpp on the build host, and that file
// includes the real pl/Gloss.h, which is `#error`-guarded to Android/arm and pulls in Android
// headers. HookConcurrencyTest likewise compiles the real src/pl/memory/Hook.cpp, which needs the
// hook entry points. This shim declares only what those translation units use, so both can be
// exercised off-device; each test supplies its own definitions. It is placed first on the include
// path for those compiles (see run_tests.sh), so it never shadows the real header for anything else.
#pragma once

#include <cstddef>
#include <cstdint>

#define GLOSS_API

typedef void *GHook;

extern "C" GLOSS_API uintptr_t GlossGetLibSection(const char *lib_name,
                                                  const char *sec_name,
                                                  size_t *sec_size);
extern "C" GLOSS_API void GlossInit(bool is_init_linker);
extern "C" GLOSS_API void GlossEnableLog(bool enable);
extern "C" GLOSS_API GHook GlossHook(void *sym_addr, void *new_func, void **old_func);
extern "C" GLOSS_API void GlossHookDelete(GHook hook);
extern "C" GLOSS_API void GlossHookReplaceNewFunc(GHook hook, void *new_func);
