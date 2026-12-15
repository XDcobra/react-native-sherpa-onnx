#include "sherpa-onnx-vad-engine-wrapper.h"
#include "../common/SoReleaseNoThrow.h"

#include "init/SoRequiredPaths.h"
#include "sherpa-onnx-model-detect.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "../ort/NativeRunGuard.h"
#include "../ort/OomInjection.h"
#include "../ort/ProviderError.h"
#include "../ort/ProviderLadder.h"

#include <vector>
#include "sherpa-onnx/c-api/c-api.h"

#ifdef __ANDROID__
#include <android/log.h>
#define VAD_LOGI(...) \
  __android_log_print(ANDROID_LOG_INFO, "SherpaOnnx:vad", __VA_ARGS__)
#define VAD_LOGE(...) \
  __android_log_print(ANDROID_LOG_ERROR, "SherpaOnnx:vad", __VA_ARGS__)
#elif defined(__APPLE__)
#define VAD_LOGI(...)                                          \
  do {                                                         \
    std::fprintf(stderr, "[SherpaOnnx:vad] ");                 \
    std::fprintf(stderr, __VA_ARGS__);                         \
    std::fprintf(stderr, "\n");                                \
  } while (0)
#define VAD_LOGE(...) VAD_LOGI(__VA_ARGS__)
#else
#define VAD_LOGI(...) ((void)0)
#define VAD_LOGE(...) ((void)0)
#endif

namespace sherpaonnx {
namespace {

int64_t SamplesToUs(int64_t samples, int32_t sampleRate) {
  if (samples <= 0 || sampleRate <= 0) return 0;
  return (static_cast<int64_t>(samples) * 1000000LL + sampleRate / 2) / sampleRate;
}

}  // namespace

bool VadEngineConfigInvariants(const VadEngineConfig& config, std::string* error) {
  const char* broken = nullptr;
  if (config.modelPath.empty()) {
    *error = FormatMissingRequiredKeys("VAD", "the engine config", {"model"});
    return false;
  }
  if (ParseVadModelType(config.modelType) == VadModelKind::kUnknown) {
    *error = "VAD engine config: modelType must be " + VadModelKindChoices();
    return false;
  }
  if (config.sampleRate < 1) broken = "sampleRate >= 1";
  else if (config.windowSize < 1) broken = "windowSize >= 1";
  else if (config.numThreads < 1) broken = "numThreads >= 1";
  else if (!std::isfinite(config.scoreThreshold) || config.scoreThreshold < 0.f) broken = "scoreThreshold finite and >= 0";
  else if (config.minSpeechDurationMs < 0 || config.minSilenceDurationMs < 0 || config.maxSpeechDurationMs < 0)
    broken = "durations >= 0";
  else if (!(config.bufferSizeSeconds > 0.f)) broken = "bufferSizeSeconds > 0";
  else if (config.provider.empty()) broken = "a provider";
  if (broken != nullptr) {
    *error = std::string("VAD engine config breaks an invariant (") + broken + ")";
    return false;
  }
  return true;
}

class VadEngineWrapper::Impl {
 public:
  ~Impl() { sherpaonnx::SoReleaseNoThrow([this] { release(); }); }

