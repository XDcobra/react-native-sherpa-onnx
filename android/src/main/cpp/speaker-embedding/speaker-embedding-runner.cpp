#include "speaker-embedding-runner.h"
#include "../common/ModelFileResolve.h"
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
#include <future>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

#if defined(__ANDROID__)
#include <android/log.h>
#define SE_RUNNER_LOGI(...) \
  __android_log_print(ANDROID_LOG_INFO, "SherpaOnnx:SpeakerEmbedding", __VA_ARGS__)
#else
#define SE_RUNNER_LOGI(...) ((void)0)
#endif

namespace sherpaonnx::speaker_embedding {
#ifdef SHERPAONNX_EMBEDDING_WAIT_HOST_TEST
void OnPendingExtractorWait();
#endif
namespace {

struct SharedExtractor {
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

using ExtractorPtr = std::shared_ptr<SharedExtractor>;
struct RegistryEntry {
  std::weak_ptr<SharedExtractor> cached;
  std::shared_future<ExtractorPtr> loading;
};
std::mutex g_registry_mutex;
std::unordered_map<RegistryKey, RegistryEntry, RegistryKeyHash> g_registry;

ExtractorPtr CreateExtractor(const RegistryKey& key) {
  SherpaOnnxSpeakerEmbeddingExtractorConfig config;
  std::memset(&config, 0, sizeof(config));
  config.model = key.model_path.c_str();
  config.num_threads = key.num_threads;
  config.debug = key.debug ? 1 : 0;

  auto created = std::make_shared<SharedExtractor>();
  auto& extractor = created->extractor;
  created->provider_result = sherpa_onnx::RunProviderLadder(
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
  if (created->provider_result.ok) {
    created->dim = SherpaOnnxSpeakerEmbeddingExtractorDim(extractor);
    created->execution_provider = created->provider_result.execution_provider;
  }
  return created;
}

// Only the creator owns the promise. Waiters keep their own future so the
// registry can revert to a weak cache as soon as creation finishes.
ExtractorPtr AcquireExtractor(const RegistryKey& key, bool* cache_hit) {
  std::shared_future<ExtractorPtr> pending;
  std::optional<std::promise<ExtractorPtr>> creator;
  {
    std::lock_guard<std::mutex> lock(g_registry_mutex);
    auto& entry = g_registry[key];
    if (auto shared = entry.cached.lock()) return shared;
    if (entry.loading.valid()) {
      pending = entry.loading;
    } else {
      creator.emplace();
      entry.loading = creator->get_future().share();
    }
  }
  if (!creator) {
#ifdef SHERPAONNX_EMBEDDING_WAIT_HOST_TEST
    if (pending.wait_for(std::chrono::seconds(0)) == std::future_status::timeout) {
      OnPendingExtractorWait();
    }
#endif
    return pending.get();
  }

  *cache_hit = false;
  ExtractorPtr created;
  try {
    created = CreateExtractor(key);
  } catch (...) {
    {
      std::lock_guard<std::mutex> lock(g_registry_mutex);
      g_registry.erase(key);
    }
    creator->set_exception(std::current_exception());
    throw;
  }

  {
    std::lock_guard<std::mutex> lock(g_registry_mutex);
    if (created->provider_result.ok && created->dim > 0) {
      auto& entry = g_registry.at(key);
      entry.cached = created;
      entry.loading = {};
    } else {
      // Share this failure with existing waiters, but let a later call retry.
      g_registry.erase(key);
    }
  }
  creator->set_value(created);
  return created;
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
  resolved_options.model_path = ResolveModelFileInDir(options.model_path);

  const RegistryKey key = MakeRegistryKey(resolved_options);

  bool cache_hit = true;
  auto shared = AcquireExtractor(key, &cache_hit);
  impl_->provider_result = shared->provider_result;
  const auto& ladder = impl_->provider_result;
  if (!ladder.ok) {
    return Status::Fail(ladder.out_of_memory ? kErrOutOfMemory : kErrInit, ladder.error);
  }
  if (shared->dim <= 0) {
    return Status::Fail(kErrInit, "embedding dim is invalid");
  }

  impl_->shared = std::move(shared);
  SE_RUNNER_LOGI(
      "Acquire %s model=%s provider=%s threads=%d debug=%d dim=%d",
      cache_hit ? "cache-hit" : "cache-miss create",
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
