#import "../../SherpaOnnx.h"
#import "../../lifecycle/SherpaOnnxPipelineControlQueue.h"
#import "../../lifecycle/SherpaOnnxModelLifecycleQueue.h"
#import "../../lifecycle/SherpaOnnxInferenceQueue.h"

#include "sherpa-onnx-model-detect.h"
#include "sherpa-onnx-model-path-fill.h"
#include "sherpa-onnx-validate-punctuation.h"
#include "../../pipeline/core/SherpaOnnx+StreamingPipeline.h"
#include "../../pipeline/bridge/SherpaOnnx+StreamingPipelineCompletion.h"
#include "TextRegistry.h"
#include "LiveStartCodes.h"
#include "SoReject.h"
#include "../../livePipeline/SoInstancePipelines.h"
#include "../../livePipeline/SoOutputState.h"
#include "LiveInputState.h"
#include "TxtMetaBridge.h"
#include "../../punctuation/core/PunctuationBridgeState.h"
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

namespace {

static NSString *kInitErr = @"PUNCTUATION_INIT_FAILED";
static NSString *kPunctErr = @"PUNCTUATION_FAILED";
static NSString *kOomErr = @"PUNCTUATION_OUT_OF_MEMORY";
static NSString *kNotFound = @"PUNCTUATION_INSTANCE_NOT_FOUND";

static void FillPunctuationModelPathsFromDict(
    NSDictionary *dict,
    sherpaonnx::PunctuationModelPaths &paths) {
  if (![dict isKindOfClass:[NSDictionary class]]) {
    return;
  }
  std::map<std::string, std::string> pathMap;
  for (NSString *key in dict) {
    id value = dict[key];
    if ([value isKindOfClass:[NSString class]] && [(NSString *)value length] > 0) {
      pathMap[std::string([key UTF8String])] = std::string([(NSString *)value UTF8String]);
    }
  }
  sherpaonnx::FillPunctuationModelPathsFromStringMap(pathMap, paths);
}

struct PunctuationInitScalars {
  int32_t numThreads = 1;
  bool debug = false;
  std::string provider = "cpu";
};

static PunctuationInitScalars ParsePunctuationInitScalars(
    const JS::NativeSherpaOnnx::PunctuationInitBridgeOptions &options) {
  PunctuationInitScalars scalars;
  auto numThreads = options.numThreads();
  if (numThreads.has_value()) {
    scalars.numThreads = MAX(1, (int32_t)numThreads.value());
  }
  auto debug = options.debug();
  if (debug.has_value()) {
    scalars.debug = debug.value();
  }
  NSString *provider = options.provider();
  if (provider != nil && provider.length > 0) {
    scalars.provider = std::string([provider UTF8String]);
  }
  return scalars;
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
      std::shared_ptr<sherpaonnx::OnlinePunctuationWrapper> engine,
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

  ~PunctuationPipelineWorker() override { release(); }

  void start() override {
    running.store(true);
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
      running.store(false);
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
    running.store(false);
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
    StreamingPipelineStatus status;
    status.isRunning = running.load();
    status.chunksProcessed = chunksProcessed_;
    status.unitsRead = unitsRead_;
    status.unitsWritten = unitsWritten_;
    status.error = error_;
    status.errorCode = errorCode_;
    status.outputFinalized = outputFinalized_.load();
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
      if (refusal == SoOutputRefusal::Finalized) {
        outputFinalized_.store(true);
      } else if (refusal == SoOutputRefusal::Gone) {
        so_set_output_gone_failure(gone, &error_, &errorCode_, &errorBuffer_);
      } else {
        error_ = e.what();
        errorCode_ = so_streaming_pipeline_error_code(e, "PUNCTUATION_OUT_OF_MEMORY", "PUNCTUATION_PIPELINE_FAILED");
        errorBuffer_ = so_error_buffer_of(e);
      }
    } catch (...) {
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
    running.store(false);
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
      chunksProcessed_++;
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
    unitsRead_ += (int64_t)normalized.size();
    const auto result = engine_->addPunctuation(normalized, closeSentence);
    if (!result.success) {
      const std::string error = result.error.empty() ? "Online punctuation failed" : result.error;
      throw std::runtime_error(result.outOfMemory ? "PUNCTUATION_OUT_OF_MEMORY: " + error
                                                  : sherpa_onnx::RunErrorText(result.errorCode, error));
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

  std::shared_ptr<sherpaonnx::OnlinePunctuationWrapper> engine_;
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
  /// After input is FINISHED, runLoop exits only once a Flush has completed
  /// while the input is still finished (single worker thread).
  bool postFinishFlushCompleted_ = false;
};

}  // namespace

extern "C" void sherpaonnx_punct_online_invalidate_all(void) {
  std::lock_guard<std::mutex> lock(
      sherpaonnx::punctuation::bridge::g_punct_online_mutex);
  sherpaonnx::punctuation::bridge::g_punct_online_instances.clear();
}

extern "C" bool sherpaonnx_punct_online_add_punctuation_if_exists(
    const std::string &instanceId,
    const std::string &text,
    std::string *outText) {
  auto state =
      sherpaonnx::punctuation::bridge::LookupOnlinePunctuation(instanceId);
  if (!state || !state->isReady()) {
    return false;
  }
  if (outText != nullptr) {
    // The text is fed as given: the segmentation engine caller lowercases ASCII itself so its
    // byte offsets stay aligned with the punctuated output (same as the Android JNI function).
    const auto result = state->wrapper->addPunctuation(text);
    if (!result.success) {
      return false;
    }
    *outText = result.text;
  }
  return true;
}

extern "C" bool sherpaonnx_punct_online_has_instance(
    const std::string &instanceId) {
  auto state =
      sherpaonnx::punctuation::bridge::LookupOnlinePunctuation(instanceId);
  return state && state->isReady();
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
    // The codegen options struct only lives for the duration of this call, so
    // copy every field into an owned local before the block runs on another queue.
    NSString *initModeValue = options.initMode();
    NSString *modelType = options.modelType();
    id pathsRaw = options.modelPaths();
    NSString *modelDir = options.modelDir();
    const PunctuationInitScalars scalars = ParsePunctuationInitScalars(options);

    SherpaOnnxRunModelLifecycle(@"streamingPunctuation", ^{
  if (instanceId == nil || instanceId.length == 0) {
    reject(@"PUNCTUATION_INVALID_ARGUMENT", @"instanceId is required", nil);
    return;
  }

  NSString *initMode = initModeValue;
  if (initMode == nil || initMode.length == 0) {
    initMode = @"auto";
  }
  const bool isCustomInit = [initMode isEqualToString:@"custom"];

  @try {
    std::string cnnPath;
    std::string vocabPath;
    NSMutableArray *models = [NSMutableArray array];

    if (isCustomInit) {
      if (modelType == nil || modelType.length == 0 || [modelType isEqualToString:@"auto"]) {
        reject(kInitErr, @"modelType is required for initMode custom", nil);
        return;
      }
      NSString *req = [[modelType stringByTrimmingCharactersInSet:
          [NSCharacterSet whitespaceAndNewlineCharacterSet]] lowercaseString];
      if (![req isEqualToString:@"cnn_bilstm"]) {
        reject(kInitErr, @"Streaming punctuation requires cnn_bilstm", nil);
        return;
      }
      NSDictionary *pathsDict =
          [pathsRaw isKindOfClass:[NSDictionary class]] ? (NSDictionary *)pathsRaw : nil;
      if (pathsDict == nil || pathsDict.count == 0) {
        reject(kInitErr, @"modelPaths is required for initMode custom", nil);
        return;
      }

      sherpaonnx::PunctuationModelPaths paths;
      FillPunctuationModelPathsFromDict(pathsDict, paths);
      auto validation = sherpaonnx::ValidatePunctuationPaths(
          sherpaonnx::PunctuationModelKind::kCnnBilstm,
          paths,
          "custom");
      if (!validation.ok) {
        NSString *msg = validation.error.empty()
            ? @"Punctuation: custom path validation failed"
            : [NSString stringWithUTF8String:validation.error.c_str()];
        reject(kInitErr, msg, nil);
        return;
      }
      cnnPath = paths.cnn_bilstm;
      vocabPath = paths.bpe_vocab;
      [models addObject:@{@"type": @"cnn_bilstm", @"modelDir": @"custom"}];
    } else {
      if (modelDir == nil || modelDir.length == 0) {
        reject(kInitErr, @"modelDir is required for initMode auto", nil);
        return;
      }
      NSString *req = modelType == nil ? @"auto" : [[modelType stringByTrimmingCharactersInSet:
          [NSCharacterSet whitespaceAndNewlineCharacterSet]] lowercaseString];
      if (!([req isEqualToString:@"auto"] || [req isEqualToString:@"cnn_bilstm"])) {
        reject(kInitErr, @"Streaming punctuation requires cnn_bilstm or auto", nil);
        return;
      }

      std::string idStr = instanceId.UTF8String ?: "";
      std::string dirStr = modelDir.UTF8String ?: "";
      auto det = sherpaonnx::DetectPunctuationModel(
          std::optional<std::string>(dirStr),
          std::nullopt,
          "cnn_bilstm");
      if (!det.ok || det.selectedKind != sherpaonnx::PunctuationModelKind::kCnnBilstm || !det.isStreaming) {
        NSString *msg = det.error.empty()
            ? @"Punctuation: model is not a valid online CNN-BiLSTM layout"
            : [NSString stringWithUTF8String:det.error.c_str()];
        reject(kInitErr, msg, nil);
        return;
      }
      if (det.paths.cnn_bilstm.empty() || det.paths.bpe_vocab.empty()) {
        reject(kInitErr, @"Punctuation: missing cnn_bilstm or bpe.vocab path", nil);
        return;
      }
      cnnPath = det.paths.cnn_bilstm;
      vocabPath = det.paths.bpe_vocab;
      for (const auto &m : det.detectedModels) {
        [models addObject:@{
          @"type": [NSString stringWithUTF8String:m.type.c_str()] ?: @"",
          @"modelDir": [NSString stringWithUTF8String:m.modelDir.c_str()] ?: @""
        }];
      }
      (void)idStr;
    }

    if (cnnPath.empty() || vocabPath.empty()) {
      reject(kInitErr, @"Punctuation: missing cnn_bilstm or bpe.vocab path", nil);
      return;
    }

    std::string idStr = instanceId.UTF8String ?: "";
    auto wrapper = std::make_shared<sherpaonnx::OnlinePunctuationWrapper>();
    const auto init = wrapper->initialize(
        cnnPath, vocabPath, scalars.numThreads, scalars.provider, scalars.debug);
    if (!init.success) {
      NSLog(@"[SherpaOnnx:init] punctuation-online wrapper init failed: %s",
            init.error.c_str());
      NSString *msg = init.error.empty()
          ? @"OnlinePunctuationWrapper::initialize failed"
          : [NSString stringWithUTF8String:init.error.c_str()];
      if (init.outOfMemory) {
        SherpaRejectOutOfMemory(reject, kOomErr, msg, init.providerReport);
      } else {
        SherpaRejectInit(reject, kInitErr, msg, init.providerReport);
      }
      return;
    }
    auto state =
        std::make_shared<sherpaonnx::punctuation::bridge::OnlinePunctuationInstanceState>();
    state->wrapper = wrapper;
    sherpaonnx::punctuation::bridge::RemoveOnlinePunctuation(idStr);
    {
      std::lock_guard<std::mutex> lock(
          sherpaonnx::punctuation::bridge::g_punct_online_mutex);
      sherpaonnx::punctuation::bridge::g_punct_online_instances[idStr] = state;
    }
    NSLog(@"[SherpaOnnx:init] punctuation-online wrapper init ok");

    resolve(@{
      @"success": @YES,
      @"modelType": @"cnn_bilstm",
      @"detectedModels": models,
      @"executionProvider": SherpaExecutionProviderString(init.executionProvider),
      @"providerAttempts": SherpaProviderAttempts(init.providerReport),
    });
  } @catch (NSException *exception) {
    reject(kInitErr, [NSString stringWithFormat:@"Online punctuation init: %@", exception.reason], nil);
  } @catch (...) {
    reject(kInitErr, [NSString stringWithFormat:@"Online punctuation init: %@", @"unexpected native error"], nil);
  }
    });
}

- (void)processStreamingPunctuationChunk:(NSString *)instanceId
                                 text:(NSString *)text
               textInputNormalization:(NSString *)textInputNormalization
                              resolve:(RCTPromiseResolveBlock)resolve
                               reject:(RCTPromiseRejectBlock)reject
{
  auto state = sherpaonnx::punctuation::bridge::LookupOnlinePunctuation(
      instanceId.UTF8String ?: "");
  if (!state || !state->isReady()) {
    reject(kNotFound, @"Online punctuation instance not found", nil);
    return;
  }
  // Looked up above, on the module queue, so a destroy that follows this call cannot pull the
  // instance away; our reference keeps the engine alive during the run, which is off the module queue.
  SherpaOnnxRunInference(@"streamingPunctuation", instanceId, ^{
  const std::string mode = punct_text_input_normalization::resolve_mode(textInputNormalization, "lower");
  const std::string normalized =
      punct_text_input_normalization::normalize(text.UTF8String ?: "", mode);
  CFTimeInterval t0 = CFAbsoluteTimeGetCurrent();
  const auto result = state->wrapper->addPunctuation(normalized);
  if (!result.success) {
    NSString *msg = result.error.empty()
        ? @"Punctuation failed"
        : [NSString stringWithUTF8String:result.error.c_str()];
    SherpaRejectRun(reject, result.outOfMemory ? kOomErr : kPunctErr, result.errorCode, msg,
                    state->wrapper->executionProvider());
    return;
  }
  CFTimeInterval t1 = CFAbsoluteTimeGetCurrent();
  resolve(@{
    @"punctuatedText": [NSString stringWithUTF8String:result.text.c_str()] ?: @"",
    @"processingTimeMs": @((t1 - t0) * 1000.0),
  });
  });
}

- (void)destroyStreamingPunctuation:(NSString *)instanceId
                         resolve:(RCTPromiseResolveBlock)resolve
                          reject:(RCTPromiseRejectBlock)reject
{
    SherpaOnnxRunModelLifecycle(@"streamingPunctuation", ^{
  sherpaonnx::punctuation::bridge::RemoveOnlinePunctuation(
      instanceId.UTF8String ?: "");
  resolve(nil);
    });
}

- (void)startStreamingPunctuationPipeline:(NSString *)instanceId
                   inputBufferId:(NSString *)inputBufferId
                  outputBufferId:(NSString *)outputBufferId
               textInputNormalization:(NSString *)textInputNormalization
                         resolve:(RCTPromiseResolveBlock)resolve
                          reject:(RCTPromiseRejectBlock)reject
{
  SherpaOnnxRunPipelineStart(@"streamingPunctuation", @"PUNCTUATION_PIPELINE_FAILED", reject, ^{
  auto state = sherpaonnx::punctuation::bridge::LookupOnlinePunctuation(
      instanceId.UTF8String ?: "");
  if (!state || !state->isReady()) {
    reject(kNotFound, @"Online punctuation instance not found", nil);
    return;
  }
  auto engine = state->wrapper;

  // Buffers, in one shared check (lookup, state) that also opens the input segment cursor. It
  // holds no lock when it returns.
  const BufSpec specs[] = {
      {sobuf::BufKind::LiveText, sobuf::Role::In, sobuf::Need::Recording, {}, /*openCursor=*/true},
      {sobuf::BufKind::LiveText, sobuf::Role::Out, sobuf::Need::Recording},
  };
  const std::string ids[] = {inputBufferId.UTF8String ?: "", outputBufferId.UTF8String ?: ""};
  StartLease lease;
  if (SoRejectIfFailed(buf_acquire_start(so_start_codes::kPunctuation, specs, ids, 2, &lease),
                       reject)) {
    return;
  }

  const std::string instanceIdStr = instanceId.UTF8String ?: "";
  if (!StreamingPunctuationPipelines().stopActive(instanceIdStr)) {
    // The old pipeline still runs after the wait: do not run a second one on the same engine.
    reject(@"PUNCTUATION_PIPELINE_ALREADY_RUNNING",
           [NSString stringWithFormat:@"Punctuation pipeline already running for instance: %@ (the previous one did not stop in time)", instanceId],
           nil);
    return;
  }
  const std::string normalization =
      punct_text_input_normalization::resolve_mode(textInputNormalization, "lower");
  auto worker = std::make_shared<PunctuationPipelineWorker>(
      engine, lease.liveText(0), lease.cursor(0), lease.liveText(1), normalization);
  // The worker owns the cursor from here on (it releases it even if it never runs).
  lease.claimCursor(0);
  std::string pid = worker->pipelineId;
  {
    std::lock_guard<std::mutex> pipeLock(g_streaming_pipeline_mutex);
    g_streaming_pipelines[pid] = worker;
  }
  try {
    worker->start();
  } catch (...) {
    // A worker that did not start leaves no pipeline behind.
    std::lock_guard<std::mutex> pipeLock(g_streaming_pipeline_mutex);
    g_streaming_pipelines.erase(pid);
    throw;
  }
  so_start_streaming_pipeline_completion_watcher(self, pid, worker);
  StreamingPunctuationPipelines().track(instanceIdStr, pid);
  resolve(@{@"pipelineId": [NSString stringWithUTF8String:pid.c_str()] ?: @""});
  });
}

@end
