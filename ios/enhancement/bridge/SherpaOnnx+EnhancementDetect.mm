#import "../../SherpaOnnx.h"
#import "../../lifecycle/SherpaOnnxInferenceQueue.h"
#import "../../lifecycle/SherpaOnnxModelLifecycleQueue.h"

#include "sherpa-onnx-enhancement-wrapper.h"
#include "../core/EnhancementBridgeState.h"
#include "../core/EnhancementBridgeUtils.h"

#include "sherpa-onnx-model-path-fill.h"
#include "sherpa-onnx-validate-enhancement.h"

#include <map>
#include <mutex>
#include <optional>
#include <string>
#import "../../provider/SherpaProviderErrors.h"

namespace {

std::optional<std::string> OptionalUtf8String(NSString *value) {
  if (value == nil || [value length] == 0) {
    return std::nullopt;
  }
  return std::string([value UTF8String]);
}

void FillEnhancementModelPathsFromDict(
    NSDictionary *dict,
    sherpaonnx::EnhancementModelPaths &paths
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
  sherpaonnx::FillEnhancementModelPathsFromStringMap(pathMap, paths);
}

struct EnhancementInitScalars {
  int32_t numThreads = 1;
  bool debug = false;
  std::optional<std::string> provider;
};

EnhancementInitScalars ParseEnhancementInitScalars(
    const JS::NativeSherpaOnnx::EnhancementInitBridgeOptions &options
) {
  EnhancementInitScalars scalars;
  auto numThreads = options.numThreads();
  if (numThreads.has_value()) {
    scalars.numThreads = MAX(1, (int32_t)numThreads.value());
  }
  auto debug = options.debug();
  if (debug.has_value()) {
    scalars.debug = debug.value();
  }
  scalars.provider = OptionalUtf8String(options.provider());
  return scalars;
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
    // The codegen options struct only lives for the duration of this call, so
    // copy every field into an owned local before the block runs on another queue.
    NSString *initModeValue = options.initMode();
    NSString *modelType = options.modelType();
    id pathsRaw = options.modelPaths();
    NSString *modelDir = options.modelDir();
    const EnhancementInitScalars scalars = ParseEnhancementInitScalars(options);

    SherpaOnnxRunModelLifecycle(@"enhancement", ^{
  if (instanceId == nil || [instanceId length] == 0) {
    reject(@"ENHANCEMENT_INVALID_ARGUMENT", @"instanceId is required", nil);
    return;
  }

  NSString *initMode = initModeValue;
  if (initMode == nil || [initMode length] == 0) {
    initMode = @"auto";
  }
  const bool isCustomInit = [initMode isEqualToString:@"custom"];
  const std::string instanceIdStr = [instanceId UTF8String];

  @try {
    // The model load below takes seconds; g_enhancement_mutex is held only for the swap
    // after it, so other instances stay reachable. The new engine is built on its own
    // wrapper and replaces the instance's previous one when it is done.
    auto wrapper = std::make_unique<sherpaonnx::EnhancementWrapper>();

    sherpaonnx::EnhancementInitializeResult result;
    if (isCustomInit) {
      if (modelType == nil || [modelType length] == 0 || [modelType isEqualToString:@"auto"]) {
        reject(@"ENHANCEMENT_INIT_FAILED", @"modelType is required for initMode custom", nil);
        return;
      }
      NSDictionary *pathsDict =
          [pathsRaw isKindOfClass:[NSDictionary class]] ? (NSDictionary *)pathsRaw : nil;
      if (pathsDict == nil || pathsDict.count == 0) {
        reject(@"ENHANCEMENT_INIT_FAILED", @"modelPaths is required for initMode custom", nil);
        return;
      }

      sherpaonnx::EnhancementModelPaths paths;
      FillEnhancementModelPathsFromDict(pathsDict, paths);
      result = wrapper->initializeCustom(
          std::string([modelType UTF8String]),
          paths,
          scalars.numThreads,
          scalars.provider,
          scalars.debug);
    } else {
      if (modelDir == nil || [modelDir length] == 0) {
        reject(@"ENHANCEMENT_INIT_FAILED", @"modelDir is required for initMode auto", nil);
        return;
      }
      std::string modelTypeStr = sherpaonnx::enhancement::bridge::ModelTypeOrAuto(modelType);
      result = wrapper->initialize(
          std::string([modelDir UTF8String]),
          modelTypeStr,
          scalars.numThreads,
          scalars.provider,
          scalars.debug);
    }

    {
      // A failed re-init leaves the instance uninitialized, as before; a failed first init
      // registers nothing.
      std::shared_ptr<sherpaonnx::EnhancementWrapper> replaced;
      {
        std::lock_guard<std::mutex> lock(sherpaonnx::enhancement::bridge::g_enhancement_mutex);
        auto it = sherpaonnx::enhancement::bridge::g_enhancement_instances.find(instanceIdStr);
        if (it == sherpaonnx::enhancement::bridge::g_enhancement_instances.end() && result.success) {
          it = sherpaonnx::enhancement::bridge::g_enhancement_instances
                   .emplace(instanceIdStr,
                            std::make_unique<sherpaonnx::enhancement::bridge::EnhancementInstanceState>())
                   .first;
        }
        if (it != sherpaonnx::enhancement::bridge::g_enhancement_instances.end()) {
          replaced = std::move(it->second->wrapper);
          it->second->wrapper = std::move(wrapper);
        }
      }
    }

    if (!result.success) {
      NSString *errorMsg = result.error.empty()
          ? @"Failed to initialize enhancement"
          : [NSString stringWithUTF8String:result.error.c_str()];
      if (result.outOfMemory) {
        SherpaRejectOutOfMemory(reject, @"ENHANCEMENT_OUT_OF_MEMORY", errorMsg, result.providerReport);
      } else {
        SherpaRejectInit(reject, @"ENHANCEMENT_INIT_FAILED", errorMsg, result.providerReport);
      }
      return;
    }

    NSMutableArray *detectedModelsArray = [NSMutableArray array];
    for (const auto &model : result.detectedModels) {
      [detectedModelsArray addObject:@{
        @"type": [NSString stringWithUTF8String:model.type.c_str()] ?: @"",
        @"modelDir": [NSString stringWithUTF8String:model.modelDir.c_str()] ?: @""
      }];
    }

    resolve(@{
      @"success": @YES,
      @"detectedModels": detectedModelsArray,
      @"modelType": [NSString stringWithUTF8String:result.modelType.c_str()] ?: @"unknown",
      @"sampleRate": @(result.sampleRate),
      @"executionProvider": SherpaExecutionProviderString(result.executionProvider),
      @"providerAttempts": SherpaProviderAttempts(result.providerReport)
    });
  } @catch (NSException *exception) {
    reject(@"ENHANCEMENT_INIT_FAILED",
           [NSString stringWithFormat:@"Enhancement init failed: %@", exception.reason],
           nil);
  }
    });
}

- (void)initializeStreamingEnhancement:(NSString *)instanceId
                            options:(JS::NativeSherpaOnnx::EnhancementInitBridgeOptions &)options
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
    const EnhancementInitScalars scalars = ParseEnhancementInitScalars(options);

