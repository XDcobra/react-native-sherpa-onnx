#import "../../SherpaOnnx.h"
#include "common/SoReleaseNoThrow.h"
#import "../../lifecycle/SherpaOnnxPipelineControlQueue.h"
#include "SoLifecycleGuard.h"
#include "SoValueObjC.h"
#include "PunctuationJsValue.h"
#import "../../lifecycle/SherpaOnnxInferenceQueue.h"

#include "sherpa-onnx-model-detect.h"
#include "sherpa-onnx-model-path-fill.h"
#include "sherpa-onnx-punctuation-init.h"
#include "init/SoEngineRegistry.h"
#include "SoOptionMap.h"
#include "../../pipeline/core/SherpaOnnx+StreamingPipeline.h"
#include "../../pipeline/bridge/SherpaOnnx+StreamingPipelineCompletion.h"
#include "TextRegistry.h"
#include "LiveStartCodes.h"
#include "SoReject.h"
#include "SoShutdown.h"
#include "../../livePipeline/SoInstancePipelines.h"
#include "../../livePipeline/SoOutputState.h"
#include "LiveInputState.h"
#include "TxtMetaBridge.h"
#include "../../punctuation/core/PunctuationTextInputNormalization.hpp"

#include <CoreFoundation/CoreFoundation.h>
#include <condition_variable>
#include <deque>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#import "../../provider/SherpaProviderErrors.h"
#include "ort/ProviderError.h"
#include "SoObjC.h"
#include "init/SoGuardedReinit.h"

namespace {

static NSString *kPunctErr = @"PUNCTUATION_FAILED";
static NSString *kOomErr = @"PUNCTUATION_OUT_OF_MEMORY";

// Instance id -> engine, with leases (common/init/SoEngineRegistry.h): every use below holds a
// lease while it touches the engine; a live pipeline holds one for its run.
sherpaonnx::SoEngineRegistry<sherpaonnx::OnlinePunctuationWrapper> g_punct_online_engines;
using OnlineLease = sherpaonnx::SoEngineLease<sherpaonnx::OnlinePunctuationWrapper>;

/** The lease of `iid`, or none after rejecting PUNCTUATION_INVALID_ARGUMENT / PUNCTUATION_INSTANCE_NOT_FOUND. */
OnlineLease AcquirePunctuationOrReject(const std::string &iid, RCTPromiseRejectBlock reject) {
  sherpaonnx::SoRegistryStatus status = sherpaonnx::SoRegistryStatus::kOk;
  OnlineLease lease = g_punct_online_engines.acquire(iid, &status);
  if (!lease) SoRejectInitError(reject, sherpaonnx::kPunctuationCodes, sherpaonnx::SoRegistryError(status, "punctuation", iid));
  return lease;
}

std::string punct_uuid() {
  static const char *kHex = "0123456789abcdef";
  std::random_device rd;
  std::mt19937 gen(rd());
  std::uniform_int_distribution<int> dis(0, 15);
  std::stringstream ss;
  int groups[] = {8, 4, 4, 4, 12};
  for (size_t g = 0; g < 5; ++g) {
    if (g > 0) ss << "-";
    for (int i = 0; i < groups[g]; ++i) ss << kHex[dis(gen)];
  }
  return ss.str();
}

class PunctuationPipelineWorker final : public StreamingPipelineWorker {
 public:
  PunctuationPipelineWorker(
      OnlineLease engine,
      std::shared_ptr<TxtLiveEntry> input,
      int inputCursorId,
      std::shared_ptr<TxtLiveEntry> output,
      std::string textInputNormalization)
      : engine_(std::move(engine)),
        input_(std::move(input)),
        output_(std::move(output)),
        textInputNormalization_(std::move(textInputNormalization)) {
    // The input segment cursor the start opened (StartLease); release() gives it back.
    cursorId_ = inputCursorId;
    outputs_ = SoLiveOutputs(StartCodesId::Punctuation)
                   .add(SoInputKind::Text, output_ ? output_->bufferId : std::string());
    pipelineId = "punct_pipeline_" + punct_uuid();
  }

  ~PunctuationPipelineWorker() override { sherpaonnx::SoReleaseNoThrow([this] { release(); }); }

