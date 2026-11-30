#pragma once

// A stand-in for libsherpa-onnx-c-api: the same C symbols the SDK wrappers
// call, but every Create / Run / Process / Compute / AddPunct can be told to
// throw a C++ exception. The real engine throws Ort::Exception (a
// std::exception) when an execution provider or a Run fails, or
// std::bad_alloc when memory runs out, and its C API does not catch either.

#include <string>

namespace fake_engine {

enum class Throw {
  kNone,
  kRuntimeError,  // like Ort::Exception: derived from std::exception
  kBadAlloc,
  kNonStd,        // a thrown int: not a std::exception
  kOrtBadAllocText,  // Ort::Exception whose text reports std::bad_alloc (ORT caught it)
};

struct State {
  // Provider string of the last offline / online denoiser Create call.
  std::string denoiserProvider;
  Throw create = Throw::kNone;
  Throw run = Throw::kNone;
  // Live objects handed out by the fake engine: a leak shows as non-zero.
  int liveHandles = 0;
  int liveStreams = 0;
  int liveResults = 0;
};

State& S();
void Reset();

// Text carried by the thrown exceptions (what the app must see in the error).
constexpr const char* kRunMessage =
    "GetStaticOutputShape: different ranks (fake ORT Run error)";

[[noreturn]] void ThrowNow(Throw kind);

}  // namespace fake_engine
