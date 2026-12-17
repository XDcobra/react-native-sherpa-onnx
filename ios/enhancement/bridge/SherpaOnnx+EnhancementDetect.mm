#include "enhancement/EnhancementJsValue.h"
#include "common/DetectResultValue.h"
#include "SoValueObjC.h"
#import "../../SherpaOnnx.h"
#import "../../lifecycle/SherpaOnnxInferenceQueue.h"
#include "SoLifecycleGuard.h"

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
#include "init/SoGuardedReinit.h"

namespace {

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
  SoPut(*optionMap, "initMode", options.initMode());
  SoPut(*optionMap, "modelDir", options.modelDir());
  SoPut(*optionMap, "modelType", options.modelType());
  SoPut(*optionMap, "quantization", options.quantization());
  SoPut(*optionMap, "numThreads", options.numThreads());
  SoPut(*optionMap, "provider", options.provider());
  SoPut(*optionMap, "debug", options.debug());
  std::string pathError;
  if (!SoModelPathsFromObject(options.modelPaths(), pathMap, &pathError)) {
    SherpaRejectInitFailure(reject, sherpaonnx::kEnhancementCodes.codeFor(sherpaonnx::SoInitErrorKind::kInvalidOption),
                            pathError, "");
    return false;
  }
  return true;
}

/**
 * The whole init of an engine: resolved first (a failure leaves the old engine untouched), then the
 * registry re-inits the id: busy check, close, stop the live pipeline, drain, release, load
 * (common/init/SoEngineRegistry.h).
 */
template <class Engine>
void InitializeEnhancementEngine(sherpaonnx::SoEngineRegistry<Engine> &registry, SoInstancePipelines &pipelines,
                                 const std::string &iid, const sherpaonnx::OptionMap &optionMap,
                                 const sherpaonnx::OptionMap &pathMap, RCTPromiseResolveBlock resolve,
                                 RCTPromiseRejectBlock reject, bool streaming) {
  sherpaonnx::EnhancementEngineConfig config;
  sherpaonnx::SoInitError error = sherpaonnx::ResolveEnhancementInit(optionMap, pathMap, &config, streaming);
  sherpaonnx::EnhancementInitializeResult load;
  NSDictionary *payload = nil;
  if (!error.failed()) {
    error = sherpaonnx::SoReinitGuarded(
        registry, "enhancement", iid,
        [&](Engine &engine) {
          load = engine.initialize(config);
          if (load.success) payload = SoValueToNSDictionary(sherpaonnx::BuildEnhancementInitJsValue(load, streaming));
          return load.success;
        },
        [&] { pipelines.stopActive(iid); }, [&] { return sherpaonnx::EnhancementLoadError(load); });
  }
  if (error.failed()) {
    SherpaRejectInitFailure(reject, sherpaonnx::kEnhancementCodes.codeFor(error.kind), error.message, load.providerReport);
    return;
  }
  resolve(payload);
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
    resolve(SoValueToNSDictionary(sherpaonnx::BuildDetectResultValue(result)));
  } @catch (NSException *exception) {
    reject(@"ENHANCEMENT_DETECT_FAILED",
           [NSString stringWithFormat:@"Enhancement detect failed: %@", exception.reason],
           nil);
  } @catch (...) {
    reject(@"ENHANCEMENT_DETECT_FAILED", @"Native detection failed", nil);
  }
  });
}

- (void)initializeEnhancement:(NSString *)instanceId
                      options:(JS::NativeSherpaOnnx::EnhancementInitBridgeOptions &)options
                      resolve:(RCTPromiseResolveBlock)resolve
                       reject:(RCTPromiseRejectBlock)reject
{
  reject = SherpaInitReject(reject);
  const SoLifecycleGuard guard{reject, sherpaonnx::kEnhancementCodes, SoLifecycleGuard::Init};
  try {
  const std::string iid = InstanceIdOf(instanceId);
  if (const sherpaonnx::SoInitError invalid = sherpaonnx::SoCheckInstanceId(iid); invalid.failed()) {
    SherpaRejectInitFailure(reject, sherpaonnx::kEnhancementCodes.codeFor(invalid.kind), invalid.message, "");
    return;
  }
  sherpaonnx::OptionMap optionMap;
  sherpaonnx::OptionMap pathMap;
  if (!EnhancementOptionMaps(options, &optionMap, &pathMap, reject)) return;

  guard.enqueue(@"enhancement", ^{
  InitializeEnhancementEngine(
      sherpaonnx::enhancement::bridge::g_enhancement_engines,
      sherpaonnx::enhancement::bridge::EnhancementOfflinePipelines(), iid, optionMap, pathMap, resolve, reject,
      /*streaming=*/false);
  });
  } catch (...) {
    guard.rejectException();
  }
}

- (void)initializeStreamingEnhancement:(NSString *)instanceId
                            options:(JS::NativeSherpaOnnx::EnhancementInitBridgeOptions &)options
                            resolve:(RCTPromiseResolveBlock)resolve
                             reject:(RCTPromiseRejectBlock)reject
{
  reject = SherpaInitReject(reject);
  const SoLifecycleGuard guard{reject, sherpaonnx::kEnhancementCodes, SoLifecycleGuard::Init};
  try {
  const std::string iid = InstanceIdOf(instanceId);
  if (const sherpaonnx::SoInitError invalid = sherpaonnx::SoCheckInstanceId(iid); invalid.failed()) {
    SherpaRejectInitFailure(reject, sherpaonnx::kEnhancementCodes.codeFor(invalid.kind), invalid.message, "");
    return;
  }
  sherpaonnx::OptionMap optionMap;
  sherpaonnx::OptionMap pathMap;
  if (!EnhancementOptionMaps(options, &optionMap, &pathMap, reject)) return;

  guard.enqueue(@"streamingEnhancement", ^{
  InitializeEnhancementEngine(
      sherpaonnx::enhancement::bridge::g_online_enhancement_engines,
      sherpaonnx::enhancement::bridge::EnhancementOnlinePipelines(), iid, optionMap, pathMap, resolve, reject,
      /*streaming=*/true);
  });
  } catch (...) {
    guard.rejectException();
  }
}

@end