  void start() override {
    setRunning(true);
    appendListenerToken_ = input_->addAppendListener([this]() {
      {
        std::lock_guard<std::mutex> lock(mutex_);
      }
      cv_.notify_one();
    });
    try {
      thread_ = std::thread([this]() { runLoop(); });
    } catch (...) {
      // The loop never ran: not running, no listener left behind; the original failure wins.
      setRunning(false);
      try {
        input_->removeAppendListener(appendListenerToken_);
      } catch (...) {
      }
      appendListenerToken_ = -1;
      throw;
    }
  }

  void stop() override {
    // Join even when the loop already ended by itself (running is false then);
    // a joinable std::thread in the destructor terminates the app.
    // Concurrent stop/release callers must not join the same thread twice: the second waits.
    std::lock_guard<std::mutex> stopLock(stopMutex_);
    setRunning(false);
    cv_.notify_all();
    if (thread_.joinable()) {
      if (thread_.get_id() == std::this_thread::get_id()) {
        thread_.detach();  // last reference released on the worker's own thread
      } else {
        thread_.join();
      }
    }
  }

  std::future<void> flush() override {
    auto cmd = std::make_shared<Command>();
    cmd->type = CommandType::Flush;
    auto fut = cmd->promise.get_future();
    {
      std::lock_guard<std::mutex> lock(mutex_);
      commands_.push_back(cmd);
    }
    cv_.notify_one();
    return fut;
  }

  std::future<void> reset() override {
    auto cmd = std::make_shared<Command>();
    cmd->type = CommandType::Reset;
    auto fut = cmd->promise.get_future();
    {
      std::lock_guard<std::mutex> lock(mutex_);
      commands_.push_back(cmd);
    }
    cv_.notify_one();
    return fut;
  }

  StreamingPipelineStatus getStatus() override {
    std::lock_guard<std::mutex> lock(statusMutex_);
    StreamingPipelineStatus status;
    status.isRunning = running.load();
    status.chunksProcessed = chunksProcessed_;
    status.unitsRead = unitsRead_;
    status.unitsWritten = unitsWritten_;
    status.error = error_;
    status.errorCode = errorCode_;
    status.outputFinalized = outputFinalized_;
    status.errorBuffer = errorBuffer_;
    return status;
  }

  void release() override {
    stop();
    std::lock_guard<std::mutex> releaseLock(releaseMutex_);
    if (cursorId_ >= 0 && input_) {
      input_->releaseSegmentCursor(cursorId_);
      cursorId_ = -1;
    }
    if (appendListenerToken_ >= 0 && input_) {
      input_->removeAppendListener(appendListenerToken_);
      appendListenerToken_ = -1;
    }
  }

 private:
  enum class CommandType { Flush, Reset };
  struct Command {
    CommandType type;
    std::promise<void> promise;
  };

  void setRunning(bool value) {
    std::lock_guard<std::mutex> lock(statusMutex_);
    running.store(value);
  }

  void runLoop() {
    try {
      while (running.load()) {
        processCommands();
        if (!punctuateNextSegment()) {
          // A released input fails the pipeline (LiveInputState.h) instead of waiting for it.
          if (so_live_text_input_done(input_)) {
            if (postFinishFlushCompleted_) break;
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait_for(lock, std::chrono::milliseconds(50));
            continue;
          }
          std::unique_lock<std::mutex> lock(mutex_);
          cv_.wait_for(lock, std::chrono::milliseconds(50));
          continue;
        }
      }
    } catch (const std::exception &e) {
      // A refused write: a finalized output ends the pipeline normally, a released one fails it.
      SoError gone;
      const SoOutputRefusal refusal = so_output_refusal(e, outputs_, &gone);
      std::lock_guard<std::mutex> lock(statusMutex_);
      if (refusal == SoOutputRefusal::Finalized) {
        outputFinalized_ = true;
      } else if (refusal == SoOutputRefusal::Gone) {
        so_set_output_gone_failure(gone, &error_, &errorCode_, &errorBuffer_);
      } else {
        error_ = e.what();
        errorCode_ = so_streaming_pipeline_error_code(e, "PUNCTUATION_OUT_OF_MEMORY", "PUNCTUATION_PIPELINE_FAILED");
        errorBuffer_ = so_error_buffer_of(e);
      }
    } catch (...) {
      std::lock_guard<std::mutex> lock(statusMutex_);
      error_ = "Unknown error in punctuation pipeline";
      errorCode_ = "PUNCTUATION_PIPELINE_FAILED";
    }
    // The run is over: cursor and listener off and the input dropped, so a released buffer's
    // storage is freed now, not when the worker object goes (release() repeats it under the
    // same lock and finds nothing left).
    {
      std::lock_guard<std::mutex> releaseLock(releaseMutex_);
      if (cursorId_ >= 0 && input_) {
        input_->releaseSegmentCursor(cursorId_);
        cursorId_ = -1;
      }
      if (appendListenerToken_ >= 0 && input_) {
        input_->removeAppendListener(appendListenerToken_);
        appendListenerToken_ = -1;
      }
      input_.reset();
    }
    // The run is over: the engine lease ends, so a re-init or destroy waiting for it goes on.
    engine_.reset();
    setRunning(false);
    failPendingCommands();
  }

