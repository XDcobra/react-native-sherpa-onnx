#pragma once

#include "../pipeline/core/SherpaOnnx+StreamingPipeline.h"
#include "PaLiveEntry.h"
#include "SegmentRegistry.h"
#include "TextRegistry.h"
#include "SoOutputState.h"
#include "LiveInputState.h"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <variant>
#include <vector>

struct CommittedSegmentSpeech {
  std::string sourceAudioBufferId;
  int startSample = 0;
  int endSample = 0;
  int sampleRate = 0;
  /** Segment length in µs. */
  int64_t durationUs = 0;
  std::string segmentId;
  int segmentIndex = 0;
  std::string payloadJson;
  bool hasConfidence = false;
  double confidence = 0.0;
};

struct CommittedSegmentText {
  std::string text;
  std::string segmentId;
  int segmentIndex = 0;
  int startOffset = 0;
  int endOffset = 0;
  std::string source;
  NSDictionary *meta = nil;
};

using CommittedSegmentRef = std::variant<CommittedSegmentSpeech, CommittedSegmentText>;

class OfflineLivePipelineWorker : public StreamingPipelineWorker {
public:
  OfflineLivePipelineWorker(
    std::string pipelineId,
    std::string attachedSegmentationEngineId,
    std::shared_ptr<PaLiveEntry> audioInput,
    std::string audioSegmentInputBufferId,
    std::shared_ptr<TxtLiveEntry> textInput
  );

  ~OfflineLivePipelineWorker() override;

  void start() override;
  void stop() override;
  std::future<void> flush() override;
  std::future<void> reset() override;
  StreamingPipelineStatus getStatus() override;
  void release() override;

protected:
  /**
   * The live audio input the segments are read from (null without one, and after the run ended:
   * the worker thread drops its inputs when the run ends, so a released buffer's storage is
   * freed then, not when the worker object goes). Only the worker thread reads it.
   */
  const std::shared_ptr<PaLiveEntry> &audioInput() const { return audioInput_; }

  virtual void onSegmentCommitted(const CommittedSegmentRef &segment) = 0;
  void addUnitsWritten(int64_t units);
  virtual void onRelease() {}
  /**
   * Called once on the worker thread when the run is over (the loop ended or failed), before the
   * inputs are dropped and before the pipeline reports that it stopped. A module that leased its
   * engine for the run ends the lease here, so a re-init or destroy of the instance can go on.
   */
  virtual void onRunEnded() {}

  /**
   * True once stop() (or release()) was requested. Safe to read from any thread, also from a
   * native callback inside onSegmentCommitted, so a long-running step can end early.
   */
  bool isStopRequested() const { return stopRequested_.load(); }

  /** The module's out-of-memory code (for example STT_OUT_OF_MEMORY); empty when it has none. */
  virtual std::string outOfMemoryCode() const { return ""; }
  /** The module's run code for a failed segment (transcribe, generate, tag, ...); empty when it has none. */
  virtual std::string failureCode() const { return ""; }
  /** Module codes that stop the pipeline: every later segment would fail the same way. */
  virtual std::vector<std::string> fatalFailureCodes() const { return {}; }
  /**
   * Codes of an engine the run calls (another module's out-of-memory code) that count as this
   * module's out-of-memory: the pipeline fails with outOfMemoryCode() and stops, like Android's
   * isModuleOutOfMemory.
   */
  virtual std::vector<std::string> outOfMemoryAliasCodes() const { return {}; }

  /**
   * The module's live outputs (set once in the subclass constructor). After a refused write
   * (SoOutputWriteError, or an append that answered BUFFER_FINALIZED) the worker looks at them:
   * a released (or moved) output fails the pipeline with the module's code and the buffer in
   * userInfo (fatal), a finalized one ends it normally (status outputFinalized, completion reason
   * `outputFinalized`), the same rule as every other pipeline (SoOutputState.h).
   */
  void setLiveOutputs(SoLiveOutputs outputs) { outputs_ = std::move(outputs); }
  /**
   * Ends the pipeline after an append into an output answered BUFFER_FINALIZED: failed when the
   * output went away, else normally (outputFinalized); the remaining segments are not processed.
   */
  void endOnRefusedOutput();

private:
  struct PipelineCommand {
    enum Type { Flush, Reset };
    Type type;
    std::promise<void> completion;
  };

  struct DrainedSegment {
    CommittedSegmentRef segment;
    int64_t unitsRead = 0;
  };

  void runLoop();
  /**
   * Stores a failed segment as the pipeline error with its module code. Out of memory
   * (std::bad_alloc, process allocation-failure text, or the module's out-of-memory code at
   * the start of the message) and a run that failed under a provider other than cpu
   * (`<MODULE>_PROVIDER_FAILED` at the start of the message) are fatal: the pipeline stops,
   * later segments would fail the same way.
   */
  void recordFailure(const std::exception *e);
  /** Ends the pipeline with the failure of an output that went away (fatal, no later segment). */
  void failOutputGone(const SoError &gone);
  /** Ends the pipeline because an output is finalized: no error. */
  void endOnOutputFinalized();
  /** Runs one segment and counts it; a failure is recorded (or ends on a finalized output). */
  void processSegment(const DrainedSegment &drained);
  void processCommands();
  void drainTail();
  bool isInputFinalized() const;
  /**
   * Throws so_input_gone_error when a live input (audio or text in, then the segment buffer) was
   * released (or the audio moved) before the pipeline read it (LiveInputState.h).
   */
  void throwIfInputGone() const;
  /** Ends the pipeline with the code of an input that went away (fatal, no later segment). */
  void failInputGone(const SoInputGoneError &e);
  bool drainNextSegment(DrainedSegment *out);

  void attachCommitListener();
  void startWorkerThread();
  void detachCommitListener();
  void releaseCursors();
  /** On the worker thread at the end of the run: listeners and cursors off, inputs dropped. */
  void releaseInputs();
  void drainRemainingCommands();
  void detachSegmentationEngineSafe(bool flushFinal);
  void flushSegmentationEngineIfActive();

  std::string attachedSegmentationEngineId_;

  std::shared_ptr<PaLiveEntry> audioInput_;
  std::string audioSegmentInputBufferId_;
  std::shared_ptr<TxtLiveEntry> textInput_;

  std::thread workerThread_;
  std::once_flag releaseOnce_;
  std::atomic<bool> stopRequested_{false};
  std::atomic<bool> segmentationDetached_{false};

  std::mutex waitMtx_;
  std::condition_variable waitCv_;

  std::mutex cmdMtx_;
  std::deque<PipelineCommand> commandQueue_;

  std::mutex statusMtx_;
  int64_t chunksProcessed_ = 0;
  int64_t unitsRead_ = 0;
  int64_t unitsWritten_ = 0;
  std::string error_;
  std::string errorCode_;
  StreamingPipelineErrorBuffer errorBuffer_;
  std::atomic<bool> failedFatally_{false};
  std::atomic<bool> outputFinalized_{false};
  SoLiveOutputs outputs_;

  int audioCursorId_ = -1;
  int textCursorId_ = -1;
  int audioCommitListenerToken_ = -1;
  int textCommitListenerToken_ = -1;
};