  VadEngineInitializeResult initialize(const VadEngineConfig& config) {
    release();
    VadEngineInitializeResult out;
    // The config is resolved (ResolveVadInit, or a caller that builds it itself): its invariants
    // are checked, never clamped, so a wrong value is named instead of silently changed.
    std::string invalid;
    if (!VadEngineConfigInvariants(config, &invalid)) {
      out.error = invalid;
      VAD_LOGE("init fail: %s", out.error.c_str());
      return out;
    }
    // One parse of the model type at the entry (the model kind table rule); the canonical string
    // is used from here on.
    const VadModelKind kind = ParseVadModelType(config.modelType);

    modelType_ = VadModelKindToString(kind);
    modelPath_ = config.modelPath;
    provider_ = config.provider;
    requestedProvider_ = provider_;
    sampleRate_ = config.sampleRate;
    windowSize_ = config.windowSize;

    SherpaOnnxVadModelConfig modelConfig;
    std::memset(&modelConfig, 0, sizeof(modelConfig));
    modelConfig.sample_rate = sampleRate_;
    modelConfig.num_threads = config.numThreads;
    modelConfig.debug = config.debug ? 1 : 0;

    const float threshold = config.scoreThreshold;
    const float minSilence = static_cast<float>(config.minSilenceDurationMs) / 1000.0f;
    const float minSpeech = static_cast<float>(config.minSpeechDurationMs) / 1000.0f;
    const float maxSpeech = static_cast<float>(config.maxSpeechDurationMs) / 1000.0f;

    if (kind == VadModelKind::kTenVad) {
      modelConfig.ten_vad.model = modelPath_.c_str();
      modelConfig.ten_vad.threshold = threshold;
      modelConfig.ten_vad.min_silence_duration = minSilence;
      modelConfig.ten_vad.min_speech_duration = minSpeech;
      modelConfig.ten_vad.window_size = windowSize_;
      modelConfig.ten_vad.max_speech_duration = maxSpeech;
    } else {
      modelConfig.silero_vad.model = modelPath_.c_str();
      modelConfig.silero_vad.threshold = threshold;
      modelConfig.silero_vad.min_silence_duration = minSilence;
      modelConfig.silero_vad.min_speech_duration = minSpeech;
      modelConfig.silero_vad.window_size = windowSize_;
      modelConfig.silero_vad.max_speech_duration = maxSpeech;
    }

    const float bufferSec = config.bufferSizeSeconds;
    auto ladder = sherpa_onnx::RunProviderLadder(
        requestedProvider_, "vad",
        [&](const sherpa_onnx::ProviderStep& step, std::string* error) {
          modelConfig.provider = step.engine_provider.c_str();
          if (!GuardNativeRunRethrowOom("SherpaOnnxCreateVoiceActivityDetector", error, [&] {
                SHERPAONNX_INJECT_OOM("vad", kInit);
                handle_ = SherpaOnnxCreateVoiceActivityDetector(&modelConfig, bufferSec);
              })) {
            handle_ = nullptr;
            return false;
          }
          if (handle_ == nullptr) {
            *error = sherpaonnx::NativeCreateNullMessage("SherpaOnnxCreateVoiceActivityDetector");
            return false;
          }
          return true;
        },
            sherpa_onnx::EngineKind::kSherpa);
    out.providerReport = ladder.ReportJson();
    if (!ladder.ok) {
      out.error = ladder.error;
      out.outOfMemory = ladder.out_of_memory;
      out.providerFailed = ladder.provider_failed;
      VAD_LOGE("init fail: %s", out.error.c_str());
      return out;
    }
    out.providerAttempts = std::move(ladder.attempts);
    executionProvider_ = ladder.execution_provider;
    out.executionProvider = executionProvider_;

    out.success = true;
    VAD_LOGI("init ok type=%s window=%d model=%s", modelType_.c_str(),
             windowSize_, modelPath_.c_str());
    return out;
  }

  void acceptWaveform(const float* samples, int32_t n) {
    if (handle_ == nullptr || samples == nullptr || n <= 0) return;
    // Under a provider other than cpu a failure is VAD_PROVIDER_FAILED.
    sherpa_onnx::RunEngine("VAD", executionProvider_, [&] {
      SHERPAONNX_INJECT_OOM("vad", kRun);
      SherpaOnnxVoiceActivityDetectorAcceptWaveform(handle_, samples, n);
    });
    fedSamples_ += n;
    realSinceFlush_ += n;
  }

  void flush() {
    if (handle_ == nullptr) return;
    // The detector scores a window only once it holds window_size (+ a model specific overlap)
    // samples, so the last samples of the input are still unscored. Its Flush adds them to an
    // open segment but returns early without one: speech starting in them would be dropped.
    // Then one window of zeros completes them (the overlap is internal to the model, so a whole
    // window is fed; it scores once). The padding is mapped out of the segment positions again.
    if (VadFlushNeedsPadWindow(isSpeechDetected(), realSinceFlush_)) {
      const std::vector<float> zeros(static_cast<size_t>(windowSize_), 0.0f);
      // Recorded before the call: a window the engine took in before it threw must still be
      // mapped out of the segment positions.
      pads_.push_back({fedSamples_, static_cast<int64_t>(zeros.size())});
      fedSamples_ += static_cast<int64_t>(zeros.size());
      sherpa_onnx::RunEngine("VAD", executionProvider_, [&] {
        SHERPAONNX_INJECT_OOM("vad", kRun);
        SherpaOnnxVoiceActivityDetectorAcceptWaveform(handle_, zeros.data(),
                                                      static_cast<int32_t>(zeros.size()));
      });
    }
    realSinceFlush_ = 0;
    sherpa_onnx::RunEngine("VAD", executionProvider_, [&] {
      SHERPAONNX_INJECT_OOM("vad", kRun);
      SherpaOnnxVoiceActivityDetectorFlush(handle_);
    });
  }

