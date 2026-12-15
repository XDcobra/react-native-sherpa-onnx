/**
 * SherpaOnnx+STT.mm
 *
 * Purpose: STT (speech-to-text) TurboModule methods: initializeStt, releaseStt, runStt, and related.
 * Uses sherpa-onnx-stt-wrapper for native recognition and sherpa-onnx-model-detect for model detection.
 */

#import "../../SherpaOnnx.h"
#import "../../lifecycle/SherpaOnnxPipelineControlQueue.h"
#import "../../lifecycle/SherpaOnnxModelLifecycleQueue.h"
#import "../../lifecycle/SherpaOnnxInferenceQueue.h"
#include "AudioRegistry.h"
#include "LiveStartCodes.h"
#include "OfflineRunCodes.h"
#include "SoReject.h"
#include "SoOptionMap.h"
#include "../../livePipeline/SoInstancePipelines.h"
#include "SegmentRegistry.h"
#include "TextRegistry.h"
#import <React/RCTLog.h>

#include "../../pipeline/bridge/SherpaOnnx+StreamingPipelineCompletion.h"
#include "../../pipeline/core/SherpaOnnx+StreamingPipeline.h"
#include "../pipeline/SttOfflineLivePipelineWorker.h"
#include "sherpa-onnx-stt-engine-wrapper.h"
#include "sherpa-onnx-stt-init.h"
#include "sherpa-onnx-stt-model-options.h"
#include "init/SoEngineRegistry.h"
#include "sherpa-onnx-stt-native-guard.h"
#include "../../detect/native/sherpa-onnx-paths-dict-bridge.h"
#include "../../detect/native/sherpa-onnx-public-language-row-bridge.h"
#include "sherpa-onnx-model-detect.h"
#include "sherpa-onnx-model-path-fill.h"
#include "sherpa-onnx/c-api/cxx-api.h"
#include <atomic>
#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <new>
#include <string>
#include <unordered_map>
#include <vector>
#import "../../provider/SherpaProviderErrors.h"
#include "SoObjC.h"

// ==================== Error Code Constants ====================
// The init and instance codes (invalid option, init failed, out of memory, provider failed,
// instance busy, instance not found) come from the shared C++ code row (kSttCodes); only the
// codes of the run and buffer paths are written here.
static NSString *const kSttErrTranscribeFailed = @"STT_TRANSCRIBE_FAILED";
static NSString *const kSttErrConfigFailed = @"STT_CONFIG_FAILED";
static NSString *const kSttErrBufferNotFound = @"STT_BUFFER_NOT_FOUND";
static NSString *const kSttErrAlreadyPopulated = @"TEXT_ALREADY_POPULATED";
static NSString *const kSttErrOfflineOom = @"STT_OUT_OF_MEMORY";
static NSString *const kSttErrDestroyFailed = @"STT_DESTROY_FAILED";
static NSString *const kSttOfflineOomMessage =
    @"Not enough memory for offline speech-to-text. Please use a streaming mode for large inputs. "
    @"Alternatively, use the segmentation engine to process smaller segments with offline models "
    @"(see docs/segmentation-engine.md).";

// ==================== Engines ====================
namespace {
// Instance id -> engine, with leases (common/init/SoEngineRegistry.h): every use below holds a
// lease while it touches the engine; an offline run and a live pipeline hold one for the run.
sherpaonnx::SoEngineRegistry<sherpaonnx::SttWrapper> g_stt_engines;
using SttLease = sherpaonnx::SoEngineLease<sherpaonnx::SttWrapper>;

std::string SttInstanceIdOf(NSString *instanceId) {
  return instanceId != nil ? std::string([instanceId UTF8String] ?: "") : std::string();
}

/** Rejects with the code of `error` (the STT code row of the shared C++). */
void RejectStt(RCTPromiseRejectBlock reject, const sherpaonnx::SoInitError &error) {
  reject([NSString stringWithUTF8String:sherpaonnx::kSttCodes.codeFor(error.kind)],
         [NSString stringWithUTF8String:error.message.c_str()], nil);
}

/** The lease of `iid`, or none after rejecting STT_INVALID_ARGUMENT / STT_INSTANCE_NOT_FOUND. */
SttLease AcquireSttOrReject(const std::string &iid, RCTPromiseRejectBlock reject) {
  sherpaonnx::SoRegistryStatus status = sherpaonnx::SoRegistryStatus::kOk;
  SttLease lease = g_stt_engines.acquire(iid, &status);
  if (!lease) RejectStt(reject, sherpaonnx::SoRegistryError(status, "STT", iid));
  return lease;
}
}  // namespace

