#import "../../SherpaOnnx.h"
#import "../../lifecycle/SherpaOnnxInferenceQueue.h"
#import "../../lifecycle/SherpaOnnxModelLifecycleQueue.h"

#include "sherpa-onnx-enhancement-init.h"
#include "sherpa-onnx-enhancement-wrapper.h"
#include "../core/EnhancementBridgeState.h"
#include "../core/EnhancementBridgeUtils.h"
#include "../../livePipeline/SoInstancePipelines.h"
#include "init/SoEngineRegistry.h"
#include "SoOptionMap.h"

#include <map>
#include <mutex>
#include <optional>
#include <string>
#import "../../provider/SherpaProviderErrors.h"
#include "SoObjC.h"

namespace {

std::string EnhancementInstanceIdOf(NSString *instanceId) {
  return instanceId != nil ? std::string([instanceId UTF8String] ?: "") : std::string();
}

/**
 * The codegen options struct only lives for the duration of the call, so it is converted into
 * owned typed maps here, before the block runs on another queue. A converter only: the keys are
 * the public option names (the envelope plus the rows of enhancement/sherpa-onnx-enhancement-init.h,
 * guarded by jest against the codegen spec); an option the caller did not set is not in the map.
 * False after rejecting a modelPaths map that cannot be converted.
 */
bool EnhancementOptionMaps(const JS::NativeSherpaOnnx::EnhancementInitBridgeOptions &options,
                           sherpaonnx::OptionMap *optionMap, sherpaonnx::OptionMap *pathMap,
                           RCTPromiseRejectBlock reject) {
  const auto putString = [&](const char *key, NSString *value) {
    if (value != nil) (*optionMap)[key] = sherpaonnx::OptionValue::String([value UTF8String]);
  };
  const auto putNumber = [&](const char *key, std::optional<double> value) {
    if (value.has_value()) (*optionMap)[key] = sherpaonnx::OptionValue::Number(*value);
  };
  putString("initMode", options.initMode());
  putString("modelDir", options.modelDir());
  putString("modelType", options.modelType());
  putString("quantization", options.quantization());
  putNumber("numThreads", options.numThreads());
  putString("provider", options.provider());
  if (const auto debug = options.debug(); debug.has_value()) {
    (*optionMap)["debug"] = sherpaonnx::OptionValue::Bool(*debug);
  }
  std::string pathError;
  id pathsRaw = options.modelPaths();
  if ([pathsRaw isKindOfClass:[NSDictionary class]] &&
      !SoOptionMapFromDictionary((NSDictionary *)pathsRaw, pathMap, &pathError)) {
    SherpaRejectInitFailure(reject, sherpaonnx::kEnhancementCodes.codeFor(sherpaonnx::SoInitErrorKind::kInvalidOption),
                            "modelPaths: " + pathError, "");
    return false;
  }
  return true;
}

/**
 * The whole init of an engine: resolved first (a failure leaves the old engine untouched), then the
 * registry re-inits the id: busy check, close, stop the live pipeline, drain, release, load
 * (common/init/SoEngineRegistry.h). Resolves with `facts(config, result)` added to the common fields.
 */
template <class Engine, class Facts>
void InitializeEnhancementEngine(sherpaonnx::SoEngineRegistry<Engine> &registry, SoInstancePipelines &pipelines,
                                 const std::string &iid, const sherpaonnx::OptionMap &optionMap,
                                 const sherpaonnx::OptionMap &pathMap, RCTPromiseResolveBlock resolve,
                                 RCTPromiseRejectBlock reject, Facts &&facts) {
  sherpaonnx::EnhancementEngineConfig config;
  sherpaonnx::SoInitError error = sherpaonnx::ResolveEnhancementInit(optionMap, pathMap, &config);
  sherpaonnx::EnhancementInitializeResult load;
  if (!error.failed()) {
    const sherpaonnx::SoRegistryStatus status = registry.reinit(
        iid,
        [&](Engine &engine) {
          load = engine.initialize(config);
          return load.success;
        },
        [&] { pipelines.stopActive(iid); });
    error = sherpaonnx::SoRegistryError(status, "enhancement", iid, sherpaonnx::EnhancementLoadError(load));
  }
  if (error.failed()) {
    SherpaRejectInitFailure(reject, sherpaonnx::kEnhancementCodes.codeFor(error.kind), error.message, load.providerReport);
    return;
  }
  NSMutableDictionary *result = [@{
    @"success": @YES,
    @"modelType": [NSString stringWithUTF8String:load.modelType.c_str()] ?: @"unknown",
    @"sampleRate": @(load.sampleRate),
    @"executionProvider": SherpaExecutionProviderString(load.executionProvider),
    @"providerAttempts": SherpaProviderAttempts(load.providerReport)
  } mutableCopy];
  facts(result, config, load);
  resolve(result);
}

}  // namespace

