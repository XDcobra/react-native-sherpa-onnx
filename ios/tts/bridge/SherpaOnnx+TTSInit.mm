/**
 * SherpaOnnx+TTSInit.mm — TTS init, detect, param updates.
 */

#import "SherpaOnnx.h"
#import "../../lifecycle/SherpaOnnxModelLifecycleQueue.h"
#import <React/RCTLog.h>
#import <React/RCTUtils.h>

#include "engine/TtsEngineStore.h"
#include "options/TtsGenerationOptionsHelpers.h"
#include "sherpa-onnx-model-detect.h"
#include "../../detect/native/sherpa-onnx-paths-dict-bridge.h"
#include "../../detect/native/sherpa-onnx-public-language-row-bridge.h"
#include "sherpa-onnx-model-path-fill.h"
#include "sherpa-onnx-tts-engine-wrapper.h"
#include "sherpa-onnx-tts-generate-error.h"
#include "sherpa-onnx-tts-lexicon.h"

#include <memory>
#include <map>
#include <optional>
#include <string>
#import "../../provider/SherpaProviderErrors.h"

static void FillTtsModelPathsFromDict(
    NSDictionary *dict,
    sherpaonnx::TtsModelPaths &paths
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
    sherpaonnx::FillTtsModelPathsFromStringMap(pathMap, paths);
}

@implementation SherpaOnnx (TTSInit)