namespace {
/** Busy policy: STT runs one live pipeline per instance; a second start while it runs is refused (after its buffer check). */
SoInstancePipelines &SttOfflineLivePipelines() {
  static SoInstancePipelines pipelines;
  return pipelines;
}
}  // namespace

@implementation SherpaOnnx (STT)

- (void)initializeStt:(NSString *)instanceId
              options:(JS::NativeSherpaOnnx::SttInitBridgeOptions &)options
              resolve:(RCTPromiseResolveBlock)resolve
               reject:(RCTPromiseRejectBlock)reject
{
  reject = SherpaInitReject(reject);
  const std::string iid = SttInstanceIdOf(instanceId);
  if (const sherpaonnx::SoInitError invalid = sherpaonnx::SoCheckInstanceId(iid); invalid.failed()) {
    SherpaRejectInitFailure(reject, sherpaonnx::kSttCodes.codeFor(invalid.kind), invalid.message, "");
    return;
  }
  // The codegen options struct only lives for the duration of this call, so it is converted into
  // owned typed maps here, before the block runs on another queue. A converter only: the keys are
  // the public option names (the envelope plus the rows of stt/sherpa-onnx-stt-init.h, guarded by
  // jest against the codegen spec); an option the caller did not set is not in the map.
  sherpaonnx::OptionMap optionMap;
  const auto putString = [&](const char *key, NSString *value) {
    if (value != nil) optionMap[key] = sherpaonnx::OptionValue::String([value UTF8String]);
  };
  const auto putNumber = [&](const char *key, std::optional<double> value) {
    if (value.has_value()) optionMap[key] = sherpaonnx::OptionValue::Number(*value);
  };
  putString("initMode", options.initMode());
  putString("modelDir", options.modelDir());
  putString("modelType", options.modelType());
  putString("quantization", options.quantization());
  if (const auto debug = options.debug(); debug.has_value()) {
    optionMap["debug"] = sherpaonnx::OptionValue::Bool(*debug);
  }
  putNumber("hotwordsScore", options.hotwordsScore());
  putNumber("numThreads", options.numThreads());
  putString("provider", options.provider());
  putNumber("dither", options.dither());
  putString("hotwordsFile", options.hotwordsFile());
  putString("ruleFsts", options.ruleFsts());
  putString("ruleFars", options.ruleFars());
  putString("modelingUnit", options.modelingUnit());
  putString("bpeVocab", options.bpeVocab());
  const auto rejectInvalid = [&](const std::string &message) {
    SherpaRejectInitFailure(reject, sherpaonnx::kSttCodes.codeFor(sherpaonnx::SoInitErrorKind::kInvalidOption),
                            message, "");
  };
  sherpaonnx::OptionMap pathMap;
  std::string pathError;
  id pathsRaw = options.modelPaths();
  if ([pathsRaw isKindOfClass:[NSDictionary class]] &&
      !SoOptionMapFromDictionary((NSDictionary *)pathsRaw, &pathMap, &pathError)) {
    rejectInvalid("modelPaths: " + pathError);
    return;
  }
  // The model-specific blocks go through the shared typed parse (same as Android); an empty
  // block is an absent one, and only the block of the loaded model type is applied in C++.
  sherpaonnx::SttModelOptionBlocks optionBlocks;
  id modelOptionsRaw = options.modelOptions();
  if ([modelOptionsRaw isKindOfClass:[NSDictionary class]]) {
    NSDictionary *blocksDict = (NSDictionary *)modelOptionsRaw;
    struct BlockRef { NSString *name; sherpaonnx::OptionMap *map; };
    const BlockRef blockRefs[] = {
        {@"whisper", &optionBlocks.whisper},
        {@"senseVoice", &optionBlocks.senseVoice},
        {@"canary", &optionBlocks.canary},
        {@"funasrNano", &optionBlocks.funasrNano},
        {@"qwen3Asr", &optionBlocks.qwen3Asr},
        {@"cohereTranscribe", &optionBlocks.cohereTranscribe},
    };
    for (const BlockRef &ref : blockRefs) {
      id block = blocksDict[ref.name];
      if (![block isKindOfClass:[NSDictionary class]]) continue;
      std::string blockError;
      if (!SoOptionMapFromDictionary((NSDictionary *)block, ref.map, &blockError)) {
        // Like the Android reader: the error names its block.
        rejectInvalid(std::string("modelOptions.") + [ref.name UTF8String] + ": " + blockError);
        return;
      }
    }
  }

  SherpaOnnxRunModelLifecycle(@"stt", ^{
  // Resolved first (a failure leaves the old engine untouched); then the registry re-inits the id:
  // busy check, close, stop the live pipeline, drain, release, load (common/init/SoEngineRegistry.h).
  sherpaonnx::SttEngineConfig config;
  sherpaonnx::SoInitError error = sherpaonnx::ResolveSttInit(optionMap, pathMap, optionBlocks, &config);
  sherpaonnx::SttInitializeResult load;
  if (!error.failed()) {
    @try {
      const sherpaonnx::SoRegistryStatus status = g_stt_engines.reinit(
          iid,
          [&](sherpaonnx::SttWrapper &engine) {
            load = engine.initialize(config);
            return load.success;
          },
          [&] { SttOfflineLivePipelines().stopActive(iid); });
      error = sherpaonnx::SoRegistryError(status, "STT", iid, sherpaonnx::SttLoadError(load));
    } @catch (NSException *exception) {
      error = sherpaonnx::SoInitError::Of(sherpaonnx::SoInitErrorKind::kLoad, "",
                                          std::string("Exception during initialization: ") +
                                              [(exception.reason ?: @"") UTF8String]);
    }
  }
  if (error.failed()) {
    NSLog(@"STT init failed: %s", error.message.c_str());
    SherpaRejectInitFailure(reject, sherpaonnx::kSttCodes.codeFor(error.kind), error.message, load.providerReport);
    return;
  }
  RCTLogInfo(@"Sherpa-onnx initialized successfully");
  NSMutableDictionary *resultDict = [NSMutableDictionary dictionary];
  resultDict[@"success"] = @YES;
  NSMutableArray *detectedModelsArray = [NSMutableArray array];
  for (const auto &model : load.detectedModels) {
    [detectedModelsArray addObject:@{
      @"type": [NSString stringWithUTF8String:model.type.c_str()] ?: @"",
      @"modelDir": [NSString stringWithUTF8String:model.modelDir.c_str()] ?: @"",
    }];
  }
  resultDict[@"detectedModels"] = detectedModelsArray;
  if (!load.modelType.empty()) {
    resultDict[@"modelType"] = [NSString stringWithUTF8String:load.modelType.c_str()];
  }
  if (!load.decodingMethod.empty()) {
    resultDict[@"decodingMethod"] = [NSString stringWithUTF8String:load.decodingMethod.c_str()];
  }
  resultDict[@"executionProvider"] = SherpaExecutionProviderString(load.executionProvider);
  resultDict[@"providerAttempts"] = SherpaProviderAttempts(load.providerReport);
  resolve(resultDict);
  });
}

