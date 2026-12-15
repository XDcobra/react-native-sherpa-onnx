#include "sherpa-onnx-speaker-embedding-wrapper.h"
#include "../common/SoReleaseNoThrow.h"

#include "init/SoRequiredPaths.h"
#include "../ort/ProviderLadder.h"
#include "sherpa-onnx-validate-speaker-embedding.h"

#include <mutex>
#include <unordered_map>
#include <utility>

namespace sherpaonnx {
namespace {

}  // namespace

class SpeakerEmbeddingExtractorWrapper::Impl {
 public:
  speaker_embedding::SpeakerEmbeddingRunner runner;
  bool initialized = false;
  int32_t dim = 0;
  /**
   * The error of the last call on this thread. Calls on one instance run on
   * several threads at once (Android computes off the module thread so that a
   * cancel can reach a running call), and each caller reads the error of its
   * own call right after it: one shared string was a data race, and a
   * cancelled call could read the other call's cleared code.
   */
  struct LastError {
    std::string code;
    std::string message;
  };
  LastError& Mine() const {
    thread_local std::unordered_map<const Impl*, LastError> errors;
    return errors[this];
  }

  void ClearError() {
    Mine() = LastError{};
  }

  void SetError(const std::string& code, const std::string& message) {
    Mine() = LastError{code, message};
  }
};

SpeakerEmbeddingExtractorWrapper::SpeakerEmbeddingExtractorWrapper()
    : pImpl(std::make_unique<Impl>()) {}

SpeakerEmbeddingExtractorWrapper::~SpeakerEmbeddingExtractorWrapper() {
  sherpaonnx::SoReleaseNoThrow([this] { release(); });
}

bool SpeakerEmbeddingEngineConfigInvariants(const SpeakerEmbeddingEngineConfig& config, std::string* error) {
  const SpeakerEmbeddingModelKind kind = ParseSpeakerEmbeddingModelType(config.modelType);
  if (kind == SpeakerEmbeddingModelKind::kUnknown) {
    *error = "Speaker embedding engine config: modelType must be " + SpeakerEmbeddingModelKindChoices();
    return false;
  }
  const SpeakerEmbeddingValidationResult validation =
      ValidateSpeakerEmbeddingPaths(kind, config.paths, "the engine config");
  if (!validation.ok) {
    *error = validation.error;
    return false;
  }
  const char* broken = nullptr;
  if (config.numThreads < 1) broken = "numThreads >= 1";
  else if (config.provider.empty()) broken = "a provider";
  if (broken != nullptr) {
    *error = std::string("Speaker embedding engine config breaks an invariant (") + broken + ")";
    return false;
  }
  return true;
}

SpeakerEmbeddingInitializeResult SpeakerEmbeddingExtractorWrapper::initialize(
    const SpeakerEmbeddingEngineConfig& config) {
  SpeakerEmbeddingInitializeResult result;
  if (pImpl->initialized) {
    release();
  }
  pImpl->ClearError();
  // The config is resolved (ResolveSpeakerEmbeddingInit, or a caller that builds it itself): its
  // invariants are checked, never clamped or detected again.
  std::string invalid;
  if (!SpeakerEmbeddingEngineConfigInvariants(config, &invalid)) {
    result.error = invalid;
    pImpl->SetError(speaker_embedding::kErrInvalidArgument, result.error);
    return result;
  }
  result.modelType =
      SpeakerEmbeddingModelKindToString(ParseSpeakerEmbeddingModelType(config.modelType));
  result.detectedModels = config.detectedModels;

  speaker_embedding::EmbeddingRunnerOptions opts;
  opts.model_path = config.paths.model;
  opts.num_threads = config.numThreads;
  opts.provider = config.provider;
  opts.debug = config.debug;

  auto st = pImpl->runner.Acquire(opts);
  result.providerReport = pImpl->runner.providerReport();
  result.providerAttempts = pImpl->runner.providerResult().attempts;
  if (!st.ok) {
    result.error = st.message;
    result.outOfMemory = st.code == speaker_embedding::kErrOutOfMemory;
    result.providerFailed = pImpl->runner.providerResult().provider_failed;
    pImpl->SetError(st.code.empty() ? speaker_embedding::kErrInit : st.code, result.error);
    return result;
  }

  pImpl->dim = pImpl->runner.dim();
  result.executionProvider = pImpl->runner.executionProvider();
  pImpl->initialized = true;
  result.success = true;
  result.dim = pImpl->dim;
  return result;
}

std::vector<float> SpeakerEmbeddingExtractorWrapper::computeFromSamples(
    const float* samples, int32_t numSamples, int32_t sampleRate,
    const speaker_embedding::CancelToken* cancel) {
  pImpl->ClearError();
  if (!pImpl->initialized || !pImpl->runner.isReady()) {
    pImpl->SetError(speaker_embedding::kErrInstanceNotFound,
                    "Speaker embedding extractor is not initialized");
    return {};
  }
  if (samples == nullptr || numSamples <= 0 || sampleRate <= 0) {
    pImpl->SetError(speaker_embedding::kErrInvalidArgument,
                    "Speaker embedding input samples are empty");
    return {};
  }

  std::vector<float> embedding;
  auto st = pImpl->runner.ComputeFull(samples, numSamples, sampleRate, &embedding,
                                       cancel);
  if (!st.ok) {
    pImpl->SetError(st.code.empty() ? speaker_embedding::kErrCompute : st.code,
                    st.message);
    return {};
  }
  return embedding;
}

std::vector<float> SpeakerEmbeddingExtractorWrapper::computeFromSamples(
    const std::vector<float>& samples, int32_t sampleRate) {
  return computeFromSamples(samples.empty() ? nullptr : samples.data(),
                            static_cast<int32_t>(samples.size()), sampleRate);
}

int32_t SpeakerEmbeddingExtractorWrapper::dim() const { return pImpl->dim; }

bool SpeakerEmbeddingExtractorWrapper::isInitialized() const {
  return pImpl->initialized;
}

std::string SpeakerEmbeddingExtractorWrapper::lastError() const {
  return pImpl->Mine().message;
}

std::string SpeakerEmbeddingExtractorWrapper::executionProvider() const {
  return pImpl->runner.executionProvider();
}

std::string SpeakerEmbeddingExtractorWrapper::lastErrorCode() const {
  return pImpl->Mine().code;
}

void SpeakerEmbeddingExtractorWrapper::release() {
  pImpl->runner.Release();
  pImpl->dim = 0;
  pImpl->initialized = false;
  pImpl->ClearError();
}

class SpeakerEmbeddingManagerWrapper::Impl {
 public:
  mutable std::mutex mu;
  speaker_embedding::SpeakerEmbeddingManagerCore core;
};

SpeakerEmbeddingManagerWrapper::SpeakerEmbeddingManagerWrapper()
    : pImpl(std::make_unique<Impl>()) {}

SpeakerEmbeddingManagerWrapper::~SpeakerEmbeddingManagerWrapper() { sherpaonnx::SoReleaseNoThrow([this] { release(); }); }

bool SpeakerEmbeddingManagerWrapper::create(int32_t dim, bool* outOfMemory) {
  std::lock_guard<std::mutex> lock(pImpl->mu);
  const auto st = pImpl->core.Create(dim);
  if (outOfMemory != nullptr) *outOfMemory = !st.ok && st.code == speaker_embedding::kErrOutOfMemory;
  return st.ok;
}

bool SpeakerEmbeddingManagerWrapper::add(const std::string& name,
                                         const std::vector<float>& flattened,
                                         int32_t count) {
  std::lock_guard<std::mutex> lock(pImpl->mu);
  return pImpl->core.Add(name, flattened, count).ok;
}

bool SpeakerEmbeddingManagerWrapper::remove(const std::string& name) {
  std::lock_guard<std::mutex> lock(pImpl->mu);
  return pImpl->core.Remove(name).ok;
}

std::string SpeakerEmbeddingManagerWrapper::search(
    const std::vector<float>& embedding, float threshold) {
  std::lock_guard<std::mutex> lock(pImpl->mu);
  return pImpl->core.Search(embedding, threshold);
}

bool SpeakerEmbeddingManagerWrapper::verify(
    const std::string& name, const std::vector<float>& embedding,
    float threshold) {
  std::lock_guard<std::mutex> lock(pImpl->mu);
  return pImpl->core.Verify(name, embedding, threshold);
}

bool SpeakerEmbeddingManagerWrapper::contains(const std::string& name) {
  std::lock_guard<std::mutex> lock(pImpl->mu);
  return pImpl->core.Contains(name);
}

int32_t SpeakerEmbeddingManagerWrapper::numSpeakers() const {
  std::lock_guard<std::mutex> lock(pImpl->mu);
  return pImpl->core.NumSpeakers();
}

std::vector<std::string> SpeakerEmbeddingManagerWrapper::allSpeakers() const {
  std::lock_guard<std::mutex> lock(pImpl->mu);
  return pImpl->core.AllSpeakers();
}

std::optional<std::vector<float>> SpeakerEmbeddingManagerWrapper::getEmbedding(
    const std::string& name) const {
  std::lock_guard<std::mutex> lock(pImpl->mu);
  std::optional<std::vector<float>> out;
  const auto st = pImpl->core.GetEmbedding(name, &out);
  if (!st.ok) {
    return std::nullopt;
  }
  return out;
}

int32_t SpeakerEmbeddingManagerWrapper::dim() const {
  std::lock_guard<std::mutex> lock(pImpl->mu);
  return pImpl->core.dim();
}

bool SpeakerEmbeddingManagerWrapper::isInitialized() const {
  std::lock_guard<std::mutex> lock(pImpl->mu);
  return pImpl->core.isReady();
}

void SpeakerEmbeddingManagerWrapper::release() {
  std::lock_guard<std::mutex> lock(pImpl->mu);
  pImpl->core.Release();
}

}  // namespace sherpaonnx
