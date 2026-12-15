#pragma once

#include "../../livePipeline/SoOutputState.h"
#include "../../pipeline/core/SherpaOnnx+StreamingPipeline.h"
#include "PaLiveEntry.h"
#include "sherpa-onnx-vad-engine-wrapper.h"
#include "init/SoEngineRegistry.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <future>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>

class VadPipelineWorker : public StreamingPipelineWorker {
public:
  struct Config {
    int sampleRate = 16000;
    int chunkSize = 512;
    int vadFrameSize = 512;
    std::string sourceAudioBufferId;
    std::string segmentOutBufferId;
    /**
     * The engine, leased from the registry for the whole run: a re-init or destroy of the id stops
     * the pipeline and waits for this lease, which the worker thread ends when its loop ends.
     */
    sherpaonnx::SoEngineLease<sherpaonnx::VadEngineWrapper> engine;
  };

  using EventEmitter = std::function<void(const std::string &, const std::unordered_map<std::string, double> &, const std::unordered_map<std::string, std::string> &, const std::unordered_map<std::string, bool> &)>;

  /** inputCursorId: the input cursor the start opened (StartLease); the worker releases it. */
  VadPipelineWorker(
    const std::string &instanceId,
    std::shared_ptr<PaLiveEntry> inputEntry,
    int inputCursorId,
    Config config,
    EventEmitter emitEvent
  );

  ~VadPipelineWorker() override;

  void start() override;
  void stop() override;
  std::future<void> flush() override;
  std::future<void> reset() override;
  StreamingPipelineStatus getStatus() override;
  void release() override;

  /** A flush control call is in flight (the status reports it). */
  void setFlushing(bool flushing) { flushing_.store(flushing); }
  bool isFlushingNow() const { return flushing_.load(); }
  bool isSpeechDetectedNow() const;
  int queueDepthNow() const;
  int64_t segmentCountNow() const;
  int64_t speechDurationUsNow() const;

private:
  struct PipelineCommand {
    enum Type { Flush, Reset };
    Type type;
    std::promise<void> completion;
  };

  void runLoop();
  void processCommands();
  void drainRemainingCommands();
  void emitCompleted();
  void processChunk(const std::vector<float> &chunk);
  void appendDetectedSegments();
  void flushInternal();
  void emit(
    const std::string &type,
    const std::unordered_map<std::string, double> &numbers = {},
    const std::unordered_map<std::string, std::string> &strings = {},
    const std::unordered_map<std::string, bool> &flags = {}
  );

  std::string instanceId_;
  std::shared_ptr<PaLiveEntry> inputEntry_;
  Config config_;
  EventEmitter emitEvent_;

  std::thread workerThread_;
  std::mutex waitMutex_;
  std::condition_variable cv_;
  std::once_flag stopOnce_;

  std::mutex cmdMutex_;
  std::deque<PipelineCommand> commandQueue_;

  mutable std::mutex statusMutex_;
  int64_t chunksProcessed_ = 0;
  int64_t unitsRead_ = 0;
  int64_t unitsWritten_ = 0;
  int64_t segmentCount_ = 0;
  int64_t speechDurationUs_ = 0;
  std::string error_;
  std::string errorCode_;
  StreamingPipelineErrorBuffer errorBuffer_;

  /** The output buffer was finalized under the pipeline: it ended normally (reason outputFinalized). */
  std::atomic<bool> outputFinalized_{false};
  /** The segment output, looked at after a refused write (so_output_refusal). */
  SoLiveOutputs outputs_;

  std::atomic<int> queueDepth_{0};
  std::atomic<bool> flushing_{false};
  std::atomic<bool> speechDetected_{false};

  int cursorId_ = -1;
  int appendListenerToken_ = -1;
  std::vector<float> pendingVadSamples_;
};