- (void)detectSttModel:(NSString *)modelDir
            assetName:(NSString * _Nullable)assetName
            modelType:(NSString * _Nullable)modelType
         quantization:(NSString * _Nullable)quantization
                debug:(NSNumber *)debug
              resolve:(RCTPromiseResolveBlock)resolve
               reject:(RCTPromiseRejectBlock)reject
{
  SherpaOnnxRunDetect( ^{
    RCTLogInfo(@"Detecting STT model: modelDir=%@ assetName=%@", modelDir, assetName);
    @try {
        std::optional<std::string> modelDirOpt = std::nullopt;
        if (modelDir != nil && [modelDir length] > 0) {
            modelDirOpt = std::string([modelDir UTF8String]);
        }
        std::optional<std::string> assetNameOpt = std::nullopt;
        if (assetName != nil && [assetName length] > 0) {
            assetNameOpt = std::string([assetName UTF8String]);
        }
        const std::string quantStr =
            (quantization != nil && [quantization length] > 0) ? [quantization UTF8String] : "";
        const std::string modelTypeStr =
            (modelType != nil && [modelType length] > 0) ? [modelType UTF8String] : "auto";
        const bool debugVal = (debug != nil && [debug boolValue]);
        sherpaonnx::SttDetectResult result =
            sherpaonnx::DetectSttModel(modelDirOpt, assetNameOpt, modelTypeStr, quantStr, debugVal);

        NSMutableDictionary *resultDict = [NSMutableDictionary dictionary];
        resultDict[@"success"] = @(result.ok);
        resultDict[@"isStreaming"] = @(result.isStreaming);
        resultDict[@"isHardwareSpecificUnsupported"] = @(result.isHardwareSpecificUnsupported);
        if (!result.error.empty()) {
            resultDict[@"error"] = [NSString stringWithUTF8String:result.error.c_str()];
        }
        NSMutableArray *detectedModelsArray = [NSMutableArray array];
        for (const auto& model : result.detectedModels) {
            NSMutableDictionary *modelDict = [NSMutableDictionary dictionary];
            modelDict[@"type"] = [NSString stringWithUTF8String:model.type.c_str()];
            modelDict[@"modelDir"] = [NSString stringWithUTF8String:model.modelDir.c_str()];
            [detectedModelsArray addObject:modelDict];
        }
        resultDict[@"detectedModels"] = detectedModelsArray;
        resultDict[@"modelType"] = @(sherpaonnx::SttModelKindToString(result.selectedKind));
        if (!result.derivedLanguages.empty()) {
            resultDict[@"languages"] =
                sherpaonnx::detect::bridge::PublicLanguageRowsToNSArray(result.derivedLanguages);
        }
        if (!result.quantization.empty()) {
            resultDict[@"quantization"] = [NSString stringWithUTF8String:result.quantization.c_str()];
        }
        if (!result.detectionSources.empty()) {
            NSMutableArray *sources = [NSMutableArray array];
            for (const auto s : result.detectionSources) {
                [sources addObject:[NSString stringWithUTF8String:sherpaonnx::DetectionSourceToLiteral(s)]];
            }
            resultDict[@"detectionSources"] = sources;
        }
        if (NSDictionary *paths = sherpaonnx::detect::bridge::PathsMapToNSDictionary(
                sherpaonnx::SttModelPathsToStringMap(result.paths))) {
            resultDict[@"paths"] = paths;
        }
        resolve(resultDict);
    } @catch (NSException *exception) {
        NSString *errorMsg = [NSString stringWithFormat:@"STT model detection failed: %@", exception.reason];
        NSLog(@"%@", errorMsg);
        reject(@"STT_DETECT_FAILED", errorMsg, nil);
    } @catch (...) {
        NSString *errorMsg = [NSString stringWithFormat:@"STT model detection failed: %@", @"unexpected native error"];
        NSLog(@"%@", errorMsg);
        reject(@"STT_DETECT_FAILED", errorMsg, nil);
    }
  });
}

