#include "sherpa-onnx-streaming-diarization-wrapper.h"
#include "../common/SoReleaseNoThrow.h"
#include "ort/ProviderError.h"
#include "sherpa-onnx-diarization-offline-init.h"
#include "streaming-diarizer-factory.h"

#include <algorithm>
#include <cmath>

namespace sherpaonnx {

StreamingDiarizationWrapper::StreamingDiarizationWrapper() = default;
StreamingDiarizationWrapper::~StreamingDiarizationWrapper() { sherpaonnx::SoReleaseNoThrow([this] { release(); }); }

std::string StreamingDiarizationWrapper::executionProvider() const {
  return diarizer_ ? diarizer_->ExecutionProvider() : std::string("cpu");
}

bool StreamingDiarizationWrapper::isInitialized() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return diarizer_ != nullptr && diarizer_->IsInitialized();
}

int32_t StreamingDiarizationWrapper::getSampleRate() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return diarizer_ ? diarizer_->GetInfo().sample_rate : 16000;
}

int32_t StreamingDiarizationWrapper::getFeedSamples() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return diarizer_ ? diarizer_->GetInfo().FeedSamples() : 160000;
}

int32_t StreamingDiarizationWrapper::getStrideSamples() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return diarizer_ ? diarizer_->GetInfo().StrideSamples() : 158720;
}

float StreamingDiarizationWrapper::getLatency() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return diarizer_ ? diarizer_->GetInfo().LatencySeconds() : 10.0f;
}

void StreamingDiarizationWrapper::release() {
  std::lock_guard<std::mutex> lock(mutex_);
  if (diarizer_) {
    diarizer_->Release();
    diarizer_.reset();
  }
  audio_buffer_.clear();
  elapsed_samples_ = 0;
}

void StreamingDiarizationWrapper::reset() {
  std::lock_guard<std::mutex> lock(mutex_);
  if (diarizer_) {
    diarizer_->Reset();
  }
  audio_buffer_.clear();
  elapsed_samples_ = 0;
}

bool StreamingDiarizationEngineConfigInvariants(const StreamingDiarizationEngineConfig& config,
                                                std::string* error) {
  const char* broken = nullptr;
  if (config.modelPath.empty()) broken = "a model path";
  else if (!(config.onset >= 0.f && config.onset <= 1.f)) broken = "onset in [0, 1]";
  else if (!(config.offset >= 0.f && config.offset <= 1.f)) broken = "offset in [0, 1]";
  else if (config.padOnsetUs < 0) broken = "padOnsetUs >= 0";
  else if (config.padOffsetUs < 0) broken = "padOffsetUs >= 0";
  else if (!(config.minDurationOn >= 0.f)) broken = "minDurationOn >= 0";
  else if (!(config.minDurationOff >= 0.f)) broken = "minDurationOff >= 0";
  else if (config.medianWindow < 1) broken = "medianWindow >= 1";
  else if (config.numThreads < 1) broken = "numThreads >= 1";
  else if (config.provider.empty()) broken = "a provider";
  if (broken != nullptr) {
    *error = std::string("Streaming diarization engine config breaks an invariant (") + broken + ")";
    return false;
  }
  return true;
}

StreamingDiarizationInitResult StreamingDiarizationWrapper::initialize(
    const StreamingDiarizationEngineConfig& resolved) {
  std::lock_guard<std::mutex> lock(mutex_);

  StreamingDiarizationInitResult result;
  // The config is resolved (ResolveStreamingDiarizationInit, or a caller that builds it itself):
  // its invariants are checked, never clamped or detected again.
  std::string invalid;
  if (!StreamingDiarizationEngineConfigInvariants(resolved, &invalid)) {
    result.success = false;
    result.error = invalid;
    result.errorCode = sherpaonnx::diarization::kErrInvalidArgument;
    result.invalidArgument = true;
    return result;
  }
  if (diarizer_) {
    diarizer_->Release();
    diarizer_.reset();
  }
  audio_buffer_.clear();
  elapsed_samples_ = 0;

  sherpaonnx::diarization::StreamingDiarizerConfig config;
  config.model_path = resolved.modelPath;
  config.metadata_path = resolved.metadataPath;
  config.num_threads = resolved.numThreads;
  config.provider = resolved.provider;
  config.debug = resolved.debug;
  config.onset = resolved.onset;
  config.offset = resolved.offset;
  // The padding crosses in microseconds; the post-processor takes seconds.
  config.pad_onset = static_cast<float>(resolved.padOnsetUs / 1e6);
  config.pad_offset = static_cast<float>(resolved.padOffsetUs / 1e6);
  config.min_duration_on = resolved.minDurationOn;
  config.min_duration_off = resolved.minDurationOff;
  config.median_window = resolved.medianWindow;
  config.chunk_len = resolved.chunkLen;
  config.right_context = resolved.rightContext;
  config.fifo_len = resolved.fifoLen;
  config.latency_preset = resolved.latencyPreset;

  auto model = sherpaonnx::diarization::CreateStreamingDiarizer("sortformer");
  auto st = model->Initialize(config);
  result.providerReport = model->ProviderReport();
  result.providerAttempts = model->ProviderAttempts();
  if (!st.ok) {
    result.success = false;
    result.error = st.message;
    result.errorCode = st.code;
    result.invalidArgument = st.code == sherpaonnx::diarization::kErrInvalidArgument;
    result.outOfMemory = st.code == sherpaonnx::diarization::kErrOutOfMemory;
    result.providerFailed = st.code == sherpaonnx::diarization::kErrProviderFailed;
    return result;
  }

  const auto& info = model->GetInfo();
  result.success = true;
  result.executionProvider = model->ExecutionProvider();
  result.sampleRate = info.sample_rate;
  result.maxSpeakers = info.max_speakers;
  result.feedSamples = info.FeedSamples();
  result.strideSamples = info.StrideSamples();
  result.latencySeconds = info.LatencySeconds();

  audio_buffer_.clear();
  audio_buffer_.reserve(
      static_cast<size_t>(result.feedSamples + result.strideSamples + 16384));

  diarizer_ = std::move(model);
  return result;
}

