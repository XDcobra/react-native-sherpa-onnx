#import "../../SherpaOnnx.h"
#import "../../lifecycle/SherpaOnnxInferenceQueue.h"

#include "../core/PunctuationBridgeUtils.h"

#include <optional>
#include <string>

namespace {

std::optional<std::string> OptionalUtf8String(NSString *value) {
  if (value == nil || [value length] == 0) {
    return std::nullopt;
  }
  return std::string([value UTF8String]);
}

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
    resolve(sherpaonnx::punctuation::bridge::PunctuationDetectResultToDict(result));
  } @catch (NSException *exception) {
    reject(@"PUNCTUATION_DETECT_FAILED",
           [NSString stringWithFormat:@"Punctuation detect failed: %@", exception.reason],
           nil);
  }
  });
}

@end