- (void)setSttConfig:(NSString *)instanceId
             options:(NSDictionary *)options
              resolve:(RCTPromiseResolveBlock)resolve
               reject:(RCTPromiseRejectBlock)reject
{
    // Leased here, on the module queue, in call order: a re-init or destroy that follows waits for
    // the config change (or answers busy), so the change below keeps its engine. Same per-instance
    // queue as transcribe, so a config change never overlaps a run.
    SttLease lease = AcquireSttOrReject(SttInstanceIdOf(instanceId), reject);
    if (!lease) return;
    // The same scalar rules as the init rows (the shared ResolveSttSetConfig): invalid values
    // reject here, before anything is applied.
    sherpaonnx::OptionMap optionMap;
    std::string convertError;
    sherpaonnx::SttRuntimeConfigOptions opts;
    sherpaonnx::SoInitError invalid;
    if ([options isKindOfClass:[NSDictionary class]] &&
        !SoOptionMapFromDictionary(options, &optionMap, &convertError)) {
        invalid = sherpaonnx::SoInitError::Invalid("options", convertError);
    } else {
        invalid = sherpaonnx::ResolveSttSetConfig(optionMap, &opts);
    }
    if (invalid.failed()) {
        RejectStt(reject, invalid);
        return;
    }
    auto engine = std::make_shared<SttLease>(std::move(lease));
    SherpaOnnxRunInference(@"stt", instanceId, ^{
    @try {
        try {
            (*engine)->setConfig(opts);
            resolve(nil);
        } catch (const std::exception& e) {
            NSString *reason = e.what() ? [NSString stringWithUTF8String:e.what()] : @"Unknown error";
            NSLog(@"setSttConfig: %@", reason);
            reject(kSttErrConfigFailed, reason, nil);
        }
    } @catch (NSException *exception) {
        NSString *errorMsg = [NSString stringWithFormat:@"Exception in setSttConfig: %@", exception.reason ?: @""];
        NSLog(@"%@", errorMsg);
        reject(kSttErrConfigFailed, errorMsg, nil);
    } @catch (...) {
        NSString *errorMsg = [NSString stringWithFormat:@"Exception in setSttConfig: %@", @"unexpected native error" ?: @""];
        NSLog(@"%@", errorMsg);
        reject(kSttErrConfigFailed, errorMsg, nil);
    }
    });
}

