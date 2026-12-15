#pragma once

#include <atomic>
#include "../../livePipeline/SoOutputState.h"
#include "../../pipeline/core/SherpaOnnx+StreamingPipeline.h"
#include "PaLiveEntry.h"
#include "TextRegistry.h"
#include "sherpa-onnx-kws-engine-wrapper.h"
#include "init/SoEngineRegistry.h"

#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

/**
 * KwsStreamingPipelineWorker — iOS streaming pipeline for keyword spotting.
 *
 * Mirrors Android KwsStreamingPipelineWorker: drain live audio, decode on the
 * native thread, commit keyword hits to LiveTextBuffer, reset after each hit.
 */
class KwsStreamingPipelineWorker : public StreamingPipelineWorker {
 public:
  /**
   * `wrapper`: the engine, leased for the whole run of the pipeline (a re-init or destroy of the id
   * stops the pipeline through the registry's quiesce step and waits for the lease to end).
   * inputCursorId: the input cursor the start opened (StartLease); the worker releases it.
   */
  KwsStreamingPipelineWorker(
      sherpaonnx::SoEngineLease<sherpaonnx::KwsEngineWrapper> wrapper,
      const std::string &streamId,
      std::shared_ptr<PaLiveEntry> inputEntry,
      int inputCursorId,
      std::shared_ptr<TxtLiveEntry> outputEntry,
      int chunkSize);

  ~KwsStreamingPipelineWorker() override;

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
  void autoFlushAndCommit(bool endOfAudio);
  void maybeCommitHit(const sherpaonnx::KwsEngineStreamResult &result);
  void processCommands();
  void drainRemainingCommands();
  void joinThread();

  sherpaonnx::SoEngineLease<sherpaonnx::KwsEngineWrapper> wrapper_;
  std::string streamId_;
  std::shared_ptr<PaLiveEntry> inputEntry_;
  std::shared_ptr<TxtLiveEntry> outputEntry_;
  int chunkSize_{};  // set by the constructor, from the shared resolve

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
  /** The text output, looked at after a refused write (so_output_refusal). */
  SoLiveOutputs outputs_;
  int hitCount_ = 0;

  std::once_flag stopOnce_;
};