@implementation SherpaOnnx (Enhancement)

- (void)detectEnhancementModel:(NSString *)modelDir
                     assetName:(NSString * _Nullable)assetName
                     modelType:(NSString * _Nullable)modelType
                  quantization:(NSString * _Nullable)quantization
                       resolve:(RCTPromiseResolveBlock)resolve
                        reject:(RCTPromiseRejectBlock)reject
{
  SherpaOnnxRunDetect( ^{
  @try {
    auto modelDirOpt = OptionalUtf8String(modelDir);
    auto assetNameOpt = OptionalUtf8String(assetName);
    std::string quantStr =
        (quantization != nil && [quantization length] > 0) ? [quantization UTF8String] : "";
    std::string modelTypeStr = sherpaonnx::enhancement::bridge::ModelTypeOrAuto(modelType);

    auto result = sherpaonnx::DetectEnhancementModel(modelDirOpt, assetNameOpt, modelTypeStr, quantStr);
    resolve(sherpaonnx::enhancement::bridge::EnhancementDetectResultToDict(result));
  } @catch (NSException *exception) {
    reject(@"ENHANCEMENT_DETECT_FAILED",
           [NSString stringWithFormat:@"Enhancement detect failed: %@", exception.reason],
           nil);
  }
  });
}

- (void)initializeEnhancement:(NSString *)instanceId
                      options:(JS::NativeSherpaOnnx::EnhancementInitBridgeOptions &)options
                      resolve:(RCTPromiseResolveBlock)resolve
                       reject:(RCTPromiseRejectBlock)reject
{
  reject = SherpaInitReject(reject);
  const std::string iid = EnhancementInstanceIdOf(instanceId);
  if (const sherpaonnx::SoInitError invalid = sherpaonnx::SoCheckInstanceId(iid); invalid.failed()) {
    SherpaRejectInitFailure(reject, sherpaonnx::kEnhancementCodes.codeFor(invalid.kind), invalid.message, "");
    return;
  }
  sherpaonnx::OptionMap optionMap;
  sherpaonnx::OptionMap pathMap;
  if (!EnhancementOptionMaps(options, &optionMap, &pathMap, reject)) return;

  SherpaOnnxRunModelLifecycle(@"enhancement", ^{
  InitializeEnhancementEngine(
      sherpaonnx::enhancement::bridge::g_enhancement_engines,
      sherpaonnx::enhancement::bridge::EnhancementOfflinePipelines(), iid, optionMap, pathMap, resolve, reject,
      [](NSMutableDictionary *result, const sherpaonnx::EnhancementEngineConfig &config,
         const sherpaonnx::EnhancementInitializeResult &) {
        NSMutableArray *detectedModelsArray = [NSMutableArray array];
        for (const auto &model : config.detectedModels) {
          [detectedModelsArray addObject:@{
            @"type": [NSString stringWithUTF8String:model.type.c_str()] ?: @"",
            @"modelDir": [NSString stringWithUTF8String:model.modelDir.c_str()] ?: @""
          }];
        }
        result[@"detectedModels"] = detectedModelsArray;
      });
  });
}

- (void)initializeStreamingEnhancement:(NSString *)instanceId
                            options:(JS::NativeSherpaOnnx::EnhancementInitBridgeOptions &)options
                            resolve:(RCTPromiseResolveBlock)resolve
                             reject:(RCTPromiseRejectBlock)reject
{
  reject = SherpaInitReject(reject);
  const std::string iid = EnhancementInstanceIdOf(instanceId);
  if (const sherpaonnx::SoInitError invalid = sherpaonnx::SoCheckInstanceId(iid); invalid.failed()) {
    SherpaRejectInitFailure(reject, sherpaonnx::kEnhancementCodes.codeFor(invalid.kind), invalid.message, "");
    return;
  }
  sherpaonnx::OptionMap optionMap;
  sherpaonnx::OptionMap pathMap;
  if (!EnhancementOptionMaps(options, &optionMap, &pathMap, reject)) return;

  SherpaOnnxRunModelLifecycle(@"streamingEnhancement", ^{
  InitializeEnhancementEngine(
      sherpaonnx::enhancement::bridge::g_online_enhancement_engines,
      sherpaonnx::enhancement::bridge::EnhancementOnlinePipelines(), iid, optionMap, pathMap, resolve, reject,
      [](NSMutableDictionary *result, const sherpaonnx::EnhancementEngineConfig &,
         const sherpaonnx::EnhancementInitializeResult &load) {
        result[@"frameShiftInSamples"] = @(load.frameShiftInSamples);
      });
  });
}

@end
