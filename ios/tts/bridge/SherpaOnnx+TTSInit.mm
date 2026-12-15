/**
 * SherpaOnnx+TTSInit.mm — TTS init, detect, param updates.
 */

#import "SherpaOnnx.h"
#import "../../lifecycle/SherpaOnnxModelLifecycleQueue.h"
#import <React/RCTLog.h>
#import <React/RCTUtils.h>

#include "engine/TtsEngineStore.h"
#include "SoOptionMap.h"
#include "sherpa-onnx-tts-init.h"
#include "sherpa-onnx-model-detect.h"
#include "../../detect/native/sherpa-onnx-paths-dict-bridge.h"
#include "../../detect/native/sherpa-onnx-public-language-row-bridge.h"
#include "sherpa-onnx-model-path-fill.h"
#include "sherpa-onnx-tts-engine-wrapper.h"

#include <memory>
#include <map>
#include <optional>
#include <string>
#import "../../provider/SherpaProviderErrors.h"
#include "SoObjC.h"

namespace {

/** What a successful init or update reports back, read from the engine before it is published. */
struct TtsLoadedInfo {
    int32_t sampleRate = 0;
    int32_t numSpeakers = 0;
};

NSDictionary *TtsInitResultDict(const sherpaonnx::TtsEngineConfig &config,
                                const sherpaonnx::TtsInitializeResult &load,
                                const TtsLoadedInfo &info) {
    NSMutableArray *detectedModels = [NSMutableArray array];
    for (const auto &model : config.detectedModels) {
        [detectedModels addObject:@{
            @"type": [NSString stringWithUTF8String:model.type.c_str()] ?: @"",
            @"modelDir": [NSString stringWithUTF8String:model.modelDir.c_str()] ?: @""
        }];
    }
    return @{
        @"success": @YES,
        @"detectedModels": detectedModels,
        @"sampleRate": @(info.sampleRate),
        @"numSpeakers": @(info.numSpeakers),
        @"executionProvider": SherpaExecutionProviderString(load.executionProvider),
        @"providerAttempts": SherpaProviderAttempts(load.providerReport),
        @"acceptsText": @(load.acceptsText)
    };
}

/**
 * The registry re-init of a resolved config: busy check, close, the live pipeline of the id stops
 * (`stopPipeline`; an update never stops it: it is refused while one runs), drain, release the old
 * engine, then load under the feature load mutex (common/init/SoEngineRegistry.h).
 */
sherpaonnx::SoInitError ReinitTtsEngine(const std::string &iid, const sherpaonnx::TtsEngineConfig &config,
                                        bool stopPipeline, sherpaonnx::TtsInitializeResult *load,
                                        TtsLoadedInfo *info) {
    const sherpaonnx::SoRegistryStatus status = g_tts_engines.reinit(
        iid,
        [&](sherpaonnx::TtsWrapper &engine) {
            *load = engine.initialize(config);
            if (load->success) {
                info->sampleRate = engine.getSampleRate();
                info->numSpeakers = engine.getNumSpeakers();
            }
            return load->success;
        },
        [&] {
            if (stopPipeline) {
                TtsLivePipelines().stopActive(iid);
                sherpaonnx::TtsRuns().StopAll(iid);
            }
        });
    return sherpaonnx::SoRegistryError(status, "TTS", iid, sherpaonnx::TtsLoadError(*load));
}

}  // namespace

@implementation SherpaOnnx (TTSInit)

