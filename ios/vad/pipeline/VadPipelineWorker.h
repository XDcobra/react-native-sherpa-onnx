#pragma once

#include "../../livePipeline/SoStreamingWorker.h"
#include "sherpa-onnx-vad-engine-wrapper.h"
#include "init/SoEngineRegistry.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>

class VadPipelineWorker : public SoAudioStreamingWorker {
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

  /** A flush control call is in flight (the status reports it). */
  void setFlushing(bool flushing) { flushing_.store(flushing); }
  bool isFlushingNow() const { return flushing_.load(); }
  bool isSpeechDetectedNow() const;
  int queueDepthNow() const;
  int64_t segmentCountNow() const;
  int64_t speechDurationUsNow() const;

private:
  void started() override;
  void processChunk(const std::vector<float> &chunk) override;
  void appendDetectedSegments();
  void flushEngine(bool) override;
  void resetEngine() override;
  void completed() override;
  void outputFinalized() override { completed(); }
  void failed(const StreamingPipelineStatus &status) override;
  void releaseEngine() override { config_.engine.reset(); }
  void emit(
    const std::string &type,
    const std::unordered_map<std::string, double> &numbers = {},
    const std::unordered_map<std::string, std::string> &strings = {},
    const std::unordered_map<std::string, bool> &flags = {}
  );

  std::string instanceId_;
  Config config_;
  EventEmitter emitEvent_;

  int64_t segmentCount_ = 0;
  int64_t speechDurationUs_ = 0;
  std::atomic<bool> flushing_{false};
  std::atomic<bool> speechDetected_{false};

  std::vector<float> pendingVadSamples_;
};