  /**
   * Drains and punctuates the next committed segment; false when none was waiting.
   * The model sees one segment at a time and rarely marks its last word ("... go running",
   * "... yesterday,"), so a segment the segmentation engine cut at a sentence boundary
   * (__segmentReason "punctuation") or flushed at the end of the input ("finalize") is
   * closed with a full stop. Length-limit cuts and segments from other producers (e.g.
   * streaming STT endpoints) keep the model output as is.
   */
  bool punctuateNextSegment() {
    auto segments = input_->drainSegments(cursorId_, 1);
    if (segments.empty()) return false;
    const auto &segment = segments[0];
    if (!segment.text.empty()) {
      NSDictionary *srcMeta =
          segment.metaJson.empty() ? nil : txtMetaDictFromJson(segment.metaJson);
      punctuateSegment(segment, srcMeta, ClosesSentence(srcMeta));
    }
    return true;
  }

  static bool ClosesSentence(NSDictionary *meta) {
    if (![meta[@"__segmentSource"] isEqual:@"segmentation_engine"]) return false;
    id reason = meta[@"__segmentReason"];
    return [reason isEqual:@"punctuation"] || [reason isEqual:@"finalize"];
  }

  void punctuateSegment(const TextSegment &segment, NSDictionary *srcMeta, bool closeSentence) {
    const std::string normalized =
        punct_text_input_normalization::normalize(segment.text, textInputNormalization_);
    {
      std::lock_guard<std::mutex> lock(statusMutex_);
      unitsRead_ += (int64_t)normalized.size();
    }
    const auto result = engine_->addPunctuation(normalized, closeSentence);
    if (!result.success) {
      const std::string error = result.error.empty() ? "Online punctuation failed" : result.error;
      if (result.outOfMemory) throw SoCodedError("PUNCTUATION_OUT_OF_MEMORY", error);
      throw std::runtime_error(sherpa_onnx::RunErrorText(result.errorCode, error));
    }
    std::string outText = result.text;
    NSMutableDictionary *meta = [NSMutableDictionary dictionaryWithDictionary:@{
      @"__segmentReason": @"punctuation",
      @"__segmentSource": @"segmentation_engine",
      @"__segmentCreatedAtMs": @((double)std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count()),
    }];
    if (srcMeta != nil) {
      [meta addEntriesFromDictionary:srcMeta];
    }
    try {
      output_->commitSegment(outText, {}, {}, "punctuation_stream", txtMetaJsonFromDict(meta));
    } catch (const std::runtime_error &e) {
      throw SoOutputWriteError(e.what());
    }
    std::lock_guard<std::mutex> lock(statusMutex_);
    ++chunksProcessed_;
    unitsWritten_ += (int64_t)outText.size();
  }

  void processCommands() {
    while (true) {
      std::shared_ptr<Command> cmd;
      {
        std::lock_guard<std::mutex> lock(mutex_);
        if (commands_.empty()) return;
        cmd = commands_.front();
        commands_.pop_front();
      }
      try {
        if (cmd->type == CommandType::Flush) {
          while (punctuateNextSegment()) {
            // Drain everything committed so far.
          }
          if (input_->state == TxtLiveEntry::FINISHED) {
            postFinishFlushCompleted_ = true;
          }
        } else {
          while (!input_->drainSegments(cursorId_, 100).empty()) {}
          postFinishFlushCompleted_ = false;
        }
        cmd->promise.set_value();
      } catch (...) {
        cmd->promise.set_exception(std::current_exception());
      }
    }
  }

  void failPendingCommands() {
    std::deque<std::shared_ptr<Command>> pending;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      pending.swap(commands_);
    }
    for (auto &cmd : pending) {
      cmd->promise.set_exception(std::make_exception_ptr(
          std::runtime_error("Pipeline stopped before command completed")));
    }
  }

