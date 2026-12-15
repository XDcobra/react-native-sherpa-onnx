#include "common/DetectResultValue.h"
#include "SoValueObjC.h"
#import "../../SherpaOnnx.h"
#import "../../lifecycle/SherpaOnnxInferenceQueue.h"

#include "../core/LanguageIdBridgeUtils.h"

#include <optional>
#include <string>
#include "SoObjC.h"

namespace {

}  // namespace

@implementation SherpaOnnx (LanguageId)

- (void)detectLanguageIdModel:(NSString *)modelDir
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
    std::string modelTypeStr =
        sherpaonnx::language_id::bridge::ModelTypeOrAuto(modelType);

    auto result =
        sherpaonnx::DetectLanguageIdModel(modelDirOpt, assetNameOpt, modelTypeStr, quantStr);
    resolve(SoValueToNSDictionary(sherpaonnx::BuildDetectResultValue(result)));
  } @catch (NSException *exception) {
    reject(@"LANGUAGE_ID_DETECT_FAILED",
           [NSString stringWithFormat:@"Language ID detect failed: %@", exception.reason],
           nil);
  } @catch (...) {
    reject(@"LANGUAGE_ID_DETECT_FAILED", @"Native detection failed", nil);
  }
  });
}

@end
