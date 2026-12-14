#pragma once

#include <atomic>
#include "../../livePipeline/SoOutputState.h"
#include "../../pipeline/core/SherpaOnnx+StreamingPipeline.h"
#include "PaLiveEntry.h"
#include "TextRegistry.h"
#include "init/SoEngineRegistry.h"
#include "sherpa-onnx-online-stt-engine-wrapper.h"
#include <condition_variable>
#include <deque>
#include <thread>

/**
 * SttPipelineWorker — iOS C++ streaming pipeline worker for online STT.
 *
 * Mirrors Android's SttPipelineWorker.kt:
 * - Dedicated thread with condition variable wakeup via PaLiveEntry::addAppendListener
 * - Command queue for blocking flush / reset (std::promise<void>)
 * - Auto-flush + auto-stop when input audio buffer finalizes
 * - Writes partial text and committed segments to TxtLiveEntry
 */
class SttPipelineWorker : public StreamingPipelineWorker {
public:
  /**
   * inputCursorId: the input cursor the start opened (StartLease); the worker releases it.
   * engine: the recognizer, leased from the registry for the whole run: a re-init or destroy of
   * the id stops the pipeline and waits for this lease, which the worker thread ends when its
   * loop ends.
   */
  SttPipelineWorker(
    sherpaonnx::SoEngineLease<sherpaonnx::OnlineSttWrapper> engine,
    const std::string &streamId,
    std::shared_ptr<PaLiveEntry> inputEntry,
    int inputCursorId,
    std::shared_ptr<TxtLiveEntry> outputEntry,
    int chunkSize
  );

  ~SttPipelineWorker() override;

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
  /**
   * @param endOfAudio if true, append the tail padding (silence, see OnlineSttTailPadSamples), then
   *   call InputFinished() before the final decode (live buffer finalized). A false flush never pads.
   */
  void autoFlushAndCommit(bool endOfAudio);
  void processCommands();
  void drainRemainingCommands();
  void joinThread();

  sherpaonnx::SoEngineLease<sherpaonnx::OnlineSttWrapper> engine_;
  /** Points into the leased engine; null once the run ended and the lease was dropped. */
  sherpaonnx::OnlineSttWrapper *wrapper_;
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

  /** First non-blank streaming hypothesis (for sessionEnd summary). */
  std::string dbgFirstHypothesis_;
  int dbgEndpointCommits_ = 0;

  std::once_flag stopOnce_;
};
