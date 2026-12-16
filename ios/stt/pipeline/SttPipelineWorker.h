#pragma once

#include "../../livePipeline/SoStreamingWorker.h"
#include "init/SoEngineRegistry.h"
#include "sherpa-onnx-online-stt-engine-wrapper.h"

/**
 * SttPipelineWorker — iOS C++ streaming pipeline worker for online STT.
 *
 * Mirrors Android's SttPipelineWorker.kt:
 * - Dedicated thread with condition variable wakeup via PaLiveEntry::addAppendListener
 * - Command queue for blocking flush / reset (std::promise<void>)
 * - Auto-flush + auto-stop when input audio buffer finalizes
 * - Writes partial text and committed segments to TxtLiveEntry
 */
class SttPipelineWorker : public SoAudioStreamingWorker {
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

private:
  void prepare() override;
  void processChunk(const std::vector<float> &chunk) override;
  void resetEngine() override;
  void releaseEngine() override;
  /**
   * @param endOfAudio if true, append the tail padding (silence, see OnlineSttTailPadSamples), then
   *   call InputFinished() before the final decode (live buffer finalized). A false flush never pads.
   */
  void flushEngine(bool endOfAudio) override;

  sherpaonnx::SoEngineLease<sherpaonnx::OnlineSttWrapper> engine_;
  /** Points into the leased engine; null once the run ended and the lease was dropped. */
  sherpaonnx::OnlineSttWrapper *wrapper_;
  std::string streamId_;
  std::shared_ptr<TxtLiveEntry> outputEntry_;
  int sampleRate_ = 0;

  /** First non-blank streaming hypothesis (for sessionEnd summary). */
  std::string dbgFirstHypothesis_;
  int dbgEndpointCommits_ = 0;
};
