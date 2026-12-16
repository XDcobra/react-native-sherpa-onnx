#pragma once

#include "../../livePipeline/SoStreamingWorker.h"
#include "init/SoEngineRegistry.h"
#include "sherpa-onnx-streaming-diarization-wrapper.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>

class DiarizationStreamingPipelineWorker : public SoAudioStreamingWorker {
public:
  struct Config {
    int sampleRate = 16000;
    int chunkSize = 4096;
    std::string sourceAudioBufferId;
    std::string segmentOutBufferId;
  };

  using EventEmitter = std::function<void(
      const std::string &,
      const std::unordered_map<std::string, double> &,
      const std::unordered_map<std::string, std::string> &,
      const std::unordered_map<std::string, bool> &)>;

  /**
   * `wrapper`: the engine, leased for the whole run of the pipeline (a re-init or destroy of the id
   * stops the pipeline through the registry's quiesce step and waits for the lease to end).
   * inputCursorId: the input cursor the start opened (StartLease); the worker releases it.
   */
  DiarizationStreamingPipelineWorker(
      sherpaonnx::SoEngineLease<sherpaonnx::StreamingDiarizationWrapper> wrapper,
      const std::string &instanceId,
      std::shared_ptr<PaLiveEntry> inputEntry,
      int inputCursorId,
      Config config,
      EventEmitter emitEvent);

private:
  void started() override;
  void processChunk(const std::vector<float> &chunk) override;
  void flushEngine(bool) override;
  void resetEngine() override { wrapper_->reset(); }
  void completed() override;
  void failed(const StreamingPipelineStatus &status) override;
  void releaseEngine() override;
  void handleSegments(const std::vector<sherpaonnx::StreamingDiarizationSegmentDto> &segments);

  void emit(const std::string &type,
            const std::unordered_map<std::string, double> &numeric = {},
            const std::unordered_map<std::string, std::string> &text = {},
            const std::unordered_map<std::string, bool> &boolean = {});

  sherpaonnx::SoEngineLease<sherpaonnx::StreamingDiarizationWrapper> wrapper_;
  std::string instanceId_;
  Config config_;
  EventEmitter emitEvent_;
};
