#pragma once

#include "../livePipeline/SoStreamingWorker.h"
#include "init/SoEngineRegistry.h"
#include "sherpa-onnx-enhancement-wrapper.h"

/**
 * EnhancementPipelineWorker — iOS C++ streaming pipeline worker for online speech enhancement.
 *
 * Mirrors Android's EnhancementPipelineWorker.kt:
 * - Dedicated thread with condition variable wakeup (zero-latency via PaLiveEntry::addAppendListener)
 * - Command queue for blocking flush / reset (std::promise<void>)
 * - Auto-flush + auto-stop when input buffer finalizes
 */
class EnhancementPipelineWorker : public SoAudioStreamingWorker {
public:
  /** inputCursorId: the input cursor the start opened (StartLease); the worker releases it. */
  EnhancementPipelineWorker(
    /** The engine, leased from the registry for the whole run: a re-init or destroy of the id stops the pipeline and waits for it. */
    sherpaonnx::SoEngineLease<sherpaonnx::OnlineEnhancementWrapper> wrapper,
    std::shared_ptr<PaLiveEntry> inputEntry,
    int inputCursorId,
    std::shared_ptr<PaLiveEntry> outputEntry
  );

private:
  void prepare() override;
  void endOnRefusedOutput();
  void processChunk(const std::vector<float> &chunk) override;
  void flushEngine(bool endOfAudio) override;
  void resetEngine() override { wrapper_->reset(); }
  void releaseEngine() override { wrapper_.reset(); }

  sherpaonnx::SoEngineLease<sherpaonnx::OnlineEnhancementWrapper> wrapper_;
  std::shared_ptr<PaLiveEntry> outputEntry_;
  int sampleRate_ = 0;
};
