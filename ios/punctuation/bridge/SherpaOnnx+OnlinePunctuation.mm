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
#include "../../livePipeline/SoStreamingWorker.h"
#include "../../pipeline/bridge/SherpaOnnx+StreamingPipelineCompletion.h"
#include "TextRegistry.h"
#include "LiveStartCodes.h"
#include "SoReject.h"
#include "SoShutdown.h"
#include "../../livePipeline/SoInstancePipelines.h"
#include "LiveInputState.h"
#include "TxtMetaBridge.h"
#include "../../punctuation/core/PunctuationTextInputNormalization.hpp"

#include <CoreFoundation/CoreFoundation.h>
#include <map>
#include <memory>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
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

class PunctuationPipelineWorker final : public SoStreamingWorker {
 public:
  PunctuationPipelineWorker(
      OnlineLease engine,
      std::shared_ptr<TxtLiveEntry> input,
      int inputCursorId,
      std::shared_ptr<TxtLiveEntry> output,
      std::string textInputNormalization)
      : SoStreamingWorker({"PUNCTUATION_OUT_OF_MEMORY", "PUNCTUATION_PIPELINE_FAILED",
                           "Unknown error in punctuation pipeline", "PUNCTUATION_PIPELINE_FAILED"}, 50),
        engine_(std::move(engine)),
        input_(std::move(input)),
        output_(std::move(output)),
        textInputNormalization_(std::move(textInputNormalization)) {
    // The input segment cursor the start opened (StartLease).
    cursorId_ = inputCursorId;
    outputs_ = SoLiveOutputs(StartCodesId::Punctuation)
                   .add(SoInputKind::Text, output_ ? output_->bufferId : std::string());
    pipelineId = "punct_pipeline_" + punct_uuid();
  }

  ~PunctuationPipelineWorker() override {
    sherpaonnx::SoReleaseNoThrow([this] { releaseInput(); });
  }

 private:
  void listen(std::function<void()> wake) override {
    appendListenerToken_ = input_->addAppendListener(std::move(wake));
  }

  void releaseInput() override {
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

  void releaseEngine() override { engine_.reset(); }

  Step step() override {
    if (punctuateNextSegment()) return Step::More;
    // Always check for a released input, even if no flush has arrived yet.
    return so_live_text_input_done(input_) && postFinishFlushCompleted_ ? Step::Done : Step::Wait;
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
    count(0, normalized.size(), 0);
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
    count(1, 0, outText.size());
  }

  void flushEngine(bool) override {
    // A producer can keep committing indefinitely. Let stop interrupt between segments.
    while (!stopRequested() && punctuateNextSegment()) {}
    if (input_->state == TxtLiveEntry::FINISHED) postFinishFlushCompleted_ = true;
  }

  void resetEngine() override {
    while (!stopRequested() && !input_->drainSegments(cursorId_, 100).empty()) {}
    postFinishFlushCompleted_ = false;
  }

  OnlineLease engine_;
  std::shared_ptr<TxtLiveEntry> input_;
  std::shared_ptr<TxtLiveEntry> output_;
  std::string textInputNormalization_;
  int cursorId_ = -1;
  int appendListenerToken_ = -1;
  // Finalizing the input alone must not end this worker before the post-finish flush.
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