- (void)startSttOfflineLivePipeline:(NSString *)instanceId
                  audioInLiveBufferId:(NSString *)audioInLiveBufferId
                 textOutLiveBufferId:(NSString *)textOutLiveBufferId
                             options:(JS::NativeSherpaOnnx::SpecStartSttOfflineLivePipelineOptions &)options
                             resolve:(RCTPromiseResolveBlock)resolve
                              reject:(RCTPromiseRejectBlock)reject
{
  // The codegen options struct only lives for the duration of this call, so
  // copy every field into an owned local before the block runs on another queue.
  NSString *attachedSegmentationEngineId = options.attachedSegmentationEngineId();
  NSString *segmentLiveBufferId = options.segmentLiveBufferId();

  SherpaOnnxRunPipelineStart(@"stt", @"STT_TRANSCRIBE_FAILED", reject, ^{
    // The instance first (blank id, no usable engine), leased for the whole run of the pipeline.
    const std::string instanceIdStr = SttInstanceIdOf(instanceId);
    // Reserved before any lease: a destroy or re-create that runs from here on revokes the start,
    // so it can never miss the pipeline (common/SoStartReservations.h).
    auto reservation = SttOfflineLivePipelines().reserve(instanceIdStr);
    SttLease engine = AcquireSttOrReject(instanceIdStr, reject);
    if (!engine) return;

    if (attachedSegmentationEngineId == nil || [attachedSegmentationEngineId length] == 0) {
        reject(@"PIPELINE_OFFLINE_SEGMENTATION_REQUIRED", @"PIPELINE_OFFLINE_SEGMENTATION_REQUIRED: options.attachedSegmentationEngineId is required", nil);
        return;
    }

    if (segmentLiveBufferId == nil || [segmentLiveBufferId length] == 0) {
        reject(@"PIPELINE_OFFLINE_SEGMENTATION_REQUIRED", @"PIPELINE_OFFLINE_SEGMENTATION_REQUIRED: options.segmentLiveBufferId is required", nil);
        return;
    }

    std::string audioInIdStr = (audioInLiveBufferId ? [audioInLiveBufferId UTF8String] : "");
    std::string textOutIdStr = (textOutLiveBufferId ? [textOutLiveBufferId UTF8String] : "");
    std::string attachedEngineIdStr = [attachedSegmentationEngineId UTF8String];
    std::string segmentBufferIdStr = [segmentLiveBufferId UTF8String];

    // Buffers, in one shared check (lookup, moved, kind, state; no cursor: the worker reads
    // committed segments). In-roles first: audio in, segment in, text out.
    const BufSpec specs[] = {
        {sobuf::BufKind::LiveAudio, sobuf::Role::In, sobuf::Need::Recording},
        {sobuf::BufKind::LiveSeg, sobuf::Role::In, sobuf::Need::Any},
        {sobuf::BufKind::LiveText, sobuf::Role::Out, sobuf::Need::Recording},
    };
    const std::string ids[] = {audioInIdStr, segmentBufferIdStr, textOutIdStr};
    StartLease lease;
    if (SoRejectIfFailed(buf_acquire_start(so_start_codes::kStt, specs, ids, 3, &lease),
                         reject)) {
        return;
    }

    // Busy, after the buffers: the reject runs with no lock held.
    if (SttOfflineLivePipelines().isRunning(instanceIdStr)) {
        reject(@"STT_PIPELINE_ALREADY_RUNNING",
               [NSString stringWithFormat:@"STT pipeline already running for instance: %@", instanceId],
               nil);
        return;
    }

    try {
        std::string pipelineId = std::string("stt_offline_live_") +
          std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());

        auto worker = std::make_shared<SttOfflineLivePipelineWorker>(
            pipelineId,
            attachedEngineIdStr,
            lease.liveAudio(0),
            segmentBufferIdStr,
            lease.liveText(2),
            std::move(engine)
        );

        // A start() that throws leaves no registered pipeline behind.
        so_register_and_start_streaming_pipeline(self, pipelineId, worker);
        if (!reservation.commit(pipelineId)) {
            // A destroy or re-create of the id ran since the start began and may have missed the worker.
            so_stop_pipeline_for_replace(pipelineId, worker);
            RejectStt(reject, sherpaonnx::SoRegistryError(sherpaonnx::SoRegistryStatus::kNotFound, "STT", instanceIdStr));
            return;
        }

        resolve(@{ @"pipelineId": [NSString stringWithUTF8String:pipelineId.c_str()] ?: @"" });
    } catch (const std::bad_alloc&) {
        reject(kSttErrOfflineOom, kSttOfflineOomMessage, nil);
    } catch (const std::exception &e) {
        // An allocation failure ONNX Runtime caught and rethrew as text is out of memory too.
        if (sherpaonnx::IsOutOfMemory(e)) {
            reject(kSttErrOfflineOom, kSttOfflineOomMessage, nil);
            return;
        }
        NSString *msg = [NSString stringWithUTF8String:e.what()] ?: @"Failed to start live offline STT pipeline";
        reject(kSttErrTranscribeFailed, msg, nil);
    } catch (...) {
        reject(kSttErrTranscribeFailed, @"Failed to start live offline STT pipeline", nil);
    }
  });
}