    SherpaOnnxRunModelLifecycle(@"streamingEnhancement", ^{
  if (instanceId == nil || [instanceId length] == 0) {
    reject(@"ENHANCEMENT_INIT_FAILED", @"instanceId is required", nil);
    return;
  }

  NSString *initMode = initModeValue;
  if (initMode == nil || [initMode length] == 0) {
    initMode = @"auto";
  }
  const bool isCustomInit = [initMode isEqualToString:@"custom"];
  const std::string instanceIdStr = [instanceId UTF8String];

  @try {
    // The model load below takes seconds; g_enhancement_mutex is held only for the swap
    // after it, so other instances stay reachable. The new engine is built on its own
    // wrapper and replaces the instance's previous one when it is done.
    auto wrapper = std::make_shared<sherpaonnx::OnlineEnhancementWrapper>();

    sherpaonnx::EnhancementInitializeResult result;
    if (isCustomInit) {
      if (modelType == nil || [modelType length] == 0 || [modelType isEqualToString:@"auto"]) {
        reject(@"ENHANCEMENT_INIT_FAILED", @"modelType is required for initMode custom", nil);
        return;
      }
      NSDictionary *pathsDict =
          [pathsRaw isKindOfClass:[NSDictionary class]] ? (NSDictionary *)pathsRaw : nil;
      if (pathsDict == nil || pathsDict.count == 0) {
        reject(@"ENHANCEMENT_INIT_FAILED", @"modelPaths is required for initMode custom", nil);
        return;
      }

      sherpaonnx::EnhancementModelPaths paths;
      FillEnhancementModelPathsFromDict(pathsDict, paths);
      result = wrapper->initializeCustom(
          std::string([modelType UTF8String]),
          paths,
          scalars.numThreads,
          scalars.provider,
          scalars.debug);
    } else {
      if (modelDir == nil || [modelDir length] == 0) {
        reject(@"ENHANCEMENT_INIT_FAILED", @"modelDir is required for initMode auto", nil);
        return;
      }
      std::string modelTypeStr = sherpaonnx::enhancement::bridge::ModelTypeOrAuto(modelType);
      result = wrapper->initialize(
          std::string([modelDir UTF8String]),
          modelTypeStr,
          scalars.numThreads,
          scalars.provider,
          scalars.debug);
    }

    {
      // A failed re-init leaves the instance uninitialized, as before; a failed first init
      // registers nothing.
      std::shared_ptr<sherpaonnx::OnlineEnhancementWrapper> replaced;
      {
        std::lock_guard<std::mutex> lock(sherpaonnx::enhancement::bridge::g_enhancement_mutex);
        auto it = sherpaonnx::enhancement::bridge::g_online_enhancement_instances.find(instanceIdStr);
        if (it == sherpaonnx::enhancement::bridge::g_online_enhancement_instances.end() && result.success) {
          it = sherpaonnx::enhancement::bridge::g_online_enhancement_instances
                   .emplace(instanceIdStr,
                            std::make_unique<sherpaonnx::enhancement::bridge::OnlineEnhancementInstanceState>())
                   .first;
        }
        if (it != sherpaonnx::enhancement::bridge::g_online_enhancement_instances.end()) {
          replaced = std::move(it->second->wrapper);
          it->second->wrapper = std::move(wrapper);
        }
      }
    }

    if (!result.success) {
      NSString *errorMsg = result.error.empty()
          ? @"Failed to initialize online enhancement"
          : [NSString stringWithUTF8String:result.error.c_str()];
      if (result.outOfMemory) {
        SherpaRejectOutOfMemory(reject, @"ENHANCEMENT_OUT_OF_MEMORY", errorMsg, result.providerReport);
      } else {
        SherpaRejectInit(reject, @"ENHANCEMENT_INIT_FAILED", errorMsg, result.providerReport);
      }
      return;
    }

    resolve(@{
      @"success": @YES,
      @"modelType": [NSString stringWithUTF8String:result.modelType.c_str()] ?: @"unknown",
      @"sampleRate": @(result.sampleRate),
      @"frameShiftInSamples": @(result.frameShiftInSamples),
      @"executionProvider": SherpaExecutionProviderString(result.executionProvider),
      @"providerAttempts": SherpaProviderAttempts(result.providerReport)
    });
  } @catch (NSException *exception) {
    reject(@"ENHANCEMENT_INIT_FAILED",
           [NSString stringWithFormat:@"Online enhancement init failed: %@", exception.reason],
           nil);
  }
    });
}

@end
