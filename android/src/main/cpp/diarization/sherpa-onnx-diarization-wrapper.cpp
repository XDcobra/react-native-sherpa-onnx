#include "sherpa-onnx-diarization-wrapper.h"
#include "../common/SoReleaseNoThrow.h"
#include "ort/ProviderError.h"

#include "../ort/NativeRunGuard.h"

#include "diarization-session.h"

#include <cmath>
#include <new>
#include <string>
#include <utility>

namespace sherpaonnx {

class DiarizationWrapper::Impl {
 public:
  diarization::DiarizationSession session;
};

namespace {

// A run that failed in a model under a provider other than cpu becomes
// DIARIZATION_PROVIDER_FAILED (the app may re-create the engine on cpu).
DiarizationProcessResult MarkProviderFailure(DiarizationProcessResult out,
                                             const std::string& executionProvider) {
  if (out.success) return out;
  const bool modelFailure = out.errorCode == diarization::kErrInference ||
                            out.errorCode == "SPEAKER_EMBEDDING_COMPUTE_FAILED" ||
                            out.errorCode == "SPEAKER_EMBEDDING_PROVIDER_FAILED";
  const std::string code = sherpa_onnx::ProviderFailedCode("DIARIZATION", executionProvider);
  if (modelFailure && !code.empty()) {
    out.errorCode = code;
    out.error = sherpa_onnx::ProviderFailedMessage(out.error, executionProvider);
  }
  return out;
}

DiarizationProcessResult ToProcessResult(
    const diarization::ProcessResult& in) {
  DiarizationProcessResult out;
  out.success = in.status.ok;
  out.error = in.status.message;
  out.errorCode = in.status.code;
  out.numSpeakers = in.num_speakers;
  out.sampleRate = in.sample_rate;
  out.speakersPerFrame = in.speakers_per_frame;
  out.segments.reserve(in.segments.size());
  for (const auto& s : in.segments) {
    DiarizationSegmentDto dto;
    dto.start = s.start;
    dto.end = s.end;
    dto.speaker = s.speaker;
    dto.confidence = s.confidence;
    out.segments.push_back(dto);
  }
  return out;
}

}  // namespace

DiarizationWrapper::DiarizationWrapper() : pImpl(std::make_unique<Impl>()) {}
DiarizationWrapper::~DiarizationWrapper() { sherpaonnx::SoReleaseNoThrow([this] { release(); }); }

void DiarizationWrapper::release() {
  if (pImpl) {
    pImpl->session.Release();
  }
}

bool DiarizationWrapper::isInitialized() const {
  return pImpl && pImpl->session.isInitialized();
}

int32_t DiarizationWrapper::getSampleRate() const {
  return pImpl ? pImpl->session.sampleRate() : 0;
}

DiarizationInitializeResult DiarizationWrapper::initialize(const DiarizationEngineConfig& resolved) {
  DiarizationInitializeResult result;
  if (!pImpl) {
    result.errorCode = diarization::kErrInternal;
    result.error = "wrapper impl missing";
    return result;
  }

  // The config is resolved (ResolveDiarizationInit, or a caller that builds it itself): its
  // invariants are checked, never clamped or detected again.
  std::string invalid;
  if (!DiarizationEngineConfigInvariants(resolved, &invalid)) {
    result.errorCode = diarization::kErrInvalidArgument;
    result.error = invalid;
    result.invalidArgument = true;
    return result;
  }

  diarization::DiarizationInitConfig cfg;
  cfg.segmentation_model = resolved.segmentationModel;
  cfg.embedding_model = resolved.embeddingModel;
  cfg.window_shift_ratio = resolved.windowShiftRatio;
  cfg.num_clusters = resolved.numClusters;
  cfg.threshold = resolved.threshold;
  cfg.compute_confidence = resolved.computeConfidence;
  cfg.min_duration_on = resolved.minDurationOn;
  cfg.min_duration_off = resolved.minDurationOff;
  cfg.min_active_ratio = resolved.minActiveRatio;
  cfg.num_threads = resolved.numThreads;
  cfg.provider = resolved.provider;
  cfg.debug = resolved.debug;

  // Initialize reports its failures as a Status; an exception that escapes
  // (e.g. std::bad_alloc while loading) is reported the same way.
  diarization::Status st;
  try {
    st = pImpl->session.Initialize(cfg);
  } catch (const std::exception& e) {
    st = diarization::Status::Fail(
        IsOutOfMemory(e) ? diarization::kErrOutOfMemory : diarization::kErrModelLoad,
        std::string("diarization initialize failed: ") + e.what());
  }
  result.success = st.ok;
  result.error = st.message;
  result.errorCode = st.code;
  result.outOfMemory = !st.ok && st.code == diarization::kErrOutOfMemory;
  result.invalidArgument = !st.ok && st.code == diarization::kErrInvalidArgument;
  result.providerFailed = !st.ok && (st.code == diarization::kErrProviderFailed ||
                                      st.code == "SPEAKER_EMBEDDING_PROVIDER_FAILED");
  result.providerReport = pImpl->session.providerReport();
  result.providerAttempts = pImpl->session.providerAttempts();
  if (st.ok) {
    result.sampleRate = pImpl->session.sampleRate();
    result.executionProvider = pImpl->session.executionProvider();
  }
  return result;
}

std::string DiarizationWrapper::executionProvider() const {
  return pImpl ? pImpl->session.executionProvider() : std::string("cpu");
}

DiarizationProcessResult DiarizationWrapper::processMonoSamples(
    const float* monoSamples, int32_t numSamples, int32_t sampleRate,
    bool includeOverlap, const DiarizationProgressFn& onProgress,
    const std::function<bool()>& isCancelled) {
  if (!pImpl || !pImpl->session.isInitialized()) {
    DiarizationProcessResult out;
    out.errorCode = diarization::kErrInstanceNotFound;
    out.error = "diarization not initialized";
    return out;
  }

  diarization::ProcessOptions opts;
  opts.include_overlap = includeOverlap;
  opts.is_cancelled = isCancelled;
  // The core reports every window and every embedding (thousands on long
  // audio). Forward a phase change, the last step of a phase and steps of at
  // least one percent; drop the rest.
  std::string lastPhase;
  float lastFraction = -1.f;
  if (onProgress) {
    opts.on_progress = [&onProgress, &lastPhase, &lastFraction](
                           const diarization::DiarizationProgress& p) {
      const bool phaseChanged = p.phase != lastPhase;
      const bool phaseDone = p.total > 0 && p.current >= p.total;
      if (!phaseChanged && !phaseDone && p.fraction - lastFraction < 0.01f) {
        return;
      }
      lastPhase = p.phase;
      lastFraction = p.fraction;
      DiarizationProgressDto dto;
      dto.fraction = p.fraction;
      dto.phase = p.phase;
      dto.current = p.current;
      dto.total = p.total;
      onProgress(dto);
    };
  }

  const std::string provider = pImpl->session.executionProvider();
  try {
    const auto result = pImpl->session.Process(monoSamples, numSamples, sampleRate, opts);
    // A single window has no between-window poll. Honor a stop during it
    // (or during the last embedding or clustering) before publishing success.
    if (result.status.ok && isCancelled && isCancelled()) {
      DiarizationProcessResult cancelled;
      cancelled.errorCode = diarization::kErrCancelled;
      cancelled.error = "diarization cancelled";
      return cancelled;
    }
    return MarkProviderFailure(ToProcessResult(result), provider);
  } catch (const std::exception& e) {
    // Any engine exception (the segmentation / embedding models catch their own
    // Run errors; this is the backstop): reject, never terminate. A std::bad_alloc
    // (or an allocation-failure text) is reported as DIARIZATION_OUT_OF_MEMORY;
    // it does not cover OS low-memory kills or hard native aborts.
    DiarizationProcessResult out;
    out.errorCode =
        IsOutOfMemory(e) ? diarization::kErrOutOfMemory : diarization::kErrInference;
    out.error = std::string("offline diarization failed: ") + e.what();
    return MarkProviderFailure(out, provider);
  } catch (...) {
    DiarizationProcessResult out;
    out.errorCode = diarization::kErrInference;
    out.error = "offline diarization failed: unknown C++ exception";
    return MarkProviderFailure(out, provider);
  }
}

DiarizationProcessResult DiarizationWrapper::processMonoSamples(
    const std::vector<float>& monoSamples, int32_t sampleRate,
    bool includeOverlap, const DiarizationProgressFn& onProgress,
    const std::function<bool()>& isCancelled) {
  return processMonoSamples(monoSamples.empty() ? nullptr : monoSamples.data(),
                            static_cast<int32_t>(monoSamples.size()), sampleRate,
                            includeOverlap, onProgress, isCancelled);
}

DiarizationProcessResult DiarizationWrapper::recluster(int32_t numClusters,
                                                       float threshold,
                                                       bool computeConfidence) {
  if (!pImpl || !pImpl->session.isInitialized()) {
    DiarizationProcessResult out;
    out.errorCode = diarization::kErrInstanceNotFound;
    out.error = "diarization not initialized";
    return out;
  }
  return ToProcessResult(
      pImpl->session.Recluster(numClusters, threshold, computeConfidence));
}

std::vector<DiarizationClusterEmbeddingDto>
DiarizationWrapper::getClusterEmbeddings() const {
  std::vector<DiarizationClusterEmbeddingDto> out;
  if (!pImpl || !pImpl->session.isInitialized()) {
    return out;
  }
  auto centroids = pImpl->session.getClusterEmbeddings();
  out.reserve(centroids.size());
  for (auto& c : centroids) {
    DiarizationClusterEmbeddingDto dto;
    dto.speaker = c.speaker;
    dto.embedding = std::move(c.embedding);
    out.push_back(std::move(dto));
  }
  return out;
}

}  // namespace sherpaonnx