  /** The engine, leased from the registry for the whole run (ended with it, in runLoop). */
  OnlineLease engine_;
  std::shared_ptr<TxtLiveEntry> input_;
  std::shared_ptr<TxtLiveEntry> output_;
  std::string textInputNormalization_;
  std::thread thread_;
  std::mutex stopMutex_;
  std::mutex releaseMutex_;
  int cursorId_ = -1;
  int appendListenerToken_ = -1;
  std::mutex mutex_;
  std::condition_variable cv_;
  std::deque<std::shared_ptr<Command>> commands_;
  // Never held across inference, buffer access, or join.
  std::mutex statusMutex_;
  int64_t chunksProcessed_ = 0;
  int64_t unitsRead_ = 0;
  int64_t unitsWritten_ = 0;
  std::string error_;
  std::string errorCode_;
  StreamingPipelineErrorBuffer errorBuffer_;
  /** The output buffer was finalized under the pipeline: it ended normally (reason outputFinalized). */
  bool outputFinalized_ = false;
  /** The text output, looked at after a refused write (so_output_refusal). */
  SoLiveOutputs outputs_;
  /// After input is FINISHED, runLoop exits only once a Flush has completed
  /// while the input is still finished (single worker thread).
  bool postFinishFlushCompleted_ = false;
};

}  // namespace

extern "C" void sherpaonnx_punct_online_invalidate_all(void) {
  SoShutdownEngines("OnlinePunctuation", g_punct_online_engines);
}

extern "C" bool sherpaonnx_punct_online_add_punctuation_if_exists(
    const std::string &instanceId,
    const std::string &text,
    std::string *outText) {
  OnlineLease engine = g_punct_online_engines.acquire(instanceId);
  if (!engine) {
    return false;
  }
  if (outText != nullptr) {
    // The text is fed as given: the segmentation engine caller lowercases ASCII itself so its
    // byte offsets stay aligned with the punctuated output (same as the Android JNI function).
    const auto result = engine->addPunctuation(text);
    if (!result.success) {
      return false;
    }
    *outText = result.text;
  }
  return true;
}

extern "C" bool sherpaonnx_punct_online_has_instance(
    const std::string &instanceId) {
  return static_cast<bool>(g_punct_online_engines.acquire(instanceId));
}

namespace {
/** Busy policy: a new start stops the running pipeline of the instance (after its buffer check). */
SoInstancePipelines &StreamingPunctuationPipelines() {
  static SoInstancePipelines pipelines;
  return pipelines;
}
}  // namespace

@implementation SherpaOnnx (OnlinePunctuation)

