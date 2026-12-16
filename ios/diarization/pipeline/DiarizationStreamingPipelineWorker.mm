#include "DiarizationStreamingPipelineWorker.h"
#include "ort/ProviderError.h"
#include "SegmentRegistry.h"

#include <chrono>
#include <cmath>

DiarizationStreamingPipelineWorker::DiarizationStreamingPipelineWorker(
    sherpaonnx::SoEngineLease<sherpaonnx::StreamingDiarizationWrapper> wrapper,
    const std::string &instanceId,
    std::shared_ptr<PaLiveEntry> inputEntry,
    int inputCursorId,
    Config config,
    EventEmitter emitEvent)
    : SoAudioStreamingWorker({"DIARIZATION_OUT_OF_MEMORY", "DIARIZATION_FAILED",
                              "Unknown diarization pipeline error", "DIARIZATION_FAILED"},
                             std::move(inputEntry), config.chunkSize),
      wrapper_(std::move(wrapper)),
      instanceId_(instanceId),
      config_(std::move(config)),
      emitEvent_(std::move(emitEvent)) {
  outputs_ = SoLiveOutputs(StartCodesId::Diarization)
                 .add(SoInputKind::Segment, config_.segmentOutBufferId);
  cursorId_ = inputCursorId;
}

void DiarizationStreamingPipelineWorker::started() {
  wrapper_->reset();
  emit("pipeline.started");
}

void DiarizationStreamingPipelineWorker::releaseEngine() {
  wrapper_.reset();
}

void DiarizationStreamingPipelineWorker::emit(
    const std::string &type,
    const std::unordered_map<std::string, double> &numeric,
    const std::unordered_map<std::string, std::string> &text,
    const std::unordered_map<std::string, bool> &boolean) {
  if (eventsAllowed() && emitEvent_) {
    emitEvent_(type, numeric, text, boolean);
  }
}

void DiarizationStreamingPipelineWorker::completed() {
  const auto status = getStatus();
  emit(
    "pipeline.completed",
    {
      {"chunksProcessed", static_cast<double>(status.chunksProcessed)},
      {"unitsRead", static_cast<double>(status.unitsRead)},
      {"unitsWritten", static_cast<double>(status.unitsWritten)},
      {"segmentCount", static_cast<double>(status.unitsWritten)},
    }
  );
}

void DiarizationStreamingPipelineWorker::failed(const StreamingPipelineStatus &status) {
  emit("pipeline.error", {}, {{"error", status.error}, {"errorCode", status.errorCode}});
}

void DiarizationStreamingPipelineWorker::processChunk(const std::vector<float> &chunk) {
  if (chunk.empty()) {
    return;
  }

  count(1, chunk.size(), 0);

  auto res = wrapper_->feed(chunk.data(), chunk.size());
  if (!res.success) {
    throw std::runtime_error(sherpa_onnx::RunErrorText(
        res.errorCode, res.error.empty() ? "Streaming diarization feed failed" : res.error));
  }

  handleSegments(res.segments);
}

void DiarizationStreamingPipelineWorker::flushEngine(bool) {
  auto res = wrapper_->flush();
  if (!res.success) {
    throw std::runtime_error(sherpa_onnx::RunErrorText(
        res.errorCode, res.error.empty() ? "Streaming diarization flush failed" : res.error));
  }

  handleSegments(res.segments);
}

void DiarizationStreamingPipelineWorker::handleSegments(
    const std::vector<sherpaonnx::StreamingDiarizationSegmentDto> &segments) {
  if (segments.empty()) return;

  const int sampleRate = config_.sampleRate > 0 ? config_.sampleRate : 16000;

  for (const auto &seg : segments) {
    if (!eventsAllowed()) return;
    int startSample = static_cast<int>(std::round(seg.start * sampleRate));
    int endSample = static_cast<int>(std::round(seg.end * sampleRate));
    const int64_t durationUs =
        seg_frames_to_us(static_cast<int64_t>(endSample) - startSample, sampleRate);

    std::string payloadJson =
        "{\"source\":\"diarization\",\"speaker\":" + std::to_string(seg.speaker) + "}";

    std::string err;
    bool ok = seg_live_append_segment(
        config_.segmentOutBufferId,
        "diarization",
        config_.sourceAudioBufferId,
        startSample,
        endSample,
        sampleRate,
        durationUs,
        false,
        0.0,
        payloadJson,
        nullptr,
        nullptr,
        &err);

    if (ok) {
      count(0, 0, 1);
    } else {
      // Refused: finalized (ends normally), released (fails) or another failure (fails), as
      // every other output and Android.
      throw SoOutputWriteError(err.empty() ? "Failed to append diarization segment" : err);
    }
  }
}