StreamingDiarizationFeedResult StreamingDiarizationWrapper::feed(
    const float* samples, size_t count) {
  std::lock_guard<std::mutex> lock(mutex_);

  StreamingDiarizationFeedResult result;
  if (!diarizer_ || !diarizer_->IsInitialized()) {
    result.success = false;
    result.error = "Streaming diarizer is not initialized";
    result.errorCode = kDiarizationCodes.instanceNotFound;
    return result;
  }

  if (samples != nullptr && count > 0) {
    audio_buffer_.insert(audio_buffer_.end(), samples, samples + count);
  }

  const size_t feed_samples =
      static_cast<size_t>(diarizer_->GetInfo().FeedSamples());
  const size_t stride_samples =
      static_cast<size_t>(diarizer_->GetInfo().StrideSamples());

  std::vector<sherpaonnx::diarization::DiarizationSegment> raw_segs;

  // Process sliding windows while enough samples are buffered
  while (audio_buffer_.size() >= feed_samples) {
    auto st = diarizer_->ProcessWindow(audio_buffer_.data(), feed_samples,
                                       elapsed_samples_, raw_segs);
    if (!st.ok) {
      result.success = false;
      result.error = st.message;
      const bool outOfMemory = st.code == sherpaonnx::diarization::kErrOutOfMemory;
      result.errorCode = outOfMemory ? "DIARIZATION_OUT_OF_MEMORY"
                                     : "DIARIZATION_INFERENCE_FAILED";
      if (!outOfMemory) {
        // Under a provider other than cpu: DIARIZATION_PROVIDER_FAILED; out of
        // memory keeps its code on every provider.
        const std::string provider = diarizer_->ExecutionProvider();
        const std::string code = sherpa_onnx::ProviderFailedCode("DIARIZATION", provider);
        if (!code.empty()) {
          result.errorCode = code;
          result.error = sherpa_onnx::ProviderFailedMessage(result.error, provider);
        }
      }
      return result;
    }

    // Slide buffer forward by stride
    audio_buffer_.erase(audio_buffer_.begin(),
                        audio_buffer_.begin() + static_cast<std::ptrdiff_t>(stride_samples));
    elapsed_samples_ += static_cast<int64_t>(stride_samples);
  }

  result.success = true;
  result.segments.reserve(raw_segs.size());
  for (const auto& s : raw_segs) {
    StreamingDiarizationSegmentDto dto;
    dto.start = s.start;
    dto.end = s.end;
    dto.speaker = s.speaker;
    result.segments.push_back(dto);
  }

  return result;
}

StreamingDiarizationFeedResult StreamingDiarizationWrapper::flush() {
  std::lock_guard<std::mutex> lock(mutex_);

  StreamingDiarizationFeedResult result;
  if (!diarizer_ || !diarizer_->IsInitialized()) {
    result.success = false;
    result.error = "Streaming diarizer is not initialized";
    result.errorCode = kDiarizationCodes.instanceNotFound;
    return result;
  }

  std::vector<sherpaonnx::diarization::DiarizationSegment> raw_segs;

  if (!audio_buffer_.empty()) {
    auto st = diarizer_->Flush(audio_buffer_.data(), audio_buffer_.size(),
                               elapsed_samples_, raw_segs);
    if (!st.ok) {
      result.success = false;
      result.error = st.message;
      const bool outOfMemory = st.code == sherpaonnx::diarization::kErrOutOfMemory;
      result.errorCode = outOfMemory ? "DIARIZATION_OUT_OF_MEMORY"
                                     : "DIARIZATION_INFERENCE_FAILED";
      if (!outOfMemory) {
        // Under a provider other than cpu: DIARIZATION_PROVIDER_FAILED; out of
        // memory keeps its code on every provider.
        const std::string provider = diarizer_->ExecutionProvider();
        const std::string code = sherpa_onnx::ProviderFailedCode("DIARIZATION", provider);
        if (!code.empty()) {
          result.errorCode = code;
          result.error = sherpa_onnx::ProviderFailedMessage(result.error, provider);
        }
      }
      return result;
    }
    elapsed_samples_ += static_cast<int64_t>(audio_buffer_.size());
    audio_buffer_.clear();
  }

  result.success = true;
  result.segments.reserve(raw_segs.size());
  for (const auto& s : raw_segs) {
    StreamingDiarizationSegmentDto dto;
    dto.start = s.start;
    dto.end = s.end;
    dto.speaker = s.speaker;
    result.segments.push_back(dto);
  }

  return result;
}

} // namespace sherpaonnx
