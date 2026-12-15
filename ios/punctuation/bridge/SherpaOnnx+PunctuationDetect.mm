#include "common/DetectResultValue.h"
#include "SoValueObjC.h"
#import "../../SherpaOnnx.h"
#import "../../lifecycle/SherpaOnnxInferenceQueue.h"

#include "../core/PunctuationBridgeUtils.h"

#include <optional>
#include <string>
#include "SoObjC.h"

namespace {

}  // namespace

@implementation SherpaOnnx (Punctuation)

- (void)detectPunctuationModel:(NSString *)modelDir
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
    std::string modelTypeStr = sherpaonnx::punctuation::bridge::ModelTypeOrAuto(modelType);

    auto result = sherpaonnx::DetectPunctuationModel(modelDirOpt, assetNameOpt, modelTypeStr, quantStr);
    resolve(SoValueToNSDictionary(sherpaonnx::BuildDetectResultValue(result)));
  } @catch (NSException *exception) {
    reject(@"PUNCTUATION_DETECT_FAILED",
           [NSString stringWithFormat:@"Punctuation detect failed: %@", exception.reason],
           nil);
  } @catch (...) {
    reject(@"PUNCTUATION_DETECT_FAILED", @"Native detection failed", nil);
  }
  });
}

@end
