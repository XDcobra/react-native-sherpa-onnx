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
#include "OfflineAudioViewError.h"
#include "SoReject.h"
#include "../../livePipeline/SoInstancePipelines.h"
#include "SegmentRegistry.h"
#include "TextRegistry.h"
#import <React/RCTLog.h>

#include "../../pipeline/bridge/SherpaOnnx+StreamingPipelineCompletion.h"
#include "../../pipeline/core/SherpaOnnx+StreamingPipeline.h"
#include "../pipeline/SttOfflineLivePipelineWorker.h"
#include "sherpa-onnx-stt-engine-wrapper.h"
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

// ==================== Error Code Constants ====================
static NSString *const kSttErrInvalidArgument = @"STT_INVALID_ARGUMENT";
static NSString *const kSttErrInitFailed = @"STT_INIT_FAILED";
static NSString *const kSttErrTranscribeFailed = @"STT_TRANSCRIBE_FAILED";
static NSString *const kSttErrConfigFailed = @"STT_CONFIG_FAILED";
static NSString *const kSttErrInstanceNotFound = @"STT_INSTANCE_NOT_FOUND";
static NSString *const kSttErrBufferNotFound = @"STT_BUFFER_NOT_FOUND";
static NSString *const kSttErrBufferKindMismatch = @"STT_BUFFER_KIND_MISMATCH";
static NSString *const kSttErrBufferEmpty = @"STT_BUFFER_EMPTY";
static NSString *const kSttErrAlreadyPopulated = @"TEXT_ALREADY_POPULATED";
static NSString *const kSttErrOfflineOom = @"STT_OUT_OF_MEMORY";
static NSString *const kSttErrInternalError = @"STT_INTERNAL_ERROR";
static NSString *const kSttOfflineOomMessage =
    @"Not enough memory for offline speech-to-text. Please use a streaming mode for large inputs. "
    @"Alternatively, use the segmentation engine to process smaller segments with offline models "
    @"(see docs/segmentation-engine.md).";

// ==================== Instance State ====================
struct SttInstanceState {
    std::shared_ptr<sherpaonnx::SttWrapper> wrapper;
};

static std::unordered_map<std::string, std::unique_ptr<SttInstanceState>> g_stt_instances;
static std::mutex g_stt_mutex;

static NSString *sttModelKindToNSString(sherpaonnx::SttModelKind kind) {
    using K = sherpaonnx::SttModelKind;
    switch (kind) {
        case K::kTransducer: return @"transducer";
        case K::kNemoTransducer: return @"nemo_transducer";
        case K::kParaformer: return @"paraformer";
        case K::kNemoCtc: return @"nemo_ctc";
        case K::kWenetCtc: return @"wenet_ctc";
        case K::kSenseVoice: return @"sense_voice";
        case K::kZipformerCtc: return @"zipformer_ctc";
        case K::kWhisper: return @"whisper";
        case K::kFunAsrNano: return @"funasr_nano";
        case K::kQwen3Asr: return @"qwen3_asr";
        case K::kCohereTranscribe: return @"cohere_transcribe";
        case K::kFireRedAsr: return @"fire_red_asr";
        case K::kMoonshine: return @"moonshine";
        case K::kMoonshineV2: return @"moonshine_v2";
        case K::kDolphin: return @"dolphin";
        case K::kCanary: return @"canary";
        case K::kOmnilingual: return @"omnilingual";
        case K::kMedAsr: return @"medasr";
        case K::kTeleSpeechCtc: return @"telespeech_ctc";
        default: return @"unknown";
    }
}

