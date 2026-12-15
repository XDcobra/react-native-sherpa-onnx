#include "speaker-embedding-runner.h"
#include "../common/SoReleaseNoThrow.h"
#include "../ort/ProviderError.h"
#include "../ort/ProviderLadder.h"
#include "../ort/OomInjection.h"

#include "speaker-embedding-registry-key.h"
#include "../ort/NativeRunGuard.h"
#include "sherpa-onnx/c-api/c-api.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <utility>
#include <vector>
#include <sys/stat.h>
#if !defined(_WIN32)
#include <dirent.h>
#endif

#if defined(__ANDROID__)
#include <android/log.h>
#define SE_RUNNER_LOGI(...) \
  __android_log_print(ANDROID_LOG_INFO, "SherpaOnnx:SpeakerEmbedding", __VA_ARGS__)
#else
#define SE_RUNNER_LOGI(...) ((void)0)
#endif

namespace sherpaonnx::speaker_embedding {
namespace {

struct SharedExtractor {
  RegistryKey key;
  const SherpaOnnxSpeakerEmbeddingExtractor* extractor = nullptr;
  int32_t dim = 0;
  /** The execution provider that runs (the attempt that created the engine). */
  std::string execution_provider = "cpu";
  /** The attempts that created it: a cache hit reports these. */
  sherpa_onnx::ProviderLadderResult provider_result;
  mutable std::timed_mutex compute_mutex;