- (void)initializeStreamingPunctuation:(NSString *)instanceId
                            options:(JS::NativeSherpaOnnx::PunctuationInitBridgeOptions &)options
                            resolve:(RCTPromiseResolveBlock)resolve
                             reject:(RCTPromiseRejectBlock)reject
{
  reject = SherpaInitReject(reject);
  const SoLifecycleGuard guard{reject, sherpaonnx::kPunctuationCodes, SoLifecycleGuard::Init};
  try {
  const std::string iid = InstanceIdOf(instanceId);
  if (const sherpaonnx::SoInitError invalid = sherpaonnx::SoCheckInstanceId(iid); invalid.failed()) {
    SherpaRejectInitFailure(reject, sherpaonnx::kPunctuationCodes.codeFor(invalid.kind), invalid.message, "");
    return;
  }
  // The codegen options struct only lives for the duration of this call, so it is converted into
  // owned typed maps here, before the block runs on another queue (a converter only, see
  // initializePunctuation).
  sherpaonnx::OptionMap optionMap;
  SoPut(optionMap, "initMode", options.initMode());
  SoPut(optionMap, "modelDir", options.modelDir());
  SoPut(optionMap, "modelType", options.modelType());
  SoPut(optionMap, "quantization", options.quantization());
  SoPut(optionMap, "numThreads", options.numThreads());
  SoPut(optionMap, "provider", options.provider());
  SoPut(optionMap, "debug", options.debug());
  sherpaonnx::OptionMap pathMap;
  std::string pathError;
  if (!SoModelPathsFromObject(options.modelPaths(), &pathMap, &pathError)) {
    SherpaRejectInitFailure(reject, sherpaonnx::kPunctuationCodes.codeFor(sherpaonnx::SoInitErrorKind::kInvalidOption),
                            pathError, "");
    return;
  }

  guard.enqueue(@"streamingPunctuation", ^{
  // Resolved first (a failure leaves the old engine untouched); then the registry re-inits the id:
  // busy check, close, stop the live pipeline, drain, release, load (common/init/SoEngineRegistry.h).
  sherpaonnx::PunctuationOnlineEngineConfig config;
  sherpaonnx::SoInitError error = sherpaonnx::ResolvePunctuationOnlineInit(optionMap, pathMap, &config);
  sherpaonnx::PunctuationInitializeResult load;
  NSDictionary *payload = nil;
  if (!error.failed()) {
    error = sherpaonnx::SoReinitGuarded(
        g_punct_online_engines, "punctuation", iid,
        [&](sherpaonnx::OnlinePunctuationWrapper &engine) {
          load = engine.initialize(config);
          if (load.success) payload = SoValueToNSDictionary(sherpaonnx::BuildPunctuationInitJsValue(load, config.modelType, config.detectedModels));
          return load.success;
        },
        [&] { StreamingPunctuationPipelines().stopActive(iid); }, [&] { return sherpaonnx::PunctuationLoadError(load); });
  }
  if (error.failed()) {
    NSLog(@"[SherpaOnnx:init] punctuation-online init failed: %s", error.message.c_str());
    SherpaRejectInitFailure(reject, sherpaonnx::kPunctuationCodes.codeFor(error.kind), error.message, load.providerReport);
    return;
  }
  NSLog(@"[SherpaOnnx:init] punctuation-online init ok");
  resolve(payload);
    });
  } catch (...) {
    guard.rejectException();
  }
}

- (void)processStreamingPunctuationChunk:(NSString *)instanceId
                                 text:(NSString *)text
               textInputNormalization:(NSString *)textInputNormalization
                              resolve:(RCTPromiseResolveBlock)resolve
                               reject:(RCTPromiseRejectBlock)reject
{
  // Leased here, on the module queue: a re-init that follows waits for the run (or answers busy),
  // so the run below, off the module queue, keeps its engine; a destroy resolves at once and the
  // engine is released when this run ends.
  @try {
    OnlineLease lease = AcquirePunctuationOrReject(InstanceIdOf(instanceId), reject);
    if (!lease) return;
    auto engine = std::make_shared<OnlineLease>(std::move(lease));
    SherpaOnnxRunInference(@"streamingPunctuation", instanceId, ^{
      @try {
        const std::string mode = punct_text_input_normalization::resolve_mode(textInputNormalization, punct_text_input_normalization::kDefaultInputModeOnline);
        const std::string normalized =
            punct_text_input_normalization::normalize(Utf8FromNSString(text), mode);
        CFTimeInterval t0 = CFAbsoluteTimeGetCurrent();
        const auto result = (*engine)->addPunctuation(normalized);
        if (!result.success) {
          NSString *msg = result.error.empty()
              ? @"Punctuation failed"
              : NSStringFromUtf8(result.error);
          SherpaRejectRun(reject, result.outOfMemory ? kOomErr : kPunctErr, result.errorCode, msg,
                          (*engine)->executionProvider());
          return;
        }
        CFTimeInterval t1 = CFAbsoluteTimeGetCurrent();
        resolve(@{
          @"punctuatedText": NSStringFromUtf8(result.text),
          @"processingTimeMs": @((t1 - t0) * 1000.0),
        });
      } @catch (NSException *exception) {
        reject(kPunctErr, exception.reason ?: @"Punctuation failed", nil);
      } @catch (...) {
        reject(kPunctErr, @"Unexpected native punctuation error", nil);
      }
    });
  } @catch (NSException *exception) {
    reject(kPunctErr, exception.reason ?: @"Punctuation failed", nil);
  } @catch (...) {
    reject(kPunctErr, @"Failed to schedule punctuation", nil);
  }
}

