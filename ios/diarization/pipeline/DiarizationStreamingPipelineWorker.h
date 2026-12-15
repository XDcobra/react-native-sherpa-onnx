#pragma once

#include "../../livePipeline/SoOutputState.h"
#include "../../pipeline/core/SherpaOnnx+StreamingPipeline.h"
#include "PaLiveEntry.h"
#include "init/SoEngineRegistry.h"
#include "sherpa-onnx-streaming-diarization-wrapper.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>

class DiarizationStreamingPipelineWorker : public StreamingPipelineWorker {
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

  ~DiarizationStreamingPipelineWorker() override;

  void start() override;
  void stop() override;
  std::future<void> flush() override;
  std::future<void> reset() override;
  StreamingPipelineStatus getStatus() override;
  void release() override;

private:
  void runLoop();
  void processChunk(const std::vector<float> &chunk);
  void flushInternal();
  void handleSegments(const std::vector<sherpaonnx::StreamingDiarizationSegmentDto> &segments);
  void processCommands();
  void drainRemainingCommands();

  void emit(const std::string &type,
            const std::unordered_map<std::string, double> &numeric = {},
            const std::unordered_map<std::string, std::string> &text = {},
            const std::unordered_map<std::string, bool> &boolean = {});

  struct Cmd {
    enum Type { FLUSH, RESET };
    Type type;
    std::promise<void> done;
  };

  sherpaonnx::SoEngineLease<sherpaonnx::StreamingDiarizationWrapper> wrapper_;
  std::string instanceId_;
  std::shared_ptr<PaLiveEntry> inputEntry_;
  Config config_;
  EventEmitter emitEvent_;

  std::thread workerThread_;
  std::mutex stopMutex_;
  int cursorId_ = -1;
  int appendListenerToken_ = -1;

  std::mutex waitMutex_;
  std::condition_variable cv_;

  std::mutex cmdMutex_;
  std::deque<std::unique_ptr<Cmd>> cmdQueue_;

  std::mutex statusMutex_;
  int64_t chunksProcessed_ = 0;
  int64_t unitsRead_ = 0;
  int64_t unitsWritten_ = 0;
  int64_t segmentCount_ = 0;
  std::string error_;
  std::string errorCode_;
  StreamingPipelineErrorBuffer errorBuffer_;

  /** The output buffer was finalized under the pipeline: it ended normally (reason outputFinalized). */
  std::atomic<bool> outputFinalized_{false};
  /** The segment output, looked at after a refused write (so_output_refusal). */
  SoLiveOutputs outputs_;
};
