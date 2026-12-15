#include "common/DetectResultValue.h"
#include "SoValueObjC.h"
#import "../../SherpaOnnx.h"
#import "../../lifecycle/SherpaOnnxInferenceQueue.h"

#include "sherpa-onnx-model-detect.h"

#include <optional>
#include <string>

namespace {

std::optional<std::string> OptionalUtf8(NSString *value) {
  if (value == nil || [value length] == 0) return std::nullopt;
  return std::string([value UTF8String]);
}

}  // namespace

@implementation SherpaOnnx (AudioTaggingDetect)

- (void)detectAudioTaggingModel:(NSString *)modelDir
                      assetName:(NSString * _Nullable)assetName
                      modelType:(NSString * _Nullable)modelType
                   quantization:(NSString * _Nullable)quantization
                        resolve:(RCTPromiseResolveBlock)resolve
                         reject:(RCTPromiseRejectBlock)reject
{
  SherpaOnnxRunDetect( ^{
  @try {
    const auto result = sherpaonnx::DetectAudioTaggingModel(
        OptionalUtf8(modelDir),
        OptionalUtf8(assetName),
        modelType != nil && [modelType length] > 0
            ? std::string([modelType UTF8String]) : "auto",
        quantization != nil ? std::string([quantization UTF8String]) : "");

    resolve(SoValueToNSDictionary(sherpaonnx::BuildDetectResultValue(result)));
  } @catch (NSException *exception) {
    reject(@"AUDIO_TAGGING_DETECT_FAILED",
           [NSString stringWithFormat:@"Audio tagging detect failed: %@", exception.reason],
           nil);
  } @catch (...) {
    reject(@"AUDIO_TAGGING_DETECT_FAILED", @"Native detection failed", nil);
  }
  });
}

@end