- (void)destroyStreamingPunctuation:(NSString *)instanceId
                         resolve:(RCTPromiseResolveBlock)resolve
                          reject:(RCTPromiseRejectBlock)reject
{
  const SoLifecycleGuard guard{reject, sherpaonnx::kPunctuationCodes, SoLifecycleGuard::Destroy};
  try {
    guard.enqueue(@"streamingPunctuation", ^{
  // Deferred-free: the id is gone at once (a new use is PUNCTUATION_INSTANCE_NOT_FOUND), the live
  // pipeline stops, and the engine is released when its last running use ends. Never waits, never
  // busy; an unknown id resolves, a blank id is PUNCTUATION_INVALID_ARGUMENT.
  const std::string iid = InstanceIdOf(instanceId);
  sherpaonnx::SoRegistryStatus status = sherpaonnx::SoRegistryStatus::kOk;
  if (!SoRemoveOrReject(reject, sherpaonnx::kPunctuationCodes, g_punct_online_engines, iid,
                        [&] { StreamingPunctuationPipelines().stopActive(iid); }, &status)) {
    return;
  }
  if (status == sherpaonnx::SoRegistryStatus::kInvalidId) {
    SoRejectInitError(reject, sherpaonnx::kPunctuationCodes, sherpaonnx::SoRegistryError(status, "punctuation", iid));
    return;
  }
  resolve(nil);
    });
  } catch (...) {
    guard.rejectException();
  }
}

- (void)startStreamingPunctuationPipeline:(NSString *)instanceId
                   inputBufferId:(NSString *)inputBufferId
                  outputBufferId:(NSString *)outputBufferId
               textInputNormalization:(NSString *)textInputNormalization
                         resolve:(RCTPromiseResolveBlock)resolve
                          reject:(RCTPromiseRejectBlock)reject
{
  SherpaOnnxRunPipelineStart(@"streamingPunctuation", @"PUNCTUATION_PIPELINE_FAILED", reject, ^{
  // The instance first (blank id, no usable engine: coded): its engine, leased for the whole run
  // of the pipeline. A re-init or destroy of the id stops the pipeline (the registry's quiesce
  // step) and the engine is released when it ended.
  // Reserved before any lease: a destroy or re-init that runs from here on revokes the start, so
  // it can never miss the pipeline (common/SoStartReservations.h).
  const std::string instanceIdStr = InstanceIdOf(instanceId);
  auto reservation = StreamingPunctuationPipelines().reserve(instanceIdStr);
  OnlineLease engine = AcquirePunctuationOrReject(instanceIdStr, reject);
  if (!engine) return;

  // Buffers, in one shared check (lookup, state) that also opens the input segment cursor. It
  // holds no lock when it returns.
  const BufSpec specs[] = {
      {sobuf::BufKind::LiveText, sobuf::Role::In, sobuf::Need::Recording, {}, /*openCursor=*/true},
      {sobuf::BufKind::LiveText, sobuf::Role::Out, sobuf::Need::Recording},
  };
  const std::string ids[] = {Utf8FromNSString(inputBufferId), Utf8FromNSString(outputBufferId)};
  StartLease lease;
  if (SoRejectIfFailed(buf_acquire_start(so_start_codes::kPunctuation, specs, ids, 2, &lease),
                       reject)) {
    return;
  }

  if (!StreamingPunctuationPipelines().replaceActive(instanceIdStr)) {
    // The old pipeline still runs after the wait: do not run a second one on the same engine.
    reject(@"PUNCTUATION_PIPELINE_ALREADY_RUNNING",
           [NSString stringWithFormat:@"Punctuation pipeline already running for instance: %@ (the previous one did not stop in time)", instanceId],
           nil);
    return;
  }
  const std::string normalization =
      punct_text_input_normalization::resolve_mode(textInputNormalization, punct_text_input_normalization::kDefaultInputModeOnline);
  auto worker = std::make_shared<PunctuationPipelineWorker>(
      std::move(engine), lease.liveText(0), lease.cursor(0), lease.liveText(1), normalization);
  // The worker owns the cursor from here on (it releases it even if it never runs).
  lease.claimCursor(0);
  std::string pid = worker->pipelineId;
  // Registered, started and watched in one step: a watcher that cannot start stops the worker again.
  so_register_and_start_streaming_pipeline(self, pid, worker);
  if (!reservation.commit(pid)) {
    // A destroy or re-init of the id ran since the start began and may have missed the worker.
    so_stop_pipeline_for_replace(pid, worker);
    SoRejectInitError(reject, sherpaonnx::kPunctuationCodes, sherpaonnx::SoRegistryError(sherpaonnx::SoRegistryStatus::kNotFound, "punctuation", instanceIdStr));
    return;
  }
  resolve(@{@"pipelineId": NSStringFromUtf8(pid)});
  });
}

@end