static NSString *TtsTrimmedString(NSString *value) {
    if (value == nil) return nil;
    NSString *s = [value stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
    return [s length] > 0 ? s : nil;
}

- (void)so_initializeTts:(NSString *)instanceId
                 options:(JS::NativeSherpaOnnx::TtsInitBridgeOptions &)options
                 resolve:(RCTPromiseResolveBlock)resolve
                  reject:(RCTPromiseRejectBlock)reject
{
    // The codegen options struct only lives for the duration of this call, so
    // copy every field into an owned local before the block runs on another queue.
    const auto initModeValue = options.initMode();
    const auto modelDirValue = options.modelDir();
    const auto modelTypeValue = options.modelType();
    const auto lexiconLanguageIdValue = options.lexiconLanguageId();
    const auto lexiconValue = options.lexicon();
    const auto numThreadsValue = options.numThreads();
    const auto debugValue = options.debug();
    const auto noiseScaleValue = options.noiseScale();
    const auto noiseScaleWValue = options.noiseScaleW();
    const auto lengthScaleValue = options.lengthScale();
    const auto ruleFstsValue = options.ruleFsts();
    const auto ruleFarsValue = options.ruleFars();
    const auto maxNumSentencesValue = options.maxNumSentences();
    const auto silenceScaleValue = options.silenceScale();
    const auto providerValue = options.provider();
    const auto modelPathsValue = options.modelPaths();

    SherpaOnnxRunModelLifecycle(@"tts", ^{
    if (instanceId == nil || [instanceId length] == 0) {
        reject(@"TTS_INVALID_ARGUMENT", @"instanceId is required", nil);
        return;
    }

    NSString *initMode = initModeValue;
    if (initMode == nil || [initMode length] == 0) {
        initMode = @"auto";
    }
    const bool isCustomInit = initMode.length > 0 && [initMode isEqualToString:@"custom"];

    NSString *modelDir = TtsTrimmedString(modelDirValue);
    if (!isCustomInit && modelDir == nil) {
        reject(@"TTS_INIT_FAILED", @"modelDir is required for initMode auto", nil);
        return;
    }
    NSString *modelType = TtsTrimmedString(modelTypeValue) ?: @"auto";
    if (isCustomInit && (modelType == nil || [modelType length] == 0 || [modelType isEqualToString:@"auto"])) {
        reject(@"TTS_INIT_FAILED", @"modelType is required for initMode custom", nil);
        return;
    }
    if (isCustomInit && TtsTrimmedString(lexiconLanguageIdValue) != nil) {
        reject(@"TTS_INIT_FAILED", @"lexiconLanguageId is only supported for initMode auto", nil);
        return;
    }
    if (isCustomInit && TtsTrimmedString(lexiconValue) != nil) {
        reject(@"TTS_INIT_FAILED", @"lexicon is only supported for initMode auto; use modelPaths.lexicon", nil);
        return;
    }
    auto numThreadsOpt = numThreadsValue;
    double numThreads = numThreadsOpt.has_value() ? numThreadsOpt.value() : 2.0;
    auto debugOpt = debugValue;
    BOOL debug = debugOpt.has_value() ? debugOpt.value() : NO;
    NSNumber *noiseScale = nil;
    if (auto v = noiseScaleValue) noiseScale = @(v.value());
    NSNumber *noiseScaleW = nil;
    if (auto v = noiseScaleWValue) noiseScaleW = @(v.value());
    NSNumber *lengthScale = nil;
    if (auto v = lengthScaleValue) lengthScale = @(v.value());
    NSString *ruleFsts = TtsTrimmedString(ruleFstsValue);
    NSString *ruleFars = TtsTrimmedString(ruleFarsValue);
    NSNumber *maxNumSentences = nil;
    if (auto v = maxNumSentencesValue) maxNumSentences = @(static_cast<int>(v.value()));
    NSNumber *silenceScale = nil;
    if (auto v = silenceScaleValue) silenceScale = @(v.value());
    NSString *provider = TtsTrimmedString(providerValue);
    NSString *lexiconLanguageId = TtsTrimmedString(lexiconLanguageIdValue);
    NSString *lexicon = TtsTrimmedString(lexiconValue);

    std::string instanceIdStr = [instanceId UTF8String];
    RCTLogInfo(@"Initializing TTS instance %@ initMode=%@ modelDir=%@, modelType: %@", instanceId, initMode, modelDir, modelType);

    @try {
        // The model load below takes seconds; g_tts_mutex is held only for the swap after it,
        // so other instances (and isInitialized checks) stay reachable. The new engine is built
        // on its own wrapper and replaces the instance's previous one when it is done; a
        // synthesis that is already running keeps the previous wrapper alive until it ends.
        auto wrapper = std::make_shared<sherpaonnx::TtsWrapper>();

        std::string modelDirStr = modelDir != nil ? [modelDir UTF8String] : "";
        std::string modelTypeStr = [modelType UTF8String];

        std::optional<float> noiseScaleOpt = std::nullopt;
        std::optional<float> noiseScaleWOpt = std::nullopt;
        std::optional<float> lengthScaleOpt = std::nullopt;
        if (noiseScale != nil) {
            noiseScaleOpt = [noiseScale floatValue];
        }
        if (noiseScaleW != nil) {
            noiseScaleWOpt = [noiseScaleW floatValue];
        }
        if (lengthScale != nil) {
            lengthScaleOpt = [lengthScale floatValue];
        }

        std::optional<std::string> ruleFstsOpt = std::nullopt;
        std::optional<std::string> ruleFarsOpt = std::nullopt;
        std::optional<int32_t> maxNumSentencesOpt = std::nullopt;
        std::optional<float> silenceScaleOpt = std::nullopt;
        if (ruleFsts != nil) {
            ruleFstsOpt = std::string([ruleFsts UTF8String]);
        }
        if (ruleFars != nil) {
            ruleFarsOpt = std::string([ruleFars UTF8String]);
        }
        if (maxNumSentences != nil && [maxNumSentences intValue] >= 1) {
            maxNumSentencesOpt = static_cast<int32_t>([maxNumSentences intValue]);
        }
        if (silenceScale != nil) {
            silenceScaleOpt = [silenceScale floatValue];
        }
        std::optional<std::string> providerOpt = std::nullopt;
        if (provider != nil) {
            providerOpt = std::string([provider UTF8String]);
        }
        std::optional<std::string> lexiconLanguageIdOpt = std::nullopt;
        if (lexiconLanguageId != nil) {
            lexiconLanguageIdOpt = std::string([lexiconLanguageId UTF8String]);
        }

        std::optional<std::string> lexiconOpt = std::nullopt;
        if (lexicon != nil) {
            lexiconOpt = std::string([lexicon UTF8String]);
        }

        sherpaonnx::TtsInitializeResult result;
        if (isCustomInit) {
            id pathsRaw = modelPathsValue;
            NSDictionary *pathsDict =
                [pathsRaw isKindOfClass:[NSDictionary class]] ? (NSDictionary *)pathsRaw : nil;
            if (pathsDict == nil || pathsDict.count == 0) {
                reject(@"TTS_INIT_FAILED", @"modelPaths is required for initMode custom", nil);
                return;
            }
            sherpaonnx::TtsModelPaths paths;
            FillTtsModelPathsFromDict(pathsDict, paths);
            result = wrapper->initializeCustom(
                modelTypeStr,
                paths,
                static_cast<int32_t>(numThreads),
                debug,
                noiseScaleOpt,
                noiseScaleWOpt,
                lengthScaleOpt,
                ruleFstsOpt,
                ruleFarsOpt,
                maxNumSentencesOpt,
                silenceScaleOpt,
                providerOpt
            );
        } else {
            result = wrapper->initialize(
                modelDirStr,
                modelTypeStr,
                static_cast<int32_t>(numThreads),
                debug,
                noiseScaleOpt,
                noiseScaleWOpt,
                lengthScaleOpt,
                ruleFstsOpt,
                ruleFarsOpt,
                maxNumSentencesOpt,
                silenceScaleOpt,
                providerOpt,
                lexiconLanguageIdOpt,
                lexiconOpt
            );
        }

        std::shared_ptr<sherpaonnx::TtsWrapper> replaced;
        {
            // A failed re-init leaves the instance uninitialized, as before; a failed first
            // init registers nothing.
            std::lock_guard<std::mutex> lock(g_tts_mutex);
            auto it = g_tts_instances.find(instanceIdStr);
            if (it == g_tts_instances.end() && result.success) {
                it = g_tts_instances.emplace(instanceIdStr, std::make_shared<TtsInstanceState>()).first;
            }
            if (it != g_tts_instances.end()) {
                TtsInstanceState *inst = it->second.get();
                replaced = std::move(inst->wrapper);
                inst->wrapper = wrapper;
                if (result.success) {
                    inst->modelDir = isCustomInit ? [@"custom" copy] : [modelDir copy];
                    inst->modelType = [modelType copy];
                    inst->numThreads = static_cast<int32_t>(numThreads);
                    inst->debug = debug;
                    inst->noiseScale = noiseScale ? [noiseScale copy] : nil;
                    inst->noiseScaleW = noiseScaleW ? [noiseScaleW copy] : nil;
                    inst->lengthScale = lengthScale ? [lengthScale copy] : nil;
                    inst->ruleFsts = ruleFsts ? [ruleFsts copy] : nil;
                    inst->ruleFars = ruleFars ? [ruleFars copy] : nil;
                    inst->maxNumSentences = (maxNumSentences != nil && [maxNumSentences intValue] >= 1) ? [maxNumSentences copy] : nil;
                    inst->silenceScale = silenceScale ? [silenceScale copy] : nil;
                    inst->provider = provider ? [provider copy] : nil;
                    inst->lexiconLanguageId = lexiconLanguageId ? [lexiconLanguageId copy] : nil;
                    inst->lexicon = lexicon ? [lexicon copy] : nil;
                }
            }
        }
        replaced.reset();

        if (result.success) {
            RCTLogInfo(@"TTS initialization successful for instance %@", instanceId);

            NSMutableArray *detectedModelsArray = [NSMutableArray array];
            for (const auto& model : result.detectedModels) {
                NSDictionary *modelDict = @{
                    @"type": [NSString stringWithUTF8String:model.type.c_str()],
                    @"modelDir": [NSString stringWithUTF8String:model.modelDir.c_str()]
                };
                [detectedModelsArray addObject:modelDict];
            }

            NSDictionary *resultDict = @{
                @"success": @YES,
                @"detectedModels": detectedModelsArray,
                @"executionProvider": SherpaExecutionProviderString(result.executionProvider),
      @"providerAttempts": SherpaProviderAttempts(result.providerReport),
                @"acceptsText": @(result.acceptsText)
            };

            resolve(resultDict);
        } else {
            NSString *errorMsg = result.error.empty()
                ? @"Failed to initialize TTS"
                : [NSString stringWithUTF8String:result.error.c_str()];
            NSLog(@"TTS init failed: %@", errorMsg);
            NSString *oomCode = @(sherpaonnx::kTtsErrorOom);
            if (result.errorCode == sherpaonnx::kTtsErrorOom) {
                SherpaRejectOutOfMemory(reject, oomCode, errorMsg, result.providerReport);
            } else {
                SherpaRejectInit(reject, @"TTS_INIT_FAILED", errorMsg, result.providerReport);
            }
        }
    } @catch (NSException *exception) {
        NSString *errorMsg = [NSString stringWithFormat:@"Exception during TTS init: %@", exception.reason];
        NSLog(@"%@", errorMsg);
        reject(@"TTS_INIT_FAILED", errorMsg, nil);
    } @catch (...) {
        NSString *errorMsg = [NSString stringWithFormat:@"Exception during TTS init: %@", @"unexpected native error"];
        NSLog(@"%@", errorMsg);
        reject(@"TTS_INIT_FAILED", errorMsg, nil);
    }
    });
}

- (void)so_detectTtsModel:(NSString *)modelDir
                assetName:(NSString *)assetName
                modelType:(NSString *)modelType
             quantization:(NSString *)quantization
                  resolve:(RCTPromiseResolveBlock)resolve
                   reject:(RCTPromiseRejectBlock)reject
{
    RCTLogInfo(@"Detecting TTS model modelDir=%@ assetName=%@", modelDir, assetName);
    @try {
        std::optional<std::string> modelDirOpt;
        if (modelDir != nil && [modelDir length] > 0) {
            modelDirOpt = std::string([modelDir UTF8String]);
        }
        std::optional<std::string> assetNameOpt;
        if (assetName != nil && [assetName length] > 0) {
            assetNameOpt = std::string([assetName UTF8String]);
        }
        std::string quantStr = (quantization != nil && [quantization length] > 0) ? [quantization UTF8String] : "";
        std::string modelTypeStr = (modelType != nil && [modelType length] > 0 && ![modelType isEqualToString:@"auto"])
            ? [modelType UTF8String] : "auto";
        sherpaonnx::TtsDetectResult result =
            sherpaonnx::DetectTtsModel(modelDirOpt, assetNameOpt, modelTypeStr, quantStr);

        NSMutableDictionary *resultDict = [NSMutableDictionary dictionary];
        resultDict[@"success"] = @(result.ok);
        if (!result.error.empty()) {
            resultDict[@"error"] = [NSString stringWithUTF8String:result.error.c_str()];
        }
        NSMutableArray *detectedModelsArray = [NSMutableArray array];
        for (const auto& model : result.detectedModels) {
            [detectedModelsArray addObject:@{
                @"type": [NSString stringWithUTF8String:model.type.c_str()],
                @"modelDir": [NSString stringWithUTF8String:model.modelDir.c_str()]
            }];
        }
        resultDict[@"detectedModels"] = detectedModelsArray;
        resultDict[@"modelType"] = TtsModelKindToNSString(result.selectedKind);
        if (!result.lexiconLanguages.empty()) {
            NSMutableArray *lexiconLanguages = [NSMutableArray array];
            for (const auto& lang : result.lexiconLanguages) {
                [lexiconLanguages addObject:@{
                    @"id": [NSString stringWithUTF8String:lang.languageId.c_str()],
                    @"path": [NSString stringWithUTF8String:lang.path.c_str()]
                }];
            }
            resultDict[@"lexiconLanguages"] = lexiconLanguages;
        }
        if (!result.derivedLanguages.empty()) {
            resultDict[@"languages"] =
                sherpaonnx::detect::bridge::PublicLanguageRowsToNSArray(result.derivedLanguages);
        }
        if (!result.quantization.empty()) {
            resultDict[@"quantization"] = [NSString stringWithUTF8String:result.quantization.c_str()];
        }
        if (!result.sizeTier.empty()) {
            resultDict[@"sizeTier"] = [NSString stringWithUTF8String:result.sizeTier.c_str()];
        }
        if (result.numSpeakers >= 0) {
            resultDict[@"numSpeakers"] = @(result.numSpeakers);
        }
        if (!result.detectionSources.empty()) {
            NSMutableArray *sources = [NSMutableArray array];
            for (const auto s : result.detectionSources) {
                [sources addObject:[NSString stringWithUTF8String:sherpaonnx::DetectionSourceToLiteral(s)]];
            }
            resultDict[@"detectionSources"] = sources;
        }
        if (NSDictionary *paths = sherpaonnx::detect::bridge::PathsMapToNSDictionary(
                sherpaonnx::TtsModelPathsToStringMap(result.paths))) {
            resultDict[@"paths"] = paths;
        }
        resolve(resultDict);
    } @catch (NSException *exception) {
        NSString *errorMsg = [NSString stringWithFormat:@"TTS model detection failed: %@", exception.reason];
        NSLog(@"%@", errorMsg);
        reject(@"TTS_DETECT_FAILED", errorMsg, nil);
    } @catch (...) {
        NSString *errorMsg = [NSString stringWithFormat:@"TTS model detection failed: %@", @"unexpected native error"];
        NSLog(@"%@", errorMsg);
        reject(@"TTS_DETECT_FAILED", errorMsg, nil);
    }
}

- (void)so_updateTtsParams:(NSString *)instanceId
            noiseScale:(NSNumber *)noiseScale
           noiseScaleW:(NSNumber *)noiseScaleW
           lengthScale:(NSNumber *)lengthScale
           resolve:(RCTPromiseResolveBlock)resolve
           reject:(RCTPromiseRejectBlock)reject
{
    SherpaOnnxRunModelLifecycle(@"tts", ^{
    if (instanceId == nil || [instanceId length] == 0) {
        reject(@"TTS_INVALID_ARGUMENT", @"instanceId is required", nil);
        return;
    }
    std::string instanceIdStr = [instanceId UTF8String];
    // g_tts_mutex is held only to look the instance up and to read or write its fields. The
    // wait for a running synthesis on this instance (engine lock) and the re-initialization
    // below happen without it, so other instances and queries stay reachable meanwhile.
    std::shared_ptr<TtsInstanceState> inst;
    {
        std::lock_guard<std::mutex> lock(g_tts_mutex);
        auto it = g_tts_instances.find(instanceIdStr);
        if (it != g_tts_instances.end()) {
            inst = it->second;
        }
    }
    if (inst == nullptr || inst->engineMutex == nullptr) {
        reject(@"TTS_NOT_INITIALIZED", @"TTS instance not found or not initialized", nil);
        return;
    }
    // Waits for a running batch synthesis on this instance.
    std::lock_guard<std::mutex> engineLock(*inst->engineMutex);

    struct TtsParamsSnapshot {
        std::shared_ptr<sherpaonnx::TtsWrapper> wrapper;
        NSString *modelDir = nil;
        NSString *modelType = nil;
        int32_t numThreads = 2;
        BOOL debug = NO;
        NSNumber *noiseScale = nil;
        NSNumber *noiseScaleW = nil;
        NSNumber *lengthScale = nil;
        NSString *ruleFsts = nil;
        NSString *ruleFars = nil;
        NSNumber *maxNumSentences = nil;
        NSNumber *silenceScale = nil;
        NSString *provider = nil;
        NSString *lexiconLanguageId = nil;
        NSString *lexicon = nil;
    } snap;
    {
        std::lock_guard<std::mutex> lock(g_tts_mutex);
        auto it = g_tts_instances.find(instanceIdStr);
        if (it == g_tts_instances.end() || it->second != inst || inst->wrapper == nullptr ||
            inst->modelDir == nil || inst->modelType == nil) {
            reject(@"TTS_NOT_INITIALIZED", @"TTS instance not found or not initialized", nil);
            return;
        }
        snap.wrapper = inst->wrapper;
        snap.modelDir = inst->modelDir;
        snap.modelType = inst->modelType;
        snap.numThreads = inst->numThreads;
        snap.debug = inst->debug;
        snap.noiseScale = inst->noiseScale;
        snap.noiseScaleW = inst->noiseScaleW;
        snap.lengthScale = inst->lengthScale;
        snap.ruleFsts = inst->ruleFsts;
        snap.ruleFars = inst->ruleFars;
        snap.maxNumSentences = inst->maxNumSentences;
        snap.silenceScale = inst->silenceScale;
        snap.provider = inst->provider;
        snap.lexiconLanguageId = inst->lexiconLanguageId;
        snap.lexicon = inst->lexicon;
    }

    NSNumber *nextNoiseScale = nil;
    if (noiseScale == nil) {
        nextNoiseScale = nil;
    } else if (isnan([noiseScale doubleValue])) {
        nextNoiseScale = snap.noiseScale;
    } else {
        nextNoiseScale = noiseScale;
    }

    NSNumber *nextNoiseScaleW = nil;
    if (noiseScaleW == nil) {
        nextNoiseScaleW = nil;
    } else if (isnan([noiseScaleW doubleValue])) {
        nextNoiseScaleW = snap.noiseScaleW;
    } else {
        nextNoiseScaleW = noiseScaleW;
    }

    NSNumber *nextLengthScale = nil;
    if (lengthScale == nil) {
        nextLengthScale = nil;
    } else if (isnan([lengthScale doubleValue])) {
        nextLengthScale = snap.lengthScale;
    } else {
        nextLengthScale = lengthScale;
    }

    @try {
        std::optional<float> noiseScaleOpt = std::nullopt;
        std::optional<float> noiseScaleWOpt = std::nullopt;
        std::optional<float> lengthScaleOpt = std::nullopt;
        if (nextNoiseScale != nil) {
            noiseScaleOpt = [nextNoiseScale floatValue];
        }
        if (nextNoiseScaleW != nil) {
            noiseScaleWOpt = [nextNoiseScaleW floatValue];
        }
        if (nextLengthScale != nil) {
            lengthScaleOpt = [nextLengthScale floatValue];
        }

        std::optional<std::string> ruleFstsOpt = std::nullopt;
        std::optional<std::string> ruleFarsOpt = std::nullopt;
        std::optional<int32_t> maxNumSentencesOpt = std::nullopt;
        std::optional<float> silenceScaleOpt = std::nullopt;
        if (snap.ruleFsts != nil && [snap.ruleFsts length] > 0) {
            ruleFstsOpt = std::string([snap.ruleFsts UTF8String]);
        }
        if (snap.ruleFars != nil && [snap.ruleFars length] > 0) {
            ruleFarsOpt = std::string([snap.ruleFars UTF8String]);
        }
        if (snap.maxNumSentences != nil && [snap.maxNumSentences intValue] >= 1) {
            maxNumSentencesOpt = static_cast<int32_t>([snap.maxNumSentences intValue]);
        }
        if (snap.silenceScale != nil) {
            silenceScaleOpt = [snap.silenceScale floatValue];
        }
        std::optional<std::string> providerOpt = std::nullopt;
        if (snap.provider != nil && [snap.provider length] > 0) {
            providerOpt = std::string([snap.provider UTF8String]);
        }

        std::optional<std::string> lexiconLanguageIdOpt = std::nullopt;
        std::optional<std::string> lexiconOpt = std::nullopt;
        if (snap.lexiconLanguageId != nil && [snap.lexiconLanguageId length] > 0) {
            lexiconLanguageIdOpt = std::string([snap.lexiconLanguageId UTF8String]);
        }
        if (snap.lexicon != nil && [snap.lexicon length] > 0) {
            lexiconOpt = std::string([snap.lexicon UTF8String]);
        }

        sherpaonnx::TtsInitializeResult result = snap.wrapper->initialize(
            std::string([snap.modelDir UTF8String]),
            std::string([snap.modelType UTF8String]),
            snap.numThreads,
            snap.debug,
            noiseScaleOpt,
            noiseScaleWOpt,
            lengthScaleOpt,
            ruleFstsOpt,
            ruleFarsOpt,
            maxNumSentencesOpt,
            silenceScaleOpt,
            providerOpt,
            lexiconLanguageIdOpt,
            lexiconOpt
        );

        if (!result.success) {
            NSString *errorMsg = @"Failed to update TTS params";
            NSLog(@"%@", errorMsg);
            reject(@"TTS_UPDATE_FAILED", errorMsg, nil);
            return;
        }

        {
            std::lock_guard<std::mutex> lock(g_tts_mutex);
            inst->noiseScale = nextNoiseScale ? [nextNoiseScale copy] : nil;
            inst->noiseScaleW = nextNoiseScaleW ? [nextNoiseScaleW copy] : nil;
            inst->lengthScale = nextLengthScale ? [nextLengthScale copy] : nil;
        }

        NSMutableArray *detectedModelsArray = [NSMutableArray array];
        for (const auto& model : result.detectedModels) {
            NSDictionary *modelDict = @{
                @"type": [NSString stringWithUTF8String:model.type.c_str()],
                @"modelDir": [NSString stringWithUTF8String:model.modelDir.c_str()]
            };
            [detectedModelsArray addObject:modelDict];
        }

        NSDictionary *resultDict = @{
            @"success": @YES,
            @"detectedModels": detectedModelsArray,
            @"executionProvider": SherpaExecutionProviderString(result.executionProvider),
      @"providerAttempts": SherpaProviderAttempts(result.providerReport),
            @"acceptsText": @(result.acceptsText)
        };

        resolve(resultDict);
    } @catch (NSException *exception) {
        NSString *errorMsg = [NSString stringWithFormat:@"Exception during TTS update: %@", exception.reason];
        NSLog(@"%@", errorMsg);
        reject(@"TTS_UPDATE_FAILED", errorMsg, nil);
    } @catch (...) {
        NSString *errorMsg = [NSString stringWithFormat:@"Exception during TTS update: %@", @"unexpected native error"];
        NSLog(@"%@", errorMsg);
        reject(@"TTS_UPDATE_FAILED", errorMsg, nil);
    }
    });
}

@end
