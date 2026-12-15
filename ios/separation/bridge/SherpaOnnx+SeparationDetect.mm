#include "common/DetectResultValue.h"
#include "SoValueObjC.h"
#import "../../SherpaOnnx.h"
#import "../../lifecycle/SherpaOnnxInferenceQueue.h"

#include "sherpa-onnx-model-detect.h"

#include <optional>
#include <string>
#include "SoObjC.h"

namespace {

std::string ModelTypeOrAuto(NSString *modelType) {
  if (modelType == nil || [modelType length] == 0) {
    return "auto";
  }
  return std::string([modelType UTF8String]);
}

}  // namespace

@implementation SherpaOnnx (Separation)

- (void)detectSeparationModel:(NSString *)modelDir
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
    std::string modelTypeStr = ModelTypeOrAuto(modelType);

    auto result = sherpaonnx::DetectSeparationModel(modelDirOpt, assetNameOpt, modelTypeStr, quantStr);
    resolve(SoValueToNSDictionary(sherpaonnx::BuildDetectResultValue(result)));
  } @catch (NSException *exception) {
    reject(@"SEPARATION_DETECT_FAILED",
           [NSString stringWithFormat:@"Separation detect failed: %@", exception.reason],
           nil);
  } @catch (...) {
    reject(@"SEPARATION_DETECT_FAILED", @"Native detection failed", nil);
  }
  });
}

@end