static void FillSttModelPathsFromDict(
    NSDictionary *dict,
    sherpaonnx::SttModelPaths &paths
) {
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
    sherpaonnx::FillSttModelPathsFromStringMap(pathMap, paths);
}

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
    // The codegen options struct only lives for the duration of this call, so
    // copy every field into an owned local before the block runs on another queue.
    NSString *initModeRaw = options.initMode();
    NSString *modelType = options.modelType();
    auto debug = options.debug();
    NSString *hotwordsFile = options.hotwordsFile();
    auto hotwordsScore = options.hotwordsScore();
    auto numThreads = options.numThreads();
    NSString *provider = options.provider();
    NSString *ruleFsts = options.ruleFsts();
    NSString *ruleFars = options.ruleFars();
    auto dither = options.dither();
    id modelOptionsRaw = options.modelOptions();
    NSString *modelDir = options.modelDir();
    NSString *quantization = options.quantization();
    NSString *modelingUnit = options.modelingUnit();
    NSString *bpeVocab = options.bpeVocab();
    id pathsRaw = options.modelPaths();

    SherpaOnnxRunModelLifecycle(@"stt", ^{
    if (instanceId == nil || [instanceId length] == 0) {
        reject(@"STT_INVALID_ARGUMENT", @"instanceId is required", nil);
        return;
    }

    NSString *initMode = initModeRaw;
    if (initMode == nil || [initMode length] == 0) {
        initMode = @"auto";
    }

    NSDictionary *modelOptions =
        [modelOptionsRaw isKindOfClass:[NSDictionary class]] ? (NSDictionary *)modelOptionsRaw : nil;
    std::string instanceIdStr = [instanceId UTF8String];

    const bool isCustomInit = initMode.length > 0 && [initMode isEqualToString:@"custom"];
    if (!isCustomInit && (modelDir == nil || [modelDir length] == 0)) {
        reject(kSttErrInitFailed, @"modelDir is required for initMode auto", nil);
        return;
    }
    if (isCustomInit && (modelType == nil || [modelType length] == 0)) {
        reject(kSttErrInitFailed, @"modelType is required for initMode custom", nil);
        return;
    }

    RCTLogInfo(@"Initializing STT instance %@ initMode=%@ modelDir=%@", instanceId, initMode, modelDir);

    @try {
        // The model load below takes seconds; g_stt_mutex is held only for the swap after it,
        // so other instances (and isInitialized checks) stay reachable. The new engine is
        // built on its own wrapper and replaces the instance's previous one when it is done.
        auto wrapper = std::make_shared<sherpaonnx::SttWrapper>();

        std::string modelDirStr = modelDir != nil ? [modelDir UTF8String] : "";

        std::string quantizationStr = "";
        if (!isCustomInit) {
            if (quantization != nil && [quantization length] > 0) {
                quantizationStr = [quantization UTF8String];
            }
        }

        std::optional<std::string> modelTypeOpt = std::nullopt;
        if (modelType != nil && [modelType length] > 0) {
            modelTypeOpt = [modelType UTF8String];
        }

        bool debugVal = debug.has_value() && debug.value();

        std::optional<std::string> hotwordsFileOpt = std::nullopt;
        if (hotwordsFile != nil && [hotwordsFile length] > 0) {
            hotwordsFileOpt = [hotwordsFile UTF8String];
        }

        std::optional<float> hotwordsScoreOpt = std::nullopt;
        if (hotwordsScore.has_value()) {
            hotwordsScoreOpt = (float)hotwordsScore.value();
        }

        std::optional<int32_t> numThreadsOpt = std::nullopt;
        if (numThreads.has_value()) {
            numThreadsOpt = (int32_t)numThreads.value();
        }

        std::optional<std::string> providerOpt = std::nullopt;
        if (provider != nil && [provider length] > 0) {
            providerOpt = [provider UTF8String];
        }

        std::optional<std::string> ruleFstsOpt = std::nullopt;
        if (ruleFsts != nil && [ruleFsts length] > 0) {
            ruleFstsOpt = [ruleFsts UTF8String];
        }

        std::optional<std::string> ruleFarsOpt = std::nullopt;
        if (ruleFars != nil && [ruleFars length] > 0) {
            ruleFarsOpt = [ruleFars UTF8String];
        }

        std::optional<float> ditherOpt = std::nullopt;
        if (dither.has_value()) {
            ditherOpt = (float)dither.value();
        }

        std::optional<std::string> modelingUnitOpt = std::nullopt;
        if (modelingUnit != nil && [modelingUnit length] > 0) {
            modelingUnitOpt = [modelingUnit UTF8String];
        }

        std::optional<std::string> bpeVocabOpt = std::nullopt;
        if (bpeVocab != nil && [bpeVocab length] > 0) {
            bpeVocabOpt = [bpeVocab UTF8String];
        }

        // Parse model-specific options (only the block for the loaded model type is applied in C++).
        sherpaonnx::SttWhisperOptions whisperOpts;
        sherpaonnx::SttSenseVoiceOptions senseVoiceOpts;
        sherpaonnx::SttCanaryOptions canaryOpts;
        sherpaonnx::SttFunAsrNanoOptions funasrNanoOpts;
        sherpaonnx::SttQwen3AsrOptions qwen3AsrOpts;
        sherpaonnx::SttCohereTranscribeOptions cohereTranscribeOpts;
        const sherpaonnx::SttWhisperOptions *whisperOptsPtr = nullptr;
        const sherpaonnx::SttSenseVoiceOptions *senseVoiceOptsPtr = nullptr;
        const sherpaonnx::SttCanaryOptions *canaryOptsPtr = nullptr;
        const sherpaonnx::SttFunAsrNanoOptions *funasrNanoOptsPtr = nullptr;
        const sherpaonnx::SttQwen3AsrOptions *qwen3AsrOptsPtr = nullptr;
        const sherpaonnx::SttCohereTranscribeOptions *cohereTranscribeOptsPtr = nullptr;
        if (modelOptions != nil && [modelOptions isKindOfClass:[NSDictionary class]]) {
            NSDictionary *w = modelOptions[@"whisper"];
            if ([w isKindOfClass:[NSDictionary class]]) {
                if (w[@"language"] != nil) whisperOpts.language = std::string([(NSString *)w[@"language"] UTF8String]);
                if (w[@"task"] != nil) whisperOpts.task = std::string([(NSString *)w[@"task"] UTF8String]);
                if (w[@"tailPaddings"] != nil) whisperOpts.tail_paddings = [(NSNumber *)w[@"tailPaddings"] intValue];
                if (w[@"enableTokenTimestamps"] != nil) {
                    whisperOpts.enable_token_timestamps = [(NSNumber *)w[@"enableTokenTimestamps"] boolValue];
                }
                if (w[@"enableSegmentTimestamps"] != nil) {
                    whisperOpts.enable_segment_timestamps = [(NSNumber *)w[@"enableSegmentTimestamps"] boolValue];
                }
                whisperOptsPtr = &whisperOpts;
            }
            NSDictionary *sv = modelOptions[@"senseVoice"];
            if ([sv isKindOfClass:[NSDictionary class]]) {
                if (sv[@"language"] != nil) senseVoiceOpts.language = std::string([(NSString *)sv[@"language"] UTF8String]);
                if (sv[@"enableItn"] != nil) senseVoiceOpts.use_itn = [(NSNumber *)sv[@"enableItn"] boolValue];
                senseVoiceOptsPtr = &senseVoiceOpts;
            }
            NSDictionary *c = modelOptions[@"canary"];
            if ([c isKindOfClass:[NSDictionary class]]) {
                if (c[@"srcLang"] != nil) canaryOpts.src_lang = std::string([(NSString *)c[@"srcLang"] UTF8String]);
                if (c[@"tgtLang"] != nil) canaryOpts.tgt_lang = std::string([(NSString *)c[@"tgtLang"] UTF8String]);
                if (c[@"enablePunctuation"] != nil) canaryOpts.use_pnc = [(NSNumber *)c[@"enablePunctuation"] boolValue];
                canaryOptsPtr = &canaryOpts;
            }
            NSDictionary *fn = modelOptions[@"funasrNano"];
            if ([fn isKindOfClass:[NSDictionary class]]) {
                if (fn[@"systemPrompt"] != nil) funasrNanoOpts.system_prompt = std::string([(NSString *)fn[@"systemPrompt"] UTF8String]);
                if (fn[@"userPrompt"] != nil) funasrNanoOpts.user_prompt = std::string([(NSString *)fn[@"userPrompt"] UTF8String]);
                if (fn[@"maxNewTokens"] != nil) funasrNanoOpts.max_new_tokens = [(NSNumber *)fn[@"maxNewTokens"] intValue];
                if (fn[@"temperature"] != nil) funasrNanoOpts.temperature = [(NSNumber *)fn[@"temperature"] floatValue];
                if (fn[@"topP"] != nil) funasrNanoOpts.top_p = [(NSNumber *)fn[@"topP"] floatValue];
                if (fn[@"seed"] != nil) funasrNanoOpts.seed = [(NSNumber *)fn[@"seed"] intValue];
                if (fn[@"language"] != nil) funasrNanoOpts.language = std::string([(NSString *)fn[@"language"] UTF8String]);
                if (fn[@"enableItn"] != nil) funasrNanoOpts.itn = [(NSNumber *)fn[@"enableItn"] boolValue];
                if (fn[@"hotwords"] != nil) funasrNanoOpts.hotwords = std::string([(NSString *)fn[@"hotwords"] UTF8String]);
                funasrNanoOptsPtr = &funasrNanoOpts;
            }
            NSDictionary *q3 = modelOptions[@"qwen3Asr"];
            if ([q3 isKindOfClass:[NSDictionary class]]) {
                if (q3[@"maxTotalLen"] != nil) qwen3AsrOpts.max_total_len = [(NSNumber *)q3[@"maxTotalLen"] intValue];
                if (q3[@"maxNewTokens"] != nil) qwen3AsrOpts.max_new_tokens = [(NSNumber *)q3[@"maxNewTokens"] intValue];
                if (q3[@"temperature"] != nil) qwen3AsrOpts.temperature = [(NSNumber *)q3[@"temperature"] floatValue];
                if (q3[@"topP"] != nil) qwen3AsrOpts.top_p = [(NSNumber *)q3[@"topP"] floatValue];
                if (q3[@"seed"] != nil) qwen3AsrOpts.seed = [(NSNumber *)q3[@"seed"] intValue];
                if (q3[@"hotwords"] != nil) qwen3AsrOpts.hotwords = std::string([(NSString *)q3[@"hotwords"] UTF8String]);
                qwen3AsrOptsPtr = &qwen3AsrOpts;
            }
            NSDictionary *cohere = modelOptions[@"cohereTranscribe"];
            if ([cohere isKindOfClass:[NSDictionary class]]) {
                if (cohere[@"language"] != nil) cohereTranscribeOpts.language = std::string([(NSString *)cohere[@"language"] UTF8String]);
                if (cohere[@"enablePunctuation"] != nil) cohereTranscribeOpts.use_punct = [(NSNumber *)cohere[@"enablePunctuation"] boolValue];
                if (cohere[@"enableItn"] != nil) cohereTranscribeOpts.use_itn = [(NSNumber *)cohere[@"enableItn"] boolValue];
                cohereTranscribeOptsPtr = &cohereTranscribeOpts;
            }
        }

        sherpaonnx::SttInitializeResult result;
        if (isCustomInit) {
            NSDictionary *pathsDict =
                [pathsRaw isKindOfClass:[NSDictionary class]] ? (NSDictionary *)pathsRaw : nil;
            if (pathsDict == nil || pathsDict.count == 0) {
                reject(kSttErrInitFailed, @"modelPaths is required for initMode custom", nil);
                return;
            }
            sherpaonnx::SttModelPaths paths;
            FillSttModelPathsFromDict(pathsDict, paths);
            result = wrapper->initializeCustom(
                modelTypeOpt.value_or(""),
                paths,
                debugVal,
                hotwordsFileOpt,
                hotwordsScoreOpt,
                numThreadsOpt,
                providerOpt,
                ruleFstsOpt,
                ruleFarsOpt,
                ditherOpt,
                whisperOptsPtr,
                senseVoiceOptsPtr,
                canaryOptsPtr,
                funasrNanoOptsPtr,
                qwen3AsrOptsPtr,
                cohereTranscribeOptsPtr,
                modelingUnitOpt,
                bpeVocabOpt
            );
        } else {
            result = wrapper->initialize(
                modelDirStr, quantizationStr, modelTypeOpt, debugVal, hotwordsFileOpt, hotwordsScoreOpt,
                numThreadsOpt, providerOpt, ruleFstsOpt, ruleFarsOpt, ditherOpt,
                whisperOptsPtr, senseVoiceOptsPtr, canaryOptsPtr, funasrNanoOptsPtr, qwen3AsrOptsPtr,
                cohereTranscribeOptsPtr, modelingUnitOpt, bpeVocabOpt);
        }

        const std::string providerReport = result.providerReport;
        std::shared_ptr<sherpaonnx::SttWrapper> replaced;
        {
            // A failed re-init leaves the instance uninitialized, as before; a failed first
            // init registers nothing.
            std::lock_guard<std::mutex> lock(g_stt_mutex);
            auto it = g_stt_instances.find(instanceIdStr);
            if (it == g_stt_instances.end() && result.success) {
                it = g_stt_instances.emplace(instanceIdStr, std::make_unique<SttInstanceState>()).first;
            }
            if (it != g_stt_instances.end()) {
                replaced = std::move(it->second->wrapper);
                it->second->wrapper = wrapper;
            }
        }
        replaced.reset();

        if (result.success) {
            RCTLogInfo(@"Sherpa-onnx initialized successfully");

            NSMutableDictionary *resultDict = [NSMutableDictionary dictionary];
            resultDict[@"success"] = @YES;

            NSMutableArray *detectedModelsArray = [NSMutableArray array];
            for (const auto& model : result.detectedModels) {
                NSMutableDictionary *modelDict = [NSMutableDictionary dictionary];
                modelDict[@"type"] = [NSString stringWithUTF8String:model.type.c_str()];
                modelDict[@"modelDir"] = [NSString stringWithUTF8String:model.modelDir.c_str()];
                [detectedModelsArray addObject:modelDict];
            }
            resultDict[@"detectedModels"] = detectedModelsArray;
            if (!result.modelType.empty()) {
                resultDict[@"modelType"] = [NSString stringWithUTF8String:result.modelType.c_str()];
            }
            if (!result.decodingMethod.empty()) {
                resultDict[@"decodingMethod"] = [NSString stringWithUTF8String:result.decodingMethod.c_str()];
            }
            resultDict[@"executionProvider"] = SherpaExecutionProviderString(result.executionProvider);
            resultDict[@"providerAttempts"] = SherpaProviderAttempts(providerReport);

            resolve(resultDict);
        } else {
            NSString *errorMsg = result.error.empty()
                ? [NSString stringWithFormat:@"Failed to initialize sherpa-onnx with model directory: %@", modelDir]
                : [NSString stringWithUTF8String:result.error.c_str()];
            NSLog(@"%@", errorMsg);
            if (result.errorCode == sherpaonnx::kSttErrorOutOfMemory) {
                SherpaRejectOutOfMemory(reject, kSttErrOfflineOom, errorMsg, providerReport);
            } else if (result.errorCode == sherpaonnx::kSttErrorInvalidArgument) {
                // Invalid paths found natively before any attempt (a QNN context binary that is not a file).
                reject(kSttErrInvalidArgument, errorMsg, nil);
            } else {
                SherpaRejectInit(reject, kSttErrInitFailed, errorMsg, providerReport);
            }
        }
    } @catch (NSException *exception) {
        NSString *errorMsg = [NSString stringWithFormat:@"Exception during initialization: %@", exception.reason];
        NSLog(@"%@", errorMsg);
        reject(kSttErrInitFailed, errorMsg, nil);
    } @catch (...) {
        NSString *errorMsg = [NSString stringWithFormat:@"Exception during initialization: %@", @"unexpected native error"];
        NSLog(@"%@", errorMsg);
        reject(kSttErrInitFailed, errorMsg, nil);
    }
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
        resultDict[@"modelType"] = sttModelKindToNSString(result.selectedKind);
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
    if (instanceId == nil || [instanceId length] == 0) {
        reject(@"STT_INVALID_ARGUMENT", @"instanceId is required", nil);
        return;
    }
    std::string instanceIdStr = [instanceId UTF8String];
    // Looked up here, on the module queue, in call order: a destroyStt that follows can only
    // defer the engine's free, never make this call fail. Same per-instance queue as
    // transcribe, so a config change never overlaps a run.
    std::shared_ptr<sherpaonnx::SttWrapper> wrapperRef;
    {
        std::lock_guard<std::mutex> lock(g_stt_mutex);
        auto it = g_stt_instances.find(instanceIdStr);
        if (it != g_stt_instances.end() && it->second->wrapper != nullptr && it->second->wrapper->isInitialized()) {
            wrapperRef = it->second->wrapper;
        }
    }
    if (wrapperRef == nullptr) {
        reject(kSttErrInstanceNotFound, @"STT not initialized. Call initializeStt first.", nil);
        return;
    }
    SherpaOnnxRunInference(@"stt", instanceId, ^{
    sherpaonnx::SttWrapper *wrapper = wrapperRef.get();
    @try {
        sherpaonnx::SttRuntimeConfigOptions opts;
        if (options[@"decodingMethod"] != nil) {
            opts.decoding_method = [options[@"decodingMethod"] isKindOfClass:[NSString class]]
                ? std::optional<std::string>([(NSString *)options[@"decodingMethod"] UTF8String])
                : std::nullopt;
        }
        if (options[@"maxActivePaths"] != nil) {
            NSNumber *n = options[@"maxActivePaths"];
            if ([n isKindOfClass:[NSNumber class]]) opts.max_active_paths = [n intValue];
        }
        if (options[@"hotwordsFile"] != nil && [options[@"hotwordsFile"] isKindOfClass:[NSString class]]) {
            opts.hotwords_file = [(NSString *)options[@"hotwordsFile"] UTF8String];
        }
        if (options[@"hotwordsScore"] != nil) {
            NSNumber *n = options[@"hotwordsScore"];
            if ([n isKindOfClass:[NSNumber class]]) opts.hotwords_score = [n floatValue];
        }
        if (options[@"blankPenalty"] != nil) {
            NSNumber *n = options[@"blankPenalty"];
            if ([n isKindOfClass:[NSNumber class]]) opts.blank_penalty = [n floatValue];
        }
        if (options[@"ruleFsts"] != nil && [options[@"ruleFsts"] isKindOfClass:[NSString class]]) {
            opts.rule_fsts = [(NSString *)options[@"ruleFsts"] UTF8String];
        }
        if (options[@"ruleFars"] != nil && [options[@"ruleFars"] isKindOfClass:[NSString class]]) {
            opts.rule_fars = [(NSString *)options[@"ruleFars"] UTF8String];
        }
        try {
            wrapper->setConfig(opts);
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
    if (instanceId == nil || [instanceId length] == 0) {
        reject(kSttErrInstanceNotFound, @"instanceId is required", nil);
        return;
    }

    if (attachedSegmentationEngineId == nil || [attachedSegmentationEngineId length] == 0) {
        reject(@"PIPELINE_OFFLINE_SEGMENTATION_REQUIRED", @"PIPELINE_OFFLINE_SEGMENTATION_REQUIRED: options.attachedSegmentationEngineId is required", nil);
        return;
    }

    if (segmentLiveBufferId == nil || [segmentLiveBufferId length] == 0) {
        reject(@"PIPELINE_OFFLINE_SEGMENTATION_REQUIRED", @"PIPELINE_OFFLINE_SEGMENTATION_REQUIRED: options.segmentLiveBufferId is required", nil);
        return;
    }

    std::string instanceIdStr = [instanceId UTF8String];
    std::string audioInIdStr = (audioInLiveBufferId ? [audioInLiveBufferId UTF8String] : "");
    std::string textOutIdStr = (textOutLiveBufferId ? [textOutLiveBufferId UTF8String] : "");
    std::string attachedEngineIdStr = [attachedSegmentationEngineId UTF8String];
    std::string segmentBufferIdStr = [segmentLiveBufferId UTF8String];

    std::shared_ptr<sherpaonnx::SttWrapper> wrapper;
    {
        std::lock_guard<std::mutex> lock(g_stt_mutex);
        auto it = g_stt_instances.find(instanceIdStr);
        if (it == g_stt_instances.end() || it->second->wrapper == nullptr || !it->second->wrapper->isInitialized()) {
            reject(kSttErrInstanceNotFound, @"STT not initialized. Call initializeStt first.", nil);
            return;
        }
        wrapper = it->second->wrapper;
    }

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
            std::move(wrapper)
        );

        // A start() that throws leaves no registered pipeline behind.
        so_register_and_start_streaming_pipeline(self, pipelineId, worker);
        SttOfflineLivePipelines().track(instanceIdStr, pipelineId);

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
    if (instanceId == nil || [instanceId length] == 0) {
        resolve(nil);
        return;
    }
    std::string instanceIdStr = [instanceId UTF8String];
    @try {
        // Drop map ownership only; SttWrapper dtor/release runs when last shared_ptr
        // (e.g. live worker) is released — avoids UAF during in-flight compute.
        std::unique_ptr<SttInstanceState> removed;
        {
            std::lock_guard<std::mutex> lock(g_stt_mutex);
            auto it = g_stt_instances.find(instanceIdStr);
            if (it != g_stt_instances.end()) {
                removed = std::move(it->second);
                g_stt_instances.erase(it);
            }
        }
        removed.reset();
        RCTLogInfo(@"STT instance %@ released", instanceId);
        resolve(nil);
    } @catch (NSException *exception) {
        NSString *errorMsg = [NSString stringWithFormat:@"Exception during cleanup: %@", exception.reason];
        NSLog(@"%@", errorMsg);
        reject(kSttErrInternalError, errorMsg, nil);
    } @catch (...) {
        NSString *errorMsg = [NSString stringWithFormat:@"Exception during cleanup: %@", @"unexpected native error"];
        NSLog(@"%@", errorMsg);
        reject(kSttErrInternalError, errorMsg, nil);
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
    if (instanceId == nil || [instanceId length] == 0) {
        reject(kSttErrInstanceNotFound, @"instanceId is required", nil);
        return;
    }
    std::string instanceIdStr = [instanceId UTF8String];
    std::string bufferIdStr = [bufferId UTF8String];
    std::string textOutIdStr = [textOutBufferId UTF8String];

    // g_stt_mutex covers only the lookup, done here on the module queue in call order: a
    // destroyStt that follows can only defer the engine's free, never make this call fail.
    // The run is off the module queue, one per instance at a time.
    std::shared_ptr<sherpaonnx::SttWrapper> wrapperRef;
    {
        std::lock_guard<std::mutex> lock(g_stt_mutex);
        auto it = g_stt_instances.find(instanceIdStr);
        if (it != g_stt_instances.end() && it->second->wrapper != nullptr && it->second->wrapper->isInitialized()) {
            wrapperRef = it->second->wrapper;
        }
    }
    if (wrapperRef == nullptr) {
        reject(kSttErrInstanceNotFound, @"STT not initialized. Call initializeStt first.", nil);
        return;
    }
    SherpaOnnxRunInference(@"stt", instanceId, ^{

    // Buffers in order (as on Android): the audio input first, then the text output.
    PaOfflineSampleView pcmView;
    std::string pcmErrCode;
    std::string pcmErrMsg;
    if (!pa_acquire_offline_sample_view(bufferIdStr, -1, -1, &pcmView, &pcmErrCode, &pcmErrMsg)) {
        auto liveEntry = pa_get_live_entry(bufferIdStr);
        if (liveEntry != nullptr) {
            reject(
                kSttErrBufferKindMismatch,
                [NSString stringWithFormat:@"Buffer kind mismatch: expected offline buffer, got live buffer: %@", bufferId],
                nil);
            return;
        }
        // Missing: STT_BUFFER_NOT_FOUND; a file changed in place keeps its audio code.
        SoRejectIfFailed(so_offline_audio_view_error("STT_BUFFER_NOT_FOUND", bufferIdStr,
                                                     pcmErrCode, pcmErrMsg),
                         reject);
        return;
    }

    if (pcmView.count == 0 || pcmView.data == nullptr) {
        reject(kSttErrBufferEmpty,
               [NSString stringWithFormat:@"Audio buffer is empty: %@", bufferId], nil);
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
        sherpaonnx::SttRecognitionResult result = wrapperRef->transcribeSamples(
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
                                    wrapperRef->executionProvider());
    } catch (...) {
        reject(kSttErrTranscribeFailed, @"Unknown error during buffer transcription", nil);
    }
    });
}

@end