  ~SharedExtractor() {
    if (extractor != nullptr) {
      SherpaOnnxDestroySpeakerEmbeddingExtractor(extractor);
      extractor = nullptr;
    }
  }
};

std::mutex g_registry_mutex;
std::unordered_map<RegistryKey, std::weak_ptr<SharedExtractor>, RegistryKeyHash>
    g_registry;

std::string ResolveEmbeddingModelFile(const std::string& path) {
  if (path.empty()) return path;
  struct stat st;
  if (stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) {
    for (const char* name : {
        "model.onnx",
        "model.ort",
        "model.int8.onnx",
        "model.int8.ort",
        "model.fp16.onnx",
        "model.fp16.ort",
        "model.int4.onnx",
        "model.int4.ort",
        "model.uint8.onnx",
        "model.uint8.ort",
        "model.bf16.onnx",
        "model.bf16.ort"
    }) {
      std::string candidate = path + "/" + name;
      if (stat(candidate.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
        return candidate;
      }
    }
#if !defined(_WIN32)
    DIR* dir = opendir(path.c_str());
    if (dir) {
      std::vector<std::string> onnxFiles;
      while (auto* entry = readdir(dir)) {
        if (entry->d_name[0] == '\0') continue;
        std::string name = entry->d_name;
        if ((name.size() > 5 && name.substr(name.size() - 5) == ".onnx") ||
            (name.size() > 4 && name.substr(name.size() - 4) == ".ort")) {
          onnxFiles.push_back(path + "/" + name);
        }
      }
      closedir(dir);
      if (!onnxFiles.empty()) {
        std::sort(onnxFiles.begin(), onnxFiles.end());
        return onnxFiles.front();
      }
    }
#endif
  }
  return path;
}

bool EmbeddingHasNaN(const std::vector<float>& v) {
  for (float f : v) {
    if (std::isnan(f)) {
      return true;
    }
  }
  return false;
}

}  // namespace

class SpeakerEmbeddingRunner::Impl {
 public:
  std::shared_ptr<SharedExtractor> shared;
  /** The attempts of the last Acquire: the shared extractor's on a hit, the failed ones on a failure. */
  sherpa_onnx::ProviderLadderResult provider_result;
};

SpeakerEmbeddingRunner::SpeakerEmbeddingRunner()
    : impl_(std::make_unique<Impl>()) {}

SpeakerEmbeddingRunner::~SpeakerEmbeddingRunner() { sherpaonnx::SoReleaseNoThrow([this] { Release(); }); }

void SpeakerEmbeddingRunner::Release() {
  if (impl_) {
    impl_->shared.reset();
  }
}

bool SpeakerEmbeddingRunner::isReady() const {
  return impl_ && impl_->shared && impl_->shared->extractor != nullptr;
}

const sherpa_onnx::ProviderLadderResult& SpeakerEmbeddingRunner::providerResult() const {
  return impl_->provider_result;
}

std::string SpeakerEmbeddingRunner::providerReport() const {
  return impl_->provider_result.attempts.empty() ? std::string()
                                                 : impl_->provider_result.ReportJson();
}

const std::string& SpeakerEmbeddingRunner::executionProvider() const {
  static const std::string kCpu = "cpu";
  return isReady() ? impl_->shared->execution_provider : kCpu;
}

int32_t SpeakerEmbeddingRunner::dim() const {
  return isReady() ? impl_->shared->dim : 0;
}

Status SpeakerEmbeddingRunner::Acquire(const EmbeddingRunnerOptions& options) {
  Release();
  impl_->provider_result = sherpa_onnx::ProviderLadderResult{};
  if (options.model_path.empty()) {
    return Status::Fail(kErrInvalidArgument, "embedding model path is empty");
  }

  EmbeddingRunnerOptions resolved_options = options;
  resolved_options.model_path = ResolveEmbeddingModelFile(options.model_path);

  const RegistryKey key = MakeRegistryKey(resolved_options);

  std::lock_guard<std::mutex> lock(g_registry_mutex);
  auto it = g_registry.find(key);
  if (it != g_registry.end()) {
    if (auto existing = it->second.lock()) {
      impl_->shared = std::move(existing);
      impl_->provider_result = impl_->shared->provider_result;
      SE_RUNNER_LOGI(
          "Acquire cache-hit model=%s provider=%s threads=%d debug=%d dim=%d",
          key.model_path.c_str(), key.provider.c_str(), key.num_threads,
          key.debug ? 1 : 0, impl_->shared->dim);
      return Status::Ok();
    }
    g_registry.erase(it);
  }

  SherpaOnnxSpeakerEmbeddingExtractorConfig config;
  std::memset(&config, 0, sizeof(config));
  config.model = key.model_path.c_str();
  config.num_threads = key.num_threads;
  config.debug = key.debug ? 1 : 0;

  const SherpaOnnxSpeakerEmbeddingExtractor* extractor = nullptr;
  const auto ladder = sherpa_onnx::RunProviderLadder(
      key.provider, "speaker embedding",
      [&](const sherpa_onnx::ProviderStep& step, std::string* error) {
        config.provider = step.engine_provider.c_str();
        if (!GuardNativeRunRethrowOom("SherpaOnnxCreateSpeakerEmbeddingExtractor", error, [&] {
              SHERPAONNX_INJECT_OOM("speaker_embedding", kInit);
              extractor = SherpaOnnxCreateSpeakerEmbeddingExtractor(&config);
            })) {
          extractor = nullptr;
          return false;
        }
        if (extractor == nullptr) {
          *error = sherpaonnx::NativeCreateNullMessage("SherpaOnnxCreateSpeakerEmbeddingExtractor");
          return false;
        }
        return true;
      },
          sherpa_onnx::EngineKind::kSherpa);
  impl_->provider_result = ladder;
  if (!ladder.ok) {
    return Status::Fail(ladder.out_of_memory ? kErrOutOfMemory : kErrInit, ladder.error);
  }

  auto created = std::make_shared<SharedExtractor>();
  created->key = key;
  created->extractor = extractor;
  created->dim = SherpaOnnxSpeakerEmbeddingExtractorDim(extractor);
  created->execution_provider = ladder.execution_provider;
  created->provider_result = ladder;
  if (created->dim <= 0) {
    return Status::Fail(kErrInit, "embedding dim is invalid");
  }

  g_registry[key] = created;
  impl_->shared = std::move(created);
  SE_RUNNER_LOGI(
      "Acquire cache-miss create model=%s provider=%s threads=%d debug=%d dim=%d",
      key.model_path.c_str(), key.provider.c_str(), key.num_threads,
      key.debug ? 1 : 0, impl_->shared->dim);
  return Status::Ok();
}

Status SpeakerEmbeddingRunner::ComputeFull(
    const float* audio, int32_t num_samples, int32_t sample_rate,
    std::vector<float>* out_embedding, const CancelToken* cancel) const {
  return Compute(audio, num_samples, sample_rate, {}, out_embedding, cancel);
}

Status SpeakerEmbeddingRunner::Compute(
    const float* audio, int32_t num_samples, int32_t sample_rate,
    const std::vector<SampleRange>& ranges, std::vector<float>* out_embedding,
    const CancelToken* cancel) const {
  if (!isReady()) {
    return Status::Fail(kErrInstanceNotFound, "embedding runner not acquired");
  }
  if (audio == nullptr || out_embedding == nullptr || sample_rate <= 0 ||
      num_samples < 0) {
    return Status::Fail(kErrInvalidArgument, "invalid embedding compute args");
  }

  std::vector<SampleRange> effective = ranges;
  if (effective.empty()) {
    if (num_samples <= 0) {
      return Status::Fail(kErrInvalidArgument, "empty embedding audio");
    }
    effective.push_back(SampleRange{0, num_samples});
  }

  const auto cancelled = [cancel]() {
    return cancel != nullptr && cancel->IsCancelled();
  };
  if (cancelled()) {
    return Status::Fail(kErrCancelled, "cancelled before embedding");
  }

  // Another caller (SID, diarization) may hold the extractor; keep checking
  // the cancel while waiting instead of blocking behind a long run.
  std::unique_lock<std::timed_mutex> compute_lock(
      impl_->shared->compute_mutex, std::defer_lock);
  while (!compute_lock.try_lock_for(std::chrono::milliseconds(10))) {
    if (cancelled()) {
      return Status::Fail(kErrCancelled, "cancelled while waiting");
    }
  }

  // Create / AcceptWaveform / ComputeEmbedding throw on an ONNX Runtime Run or
  // provider error; the C++ exception becomes a failed Status.
  const SherpaOnnxOnlineStream* stream = nullptr;
  Status result = Status::Ok();
  NativeRunFailure guardFailure;
  if (!GuardNativeRunReport("SherpaOnnxSpeakerEmbeddingExtractorComputeEmbedding",
                            &guardFailure, [&] {
                        SHERPAONNX_INJECT_OOM("speaker_embedding", kRun);
                        result = [&]() -> Status {
      const auto* extractor = impl_->shared->extractor;
      const int32_t dim = impl_->shared->dim;
      const auto destroyStream = [&stream]() {
        if (stream != nullptr) {
          SherpaOnnxDestroyOnlineStream(stream);
          stream = nullptr;
        }
      };

      stream = SherpaOnnxSpeakerEmbeddingExtractorCreateStream(extractor);
      if (stream == nullptr) {
        return Status::Fail(kErrCompute, "failed to create embedding stream");
      }

      // One second per chunk: the features are computed while the waveform is
      // fed, so this is where a long input can stop early.
      const int32_t chunk = sample_rate > 0 ? sample_rate : 16000;
      for (const auto& range : effective) {
        int32_t end = range.end <= num_samples ? range.end : num_samples;
        int32_t start = range.start;
        if (start < 0) {
          start = 0;
        }
        const bool fed = FeedInChunks(start, end, chunk, cancel,
                                      [&](int32_t offset, int32_t n) {
          SherpaOnnxOnlineStreamAcceptWaveform(stream, sample_rate,
                                               audio + offset, n);
        });
        if (!fed) {
          destroyStream();
          return Status::Fail(kErrCancelled, "cancelled while reading audio");
        }
      }
      SherpaOnnxOnlineStreamInputFinished(stream);

      if (cancelled()) {
        destroyStream();
        return Status::Fail(kErrCancelled, "cancelled before the model run");
      }

      if (!SherpaOnnxSpeakerEmbeddingExtractorIsReady(extractor, stream)) {
        destroyStream();
        return Status::Fail(kErrCompute, "embedding segment too short");
      }

      const float* emb =
          SherpaOnnxSpeakerEmbeddingExtractorComputeEmbedding(extractor, stream);
      if (emb == nullptr) {
        destroyStream();
        return Status::Fail(kErrCompute, "ComputeEmbedding returned null");
      }

      out_embedding->assign(emb, emb + dim);
      SherpaOnnxSpeakerEmbeddingExtractorDestroyEmbedding(emb);
      destroyStream();

      // A cancel that landed during the model run still wins: the caller asked to
      // stop, so the finished embedding is dropped instead of returned.
      if (cancelled()) {
        out_embedding->clear();
        return Status::Fail(kErrCancelled, "cancelled during the model run");
      }

      if (EmbeddingHasNaN(*out_embedding)) {
        out_embedding->clear();
        return Status::Fail(kErrCompute, "embedding contains NaN");
      }
      return Status::Ok();
                        }();
                      })) {
    if (stream != nullptr) {
      SherpaOnnxDestroyOnlineStream(stream);
    }
    out_embedding->clear();
    const std::string provider_code =
        guardFailure.outOfMemory
            ? std::string()
            : sherpa_onnx::ProviderFailedCode("SPEAKER_EMBEDDING",
                                              impl_->shared->execution_provider);
    if (!provider_code.empty()) {
      return Status::Fail(provider_code.c_str(),
                          sherpa_onnx::ProviderFailedMessage(
                              guardFailure.message, impl_->shared->execution_provider));
    }
    return Status::Fail(guardFailure.outOfMemory ? kErrOutOfMemory : kErrCompute,
                        guardFailure.message);
  }
  return result;
}

}  // namespace sherpaonnx::speaker_embedding
