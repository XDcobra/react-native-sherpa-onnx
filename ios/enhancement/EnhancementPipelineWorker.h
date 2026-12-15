#pragma once

#include <atomic>
#include "../livePipeline/SoOutputState.h"
#include "../pipeline/core/SherpaOnnx+StreamingPipeline.h"
#include "PaLiveEntry.h"
#include "init/SoEngineRegistry.h"
#include "sherpa-onnx-enhancement-wrapper.h"
#include <condition_variable>
#include <deque>
#include <thread>

/**
 * EnhancementPipelineWorker — iOS C++ streaming pipeline worker for online speech enhancement.
 *
 * Mirrors Android's EnhancementPipelineWorker.kt:
 * - Dedicated thread with condition variable wakeup (zero-latency via PaLiveEntry::addAppendListener)
 * - Command queue for blocking flush / reset (std::promise<void>)
 * - Auto-flush + auto-stop when input buffer finalizes
 */
class EnhancementPipelineWorker : public StreamingPipelineWorker {
public:
  /** inputCursorId: the input cursor the start opened (StartLease); the worker releases it. */
  EnhancementPipelineWorker(
    /** The engine, leased from the registry for the whole run: a re-init or destroy of the id stops the pipeline and waits for it. */
    sherpaonnx::SoEngineLease<sherpaonnx::OnlineEnhancementWrapper> wrapper,
    std::shared_ptr<PaLiveEntry> inputEntry,
    int inputCursorId,
    std::shared_ptr<PaLiveEntry> outputEntry
  );

  ~EnhancementPipelineWorker() override;

  void start() override;
  void stop() override;
  std::future<void> flush() override;
  std::future<void> reset() override;
  StreamingPipelineStatus getStatus() override;
  void release() override;

private:
  struct PipelineCommand {
    enum Type { Flush, Reset };
    Type type;
    std::promise<void> completion;
  };

  void runLoop();
  void processCommands();
  void drainRemainingCommands();
  void joinThread();

  sherpaonnx::SoEngineLease<sherpaonnx::OnlineEnhancementWrapper> wrapper_;
  std::shared_ptr<PaLiveEntry> inputEntry_;
  std::shared_ptr<PaLiveEntry> outputEntry_;

  std::thread workerThread_;
  std::mutex mtx_;
  std::condition_variable cv_;

  std::mutex cmdMtx_;
  std::deque<PipelineCommand> commandQueue_;

  int cursorId_ = -1;
  int appendListenerToken_ = -1;

  std::mutex statusMtx_;
  int64_t chunksProcessed_ = 0;
  int64_t unitsRead_ = 0;
  int64_t unitsWritten_ = 0;
  std::string error_;
  std::string errorCode_;
  StreamingPipelineErrorBuffer errorBuffer_;

  /** The output buffer was finalized under the pipeline: it ended normally (reason outputFinalized). */
  std::atomic<bool> outputFinalized_{false};
  /** The audio output, looked at after a refused append. */
  SoLiveOutputs outputs_;
  /**
   * Ends the pipeline after a refused append into the output: a released (or moved) output fails
   * it with the module's code, a finalized one ends it normally.
   */
  void endOnRefusedOutput();

  std::once_flag stopOnce_;
};
