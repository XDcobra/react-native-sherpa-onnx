#include "VadPipelineWorker.h"

#include "SegmentRegistry.h"

#include <algorithm>
#include <chrono>
#include <stdexcept>

namespace {
std::string MakePipelineId() {
  return std::string("vad_") +
    std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
}
} // namespace

VadPipelineWorker::VadPipelineWorker(
  const std::string &instanceId,
  std::shared_ptr<PaLiveEntry> inputEntry,
  int inputCursorId,
  Config config,
  EventEmitter emitEvent
)
  : SoAudioStreamingWorker({"VAD_OUT_OF_MEMORY", "VAD_INTERNAL_ERROR",
                            "Unknown VAD pipeline error", "VAD_INTERNAL_ERROR"},
                           std::move(inputEntry), std::max(1, config.chunkSize)),
    instanceId_(instanceId),
    config_(std::move(config)),
    emitEvent_(std::move(emitEvent))
{
  outputs_ = SoLiveOutputs(StartCodesId::Vad).add(SoInputKind::Segment, config_.segmentOutBufferId);
  config_.sampleRate = std::max(1, config_.sampleRate);
  pipelineId = MakePipelineId();
  cursorId_ = inputCursorId;
}

void VadPipelineWorker::started() {
  if (!config_.engine) {
    throw std::runtime_error("VAD runtime is not initialized");
  }
  config_.engine->reset();
  emit("pipeline.started");
}

void VadPipelineWorker::failed(const StreamingPipelineStatus &status) {
  std::unordered_map<std::string, std::string> strings{
    {"error", status.error}, {"errorCode", status.errorCode}
  };
  const std::string provider = so_error_provider_name(status.errorCode, status.error);
  if (!provider.empty()) strings["errorProvider"] = provider;
  emit("pipeline.error", {}, strings);
}

void VadPipelineWorker::completed() {
  const auto status = getStatus();
  emit(
    "pipeline.completed",
    {
      {"chunksProcessed", static_cast<double>(status.chunksProcessed)},
      {"unitsRead", static_cast<double>(status.unitsRead)},
      {"unitsWritten", static_cast<double>(status.unitsWritten)},
      {"segmentCount", static_cast<double>(segmentCountNow())},
      {"speechDurationUs", static_cast<double>(speechDurationUsNow())},
    }
  );
}

void VadPipelineWorker::processChunk(const std::vector<float> &chunk) {
  if (chunk.empty()) {
    return;
  }
  // VAD-only rule:
  // VAD model compute is sensitive to undersized chunks from live mic scheduling.
  // We normalize arbitrary buffer reads into fixed VAD frames before runtime input.
  pendingVadSamples_.insert(pendingVadSamples_.end(), chunk.begin(), chunk.end());
  const int frameSize = std::max(1, config_.vadFrameSize);
  while (eventsAllowed() && (int)pendingVadSamples_.size() >= frameSize) {
    config_.engine->acceptWaveform(
      pendingVadSamples_.data(),
      frameSize
    );
    const bool detected = config_.engine->isSpeechDetected();
    const bool prior = speechDetected_.exchange(detected);
    if (prior != detected) {
      emit("vad.stateChanged", {}, {}, {{"isSpeechDetected", detected}});
    }
    appendDetectedSegments();
    pendingVadSamples_.erase(
      pendingVadSamples_.begin(),
      pendingVadSamples_.begin() + frameSize
    );
  }
  int64_t chunks, read, written;
  {
    std::lock_guard<std::mutex> lock(statusMutex_);
    ++status_.chunksProcessed;
    status_.unitsRead += static_cast<int64_t>(chunk.size());
    chunks = status_.chunksProcessed;
    read = status_.unitsRead;
    written = status_.unitsWritten;
  }
  emit(
    "pipeline.progress",
    {
      {"chunksProcessed", static_cast<double>(chunks)},
      {"unitsRead", static_cast<double>(read)},
      {"unitsWritten", static_cast<double>(written)},
      {"queueDepth", static_cast<double>(queueDepth())},
    }
  );
}

void VadPipelineWorker::flushEngine(bool) {
  if (!pendingVadSamples_.empty()) {
    // The detector keeps a partial window. The flush adds it to an open segment; without one
    // the engine wrapper scores it in a zero-padded window (positions clamped to the real input).
    config_.engine->acceptWaveform(
      pendingVadSamples_.data(),
      static_cast<int32_t>(pendingVadSamples_.size())
    );
    pendingVadSamples_.clear();
  }
  config_.engine->flush();
  appendDetectedSegments();
  emit("pipeline.flushed");
}

void VadPipelineWorker::appendDetectedSegments() {
  const auto segments = config_.engine->popSegments();
  for (const auto &segment : segments) {
    if (!eventsAllowed()) return;
    std::string segmentId;
    int segmentIndex = -1;
    std::string error;
    const bool ok = seg_live_append_segment(
      config_.segmentOutBufferId,
      "speech",
      config_.sourceAudioBufferId,
      sherpaonnx::VadPositionToSegmentSample(segment.startSample),
      sherpaonnx::VadPositionToSegmentSample(segment.endSample),
      config_.sampleRate,
      segment.durationUs,
      true,
      1.0,
      "{\"source\":\"vad\",\"engine\":\"vad\",\"decision\":\"model\"}",
      &segmentId,
      &segmentIndex,
      &error
    );
    if (!ok) {
      throw SoOutputWriteError(
        error.empty() ? "Failed to append live VAD segment" : error
      );
    }
    {
      std::lock_guard<std::mutex> lock(statusMutex_);
      status_.unitsWritten++;
      segmentCount_++;
      speechDurationUs_ += segment.durationUs;
    }
  }
}

void VadPipelineWorker::resetEngine() {
  config_.engine->reset();
  speechDetected_.store(false);
  std::lock_guard<std::mutex> lock(statusMutex_);
  status_.chunksProcessed = 0;
  status_.unitsRead = 0;
  status_.unitsWritten = 0;
  segmentCount_ = 0;
  speechDurationUs_ = 0;
  status_.error.clear();
}

bool VadPipelineWorker::isSpeechDetectedNow() const {
  return speechDetected_.load();
}

int VadPipelineWorker::queueDepthNow() const {
  return queueDepth();
}

int64_t VadPipelineWorker::segmentCountNow() const {
  std::lock_guard<std::mutex> lock(statusMutex_);
  return segmentCount_;
}

int64_t VadPipelineWorker::speechDurationUsNow() const {
  std::lock_guard<std::mutex> lock(statusMutex_);
  return speechDurationUs_;
}

void VadPipelineWorker::emit(
  const std::string &type,
  const std::unordered_map<std::string, double> &numbers,
  const std::unordered_map<std::string, std::string> &strings,
  const std::unordered_map<std::string, bool> &flags
) {
  if (!eventsAllowed() || !emitEvent_) {
    return;
  }
  emitEvent_(type, numbers, strings, flags);
}
