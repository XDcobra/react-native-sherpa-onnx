#pragma once

// DEBUG-ONLY out-of-memory fault injection.
//
// Lets a device test prove the whole chain (native guard -> JNI / Objective-C
// bridge -> Kotlin / Swift -> JS error code) without a real allocation failure.
// A guarded native call starts with SHERPAONNX_INJECT_OOM("<module>", kRun|kInit);
// when the debug switch names that module and phase, std::bad_alloc is thrown
// there, so the module's existing catch / mapping code handles it exactly like a
// real allocation failure.
//
// Switch (read at every call, so it can be toggled without restarting):
//   Android: system property  debug.sherpaonnx.inject_oom
//   iOS:     environment variable SHERPA_ONNX_INJECT_OOM
// Value: comma-separated entries "<module>[:run|:init]" (default phase run), where
// <module> is one of stt, tts, enhancement, separation, audio_tagging,
// language_id, punctuation, speaker_embedding, alignment, diarization, vad, kws,
// or "all". Example: "enhancement:run" or "stt:init,vad". The spec is read into a
// 128-byte buffer, so entries past 127 characters are ignored (an Android system
// property value is 91 characters at most anyway).
//
// Compiled only when SHERPAONNX_DEBUG_OOM_INJECTION is defined below, which needs
// NDEBUG to be undefined: Android release builds (CMake build type Release adds
// -DNDEBUG) and iOS Release builds (no DEBUG define) contain none of this code;
// SHERPAONNX_INJECT_OOM expands to ((void)0) there. The Android CMake build defines
// SHERPAONNX_RELEASE_BUILD for Release / RelWithDebInfo / MinSizeRel, and the header
// refuses to compile when that is combined with a missing NDEBUG.

#if !defined(NDEBUG) &&                                              \
    (defined(__ANDROID__) || (defined(__APPLE__) && defined(DEBUG)) || \
     defined(SHERPAONNX_OOM_INJECTION_HOST_TEST))
#define SHERPAONNX_DEBUG_OOM_INJECTION 1
#endif

#if defined(SHERPAONNX_DEBUG_OOM_INJECTION) && defined(SHERPAONNX_RELEASE_BUILD)
#error "OOM fault injection must not be compiled into a release build (NDEBUG is not defined)"
#endif

#ifdef SHERPAONNX_DEBUG_OOM_INJECTION

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>

#ifdef __ANDROID__
#include <android/log.h>
#include <sys/system_properties.h>
#endif

namespace sherpaonnx {

enum class OomPhase { kRun, kInit };

// True when `spec` names `module` (or "all") for `phase`. Entries are separated by
// commas, surrounding spaces are ignored, a missing phase suffix means run.
inline bool OomInjectionMatches(const char* spec, const char* module, OomPhase phase) {
  if (spec == nullptr || module == nullptr) return false;
  const size_t moduleLen = std::strlen(module);
  const char* p = spec;
  while (*p != '\0') {
    while (*p == ' ' || *p == ',') ++p;
    const char* start = p;
    while (*p != '\0' && *p != ',') ++p;
    const char* end = p;
    while (end > start && end[-1] == ' ') --end;
    if (end == start) continue;
    const char* colon = static_cast<const char*>(std::memchr(start, ':', end - start));
    const char* nameEnd = colon != nullptr ? colon : end;
    OomPhase entryPhase = OomPhase::kRun;
    if (colon != nullptr) {
      const size_t suffixLen = static_cast<size_t>(end - (colon + 1));
      if (suffixLen == 4 && std::strncmp(colon + 1, "init", 4) == 0) {
        entryPhase = OomPhase::kInit;
      } else if (!(suffixLen == 3 && std::strncmp(colon + 1, "run", 3) == 0)) {
        continue;  // unknown phase: the entry matches nothing
      }
    }
    const size_t nameLen = static_cast<size_t>(nameEnd - start);
    const bool nameMatches =
        (nameLen == 3 && std::strncmp(start, "all", 3) == 0) ||
        (nameLen == moduleLen && std::strncmp(start, module, nameLen) == 0);
    if (nameMatches && entryPhase == phase) return true;
  }
  return false;
}

// Reads the switch into `buf` (an empty string when unset).
inline void ReadOomInjectionSpec(char* buf, size_t size) {
  if (size == 0) return;
  buf[0] = '\0';
#ifdef __ANDROID__
  char value[PROP_VALUE_MAX] = {0};
  if (__system_property_get("debug.sherpaonnx.inject_oom", value) > 0) {
    std::strncpy(buf, value, size - 1);
    buf[size - 1] = '\0';
  }
#else
  const char* value = std::getenv("SHERPA_ONNX_INJECT_OOM");
  if (value != nullptr) {
    std::strncpy(buf, value, size - 1);
    buf[size - 1] = '\0';
  }
#endif
}

inline void MaybeInjectOom(const char* module, OomPhase phase) {
  char spec[128];
  ReadOomInjectionSpec(spec, sizeof(spec));
  if (spec[0] == '\0') return;
  if (!OomInjectionMatches(spec, module, phase)) return;
#ifdef __ANDROID__
  __android_log_print(ANDROID_LOG_WARN, "SherpaOnnx",
                      "debug OOM injection fired: module=%s phase=%s", module,
                      phase == OomPhase::kInit ? "init" : "run");
#else
  std::fprintf(stderr, "[SherpaOnnx] debug OOM injection fired: module=%s phase=%s\n",
               module, phase == OomPhase::kInit ? "init" : "run");
#endif
  throw std::bad_alloc();
}

}  // namespace sherpaonnx

#define SHERPAONNX_INJECT_OOM(module, phase) \
  ::sherpaonnx::MaybeInjectOom(module, ::sherpaonnx::OomPhase::phase)

#else  // release: no injection code

#define SHERPAONNX_INJECT_OOM(module, phase) ((void)0)

#endif  // SHERPAONNX_DEBUG_OOM_INJECTION