- (void)destroyStt:(NSString *)instanceId
          resolve:(RCTPromiseResolveBlock)resolve
           reject:(RCTPromiseRejectBlock)reject
{
    SherpaOnnxRunModelLifecycle(@"stt", ^{
    const std::string iid = SttInstanceIdOf(instanceId);
    @try {
        // Deferred-free: the id is gone at once (no new use), its live pipeline is stopped, and the
        // engine is released when its last running use ends. Never waits, never busy; an
        // uninitialized id is dropped too, an unknown one is a no-op.
        const sherpaonnx::SoRegistryStatus status =
            g_stt_engines.remove(iid, [&] { SttOfflineLivePipelines().stopActive(iid); });
        if (status == sherpaonnx::SoRegistryStatus::kOk || status == sherpaonnx::SoRegistryStatus::kNotFound) {
            RCTLogInfo(@"STT instance %@ released", instanceId);
            resolve(nil);
            return;
        }
        RejectStt(reject, sherpaonnx::SoRegistryError(status, "STT", iid));
    } @catch (NSException *exception) {
        NSString *errorMsg = [NSString stringWithFormat:@"Exception during cleanup: %@", exception.reason];
        NSLog(@"%@", errorMsg);
        reject(kSttErrDestroyFailed, errorMsg, nil);
    } @catch (...) {
        NSString *errorMsg = [NSString stringWithFormat:@"Exception during cleanup: %@", @"unexpected native error"];
        NSLog(@"%@", errorMsg);
        reject(kSttErrDestroyFailed, errorMsg, nil);
    }
    });
}