- (void)so_initializeTts:(NSString *)instanceId
                 options:(JS::NativeSherpaOnnx::TtsInitBridgeOptions &)options
                 resolve:(RCTPromiseResolveBlock)resolve
                  reject:(RCTPromiseRejectBlock)reject
{
    const std::string iid = TtsInstanceIdOf(instanceId);
    if (const sherpaonnx::SoInitError invalid = sherpaonnx::SoCheckInstanceId(iid); invalid.failed()) {
        SherpaRejectInitFailure(reject, sherpaonnx::kTtsCodes.codeFor(invalid.kind), invalid.message, "");
        return;
    }
    // The codegen options struct only lives for the duration of this call, so it is converted into
    // owned typed maps here, before the block runs on another queue. A converter only: the keys are
    // the public option names (the envelope plus the rows of tts/sherpa-onnx-tts-init.h, guarded by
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
    putNumber("numThreads", options.numThreads());
    putString("provider", options.provider());
    if (const auto debug = options.debug(); debug.has_value()) {
        optionMap["debug"] = sherpaonnx::OptionValue::Bool(*debug);
    }
    putNumber("noiseScale", options.noiseScale());
    putNumber("noiseScaleW", options.noiseScaleW());
    putNumber("lengthScale", options.lengthScale());
    putString("ruleFsts", options.ruleFsts());
    putString("ruleFars", options.ruleFars());
    putNumber("maxNumSentences", options.maxNumSentences());
    putNumber("silenceScale", options.silenceScale());
    putString("lexiconLanguageId", options.lexiconLanguageId());
    putString("lexicon", options.lexicon());
    sherpaonnx::OptionMap pathMap;
    std::string pathError;
    id pathsRaw = options.modelPaths();
    if ([pathsRaw isKindOfClass:[NSDictionary class]] &&
        !SoOptionMapFromDictionary((NSDictionary *)pathsRaw, &pathMap, &pathError)) {
        SherpaRejectInitFailure(reject, sherpaonnx::kTtsCodes.codeFor(sherpaonnx::SoInitErrorKind::kInvalidOption),
                                "modelPaths: " + pathError, "");
        return;
    }

    SherpaOnnxRunModelLifecycle(@"tts", ^{
        // Resolved first (a failure leaves the old engine untouched); then the registry re-inits the id.
        sherpaonnx::TtsEngineConfig config;
        sherpaonnx::SoInitError error = sherpaonnx::ResolveTtsInit(optionMap, pathMap, &config);
        sherpaonnx::TtsInitializeResult load;
        TtsLoadedInfo info;
        if (!error.failed()) error = ReinitTtsEngine(iid, config, /*stopPipeline=*/true, &load, &info);
        if (error.failed()) {
            NSLog(@"TTS init failed: %s", error.message.c_str());
            SherpaRejectInitFailure(reject, sherpaonnx::kTtsCodes.codeFor(error.kind), error.message,
                                    load.providerReport);
            return;
        }
        resolve(TtsInitResultDict(config, load, info));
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
        std::string modelTypeStr = !SoIsAutoModelType(modelType)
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
        resultDict[@"modelType"] = @(sherpaonnx::TtsModelKindToString(result.selectedKind));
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
    const std::string iid = TtsInstanceIdOf(instanceId);
    if (const sherpaonnx::SoInitError invalid = sherpaonnx::SoCheckInstanceId(iid); invalid.failed()) {
        RejectTtsError(reject, invalid);
        return;
    }
    // A key that is absent clears the option, NaN keeps the value the engine runs with, a number
    // sets it; the shared C++ (ResolveTtsParamsUpdate) applies the rule.
    sherpaonnx::OptionMap overrides;
    if (noiseScale != nil) overrides["noiseScale"] = sherpaonnx::OptionValue::Number([noiseScale doubleValue]);
    if (noiseScaleW != nil) overrides["noiseScaleW"] = sherpaonnx::OptionValue::Number([noiseScaleW doubleValue]);
    if (lengthScale != nil) overrides["lengthScale"] = sherpaonnx::OptionValue::Number([lengthScale doubleValue]);

    SherpaOnnxRunModelLifecycle(@"tts", ^{
        sherpaonnx::SoRegistryStatus status = sherpaonnx::SoRegistryStatus::kOk;
        sherpaonnx::TtsEngineConfig current;
        {
            // The lease only copies what the engine runs with: it ends before the re-init, which
            // waits for every lease of the id.
            TtsLease lease = g_tts_engines.acquire(iid, &status);
            if (lease) current = lease->config();
        }
        sherpaonnx::SoInitError error = sherpaonnx::SoRegistryError(status, "TTS", iid);
        if (!error.failed() && TtsLivePipelines().isRunning(iid)) {
            // After the instance check: an update never stops a live pipeline (a running synthesis is
            // waited for, bounded, by the registry, then busy).
            error = sherpaonnx::SoInitError::Of(
                sherpaonnx::SoInitErrorKind::kBusy, "instanceId",
                "the TTS instance '" + iid + "' is busy: a live pipeline runs on it; stop the pipeline before "
                "updating its parameters");
        }
        sherpaonnx::TtsEngineConfig config;
        sherpaonnx::TtsInitializeResult load;
        TtsLoadedInfo info;
        if (!error.failed()) error = sherpaonnx::ResolveTtsParamsUpdate(current, overrides, &config);
        if (!error.failed()) error = ReinitTtsEngine(iid, config, /*stopPipeline=*/false, &load, &info);
        if (error.failed()) {
            NSLog(@"TTS update failed: %s", error.message.c_str());
            SherpaRejectInitFailure(reject, sherpaonnx::kTtsCodes.codeFor(error.kind), error.message,
                                    load.providerReport);
            return;
        }
        resolve(TtsInitResultDict(config, load, info));
    });
}

@end