  // Detector position -> real stream position: padding windows are removed, a position inside
  // one clamps to the real input end at that point.
  int64_t MapPosition(int64_t x) const {
    int64_t removed = 0;
    for (const auto& p : pads_) {
      if (x >= p.detectorStart + p.length) {
        removed += p.length;
      } else if (x >= p.detectorStart) {
        return p.detectorStart - removed;
      } else {
        break;
      }
    }
    return x - removed;
  }

  void reset() {
    if (handle_ == nullptr) return;
    fedSamples_ = 0;
    realSinceFlush_ = 0;
    pads_.clear();
    SherpaOnnxVoiceActivityDetectorReset(handle_);
    SherpaOnnxVoiceActivityDetectorClear(handle_);
  }

  bool isSpeechDetected() const {
    if (handle_ == nullptr) return false;
    return SherpaOnnxVoiceActivityDetectorDetected(handle_) == 1;
  }

  std::vector<VadEngineSegment> popSegments() {
    std::vector<VadEngineSegment> out;
    if (handle_ == nullptr) return out;
    while (SherpaOnnxVoiceActivityDetectorEmpty(handle_) == 0) {
      const SherpaOnnxSpeechSegment* segment =
          SherpaOnnxVoiceActivityDetectorFront(handle_);
      if (segment != nullptr) {
        VadEngineSegment item;
        item.startSample = MapPosition(segment->start);
        item.endSample = MapPosition(static_cast<int64_t>(segment->start) + segment->n);
        item.durationUs = SamplesToUs(item.endSample - item.startSample, sampleRate_);
        // A segment that lies entirely in the padding is not real audio.
        if (item.endSample > item.startSample) out.push_back(item);
        SherpaOnnxDestroySpeechSegment(segment);
      }
      SherpaOnnxVoiceActivityDetectorPop(handle_);
    }
    return out;
  }

  int32_t sampleRate() const { return sampleRate_; }
  int32_t windowSize() const { return windowSize_; }
  bool isInitialized() const { return handle_ != nullptr; }

  void release() {
    if (handle_ != nullptr) {
      SherpaOnnxDestroyVoiceActivityDetector(handle_);
      handle_ = nullptr;
      VAD_LOGI("released");
    }
  }

 private:
  const SherpaOnnxVoiceActivityDetector* handle_ = nullptr;
  std::string modelType_;
  std::string modelPath_;
  std::string provider_;
  int32_t sampleRate_ = 16000;
  int32_t windowSize_ = 512;
  struct Pad {
    int64_t detectorStart;
    int64_t length;
  };
  int64_t fedSamples_ = 0;  // detector position (real input plus padding) since the last reset
  int64_t realSinceFlush_ = 0;  // input fed since the last flush or reset
  std::vector<Pad> pads_;

 public:
  std::string requestedProvider_;
  std::string executionProvider_ = "cpu";
};

VadEngineWrapper::VadEngineWrapper() : pImpl(std::make_unique<Impl>()) {}
VadEngineWrapper::~VadEngineWrapper() = default;

VadEngineInitializeResult VadEngineWrapper::initialize(
    const VadEngineConfig& config) {
  return pImpl->initialize(config);
}

void VadEngineWrapper::acceptWaveform(const float* samples, int32_t n) {
  pImpl->acceptWaveform(samples, n);
}

void VadEngineWrapper::flush() { pImpl->flush(); }

void VadEngineWrapper::reset() { pImpl->reset(); }

bool VadEngineWrapper::isSpeechDetected() const {
  return pImpl->isSpeechDetected();
}

std::vector<VadEngineSegment> VadEngineWrapper::popSegments() {
  return pImpl->popSegments();
}

int32_t VadEngineWrapper::sampleRate() const { return pImpl->sampleRate(); }

int32_t VadEngineWrapper::windowSize() const { return pImpl->windowSize(); }

const std::string& VadEngineWrapper::executionProvider() const {
  return pImpl->executionProvider_;
}

bool VadEngineWrapper::isInitialized() const {
  return pImpl->isInitialized();
}

void VadEngineWrapper::release() { pImpl->release(); }

}  // namespace sherpaonnx