// ==================== Transcribe ====================

- (void)transcribe:(NSString *)instanceId
          bufferId:(NSString *)bufferId
   textOutBufferId:(NSString *)textOutBufferId
           resolve:(RCTPromiseResolveBlock)resolve
            reject:(RCTPromiseRejectBlock)reject
{
    // Leased here, on the module queue, in call order: a re-init or destroy that follows waits for
    // the run (or answers busy), so the run below, off the module queue, keeps its engine. The run
    // is one per instance at a time.
    SttLease lease = AcquireSttOrReject(SttInstanceIdOf(instanceId), reject);
    if (!lease) return;
    std::string bufferIdStr = [bufferId UTF8String];
    std::string textOutIdStr = [textOutBufferId UTF8String];
    auto engine = std::make_shared<SttLease>(std::move(lease));
    SherpaOnnxRunInference(@"stt", instanceId, ^{
    sherpaonnx::SttWrapper &wrapperRef = **engine;

    // Buffers in order (as on Android): the audio input first (one shared check: kind,
    // existence, not empty), then the text output.
    PaOfflineSampleView pcmView;
    if (SoRejectIfFailed(so_acquire_offline_input(so_offline_run::kStt, bufferIdStr, -1, -1, &pcmView),
                         reject)) {
        return;
    }

    {
        auto textOut = txt_get_offline_entry(textOutIdStr);
        if (textOut == nullptr) {
            reject(kSttErrBufferNotFound,
                   [NSString stringWithFormat:@"Offline text buffer not found: %@", textOutBufferId], nil);
            return;
        }
        bool alreadyPopulated = false;
        {
            std::lock_guard<std::mutex> populateLock(textOut->populateMutex);
            alreadyPopulated = textOut->populated;
        }
        if (alreadyPopulated) {
            reject(kSttErrAlreadyPopulated,
                   [NSString stringWithFormat:@"Text buffer already populated: %@", textOutBufferId], nil);
            return;
        }
    }

    try {
        sherpaonnx::SttRecognitionResult result = wrapperRef.transcribeSamples(
            pcmView.data, static_cast<int32_t>(pcmView.count), static_cast<int32_t>(pcmView.sampleRate));
        std::string populateError;
        if (!txt_populate_offline_if_empty(
              textOutIdStr,
              result.text,
              result.tokens,
              result.timestampsUs,
              result.durationsUs,
              result.lang,
              result.emotion,
              result.event,
              &populateError)) {
            reject(kSttErrAlreadyPopulated, @"Text buffer already populated", nil);
            return;
        }
        resolve(nil);
    } catch (const std::bad_alloc&) {
        reject(kSttErrOfflineOom, kSttOfflineOomMessage, nil);
    } catch (const std::exception& e) {
        if (sherpaonnx::IsOutOfMemory(e)) {
            reject(kSttErrOfflineOom, kSttOfflineOomMessage, nil);
            return;
        }
        NSString *errorMsg = e.what() ? [NSString stringWithUTF8String:e.what()] : @"Recognition failed.";
        if (!errorMsg) errorMsg = @"Recognition failed.";
        // An engine run that failed off cpu: STT_PROVIDER_FAILED (the wrapper names it).
        SherpaRejectNativeException(reject, kSttErrTranscribeFailed, errorMsg,
                                    wrapperRef.executionProvider());
    } catch (...) {
        reject(kSttErrTranscribeFailed, @"Unknown error during buffer transcription", nil);
    }
    });
}

@end
