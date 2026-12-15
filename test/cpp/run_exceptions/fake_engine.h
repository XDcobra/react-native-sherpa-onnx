#pragma once

// A stand-in for libsherpa-onnx-c-api: the same C symbols the SDK wrappers
// call, but every Create / Run / Process / Compute / AddPunct can be told to
// throw a C++ exception. The real engine throws Ort::Exception (a
// std::exception) when an execution provider or a Run fails, or
// std::bad_alloc when memory runs out, and its C API does not catch either.

#include <functional>
#include <set>
#include <string>
#include <vector>

namespace fake_engine {

enum class Throw {
  kNone,
  kRuntimeError,  // like Ort::Exception: derived from std::exception
  kBadAlloc,
  kNonStd,        // a thrown int: not a std::exception
  kOrtBadAllocText,  // Ort::Exception whose text reports std::bad_alloc (ORT caught it)
};

struct State {
  std::function<void(const char*)> beforeEmbeddingCreate;
  Throw create = Throw::kNone;
  Throw run = Throw::kNone;
  // Live objects handed out by the fake engine: a leak shows as non-zero.
  int liveHandles = 0;
  int liveStreams = 0;
  int liveResults = 0;
  // Provider steps of the init fallback: `cpu`, `xnnpack`, `nnapi`,
  // `coreml/MLProgram`, `coreml/NeuralNetwork` (plain `coreml`, or the format
  // in the config file the ladder hands over). Create or Run throws at the listed steps.
  std::set<std::string> createFailSteps;
  std::set<std::string> runFailSteps;
  // The text of a Create failure at createFailSteps ("" = "fake create failure at <step>").
  std::string createFailText;
  // Every Create in order, as steps.
  std::vector<std::string> createdSteps;
  std::string currentStep = "cpu";
  // SetVoiceSample (VoxLock): -1 like the real C API after a caught exception; the optional
  // allocation failure goes through operator new first (the swallowed bad_alloc).
  int voiceSampleRc = 0;
  bool voiceSampleAllocFailure = false;
  int voiceSampleCalls = 0;
};

// The step a provider string names (see State::createFailSteps).
std::string StepOf(const char* provider);

// The result of the fake SetVoiceSample (counts the call, may fail an allocation first).
int VoiceSampleRc();

State& S();
void Reset();

// Text carried by the thrown exceptions (what the app must see in the error).
constexpr const char* kRunMessage =
    "GetStaticOutputShape: different ranks (fake ORT Run error)";

[[noreturn]] void ThrowNow(Throw kind);

}  // namespace fake_engine
