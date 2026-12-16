#pragma once

#include "../../livePipeline/SoStreamingWorker.h"
#include "sherpa-onnx-kws-engine-wrapper.h"
#include "init/SoEngineRegistry.h"

/**
 * KwsStreamingPipelineWorker — iOS streaming pipeline for keyword spotting.
 *
 * Mirrors Android KwsStreamingPipelineWorker: drain live audio, decode on the
 * native thread, commit keyword hits to LiveTextBuffer, reset after each hit.
 */
class KwsStreamingPipelineWorker : public SoAudioStreamingWorker {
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

 private:
  void started() override;
  void prepare() override;
  void processChunk(const std::vector<float> &chunk) override;
  void flushEngine(bool endOfAudio) override;
  void resetEngine() override;
  void releaseEngine() override;
  void maybeCommitHit(const sherpaonnx::KwsEngineStreamResult &result);

  sherpaonnx::SoEngineLease<sherpaonnx::KwsEngineWrapper> wrapper_;
  std::string streamId_;
  std::shared_ptr<TxtLiveEntry> outputEntry_;
  int sampleRate_ = 0;
  int hitCount_ = 0;
};
