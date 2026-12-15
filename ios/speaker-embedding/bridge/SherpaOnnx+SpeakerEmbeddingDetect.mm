#include "common/DetectResultValue.h"
#include "SoValueObjC.h"
#import "../../SherpaOnnx.h"
#import "../../lifecycle/SherpaOnnxInferenceQueue.h"

#include "../core/SpeakerEmbeddingBridgeUtils.h"

#include <optional>
#include <string>
#include "SoObjC.h"

namespace {

}  // namespace

@implementation SherpaOnnx (SpeakerEmbedding)

- (void)detectSpeakerEmbeddingModel:(NSString *)modelDir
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
        sherpaonnx::speaker_embedding::bridge::ModelTypeOrAuto(modelType);

    auto result =
        sherpaonnx::DetectSpeakerEmbeddingModel(modelDirOpt, assetNameOpt, modelTypeStr, quantStr);
    resolve(SoValueToNSDictionary(sherpaonnx::BuildDetectResultValue(result)));
  } @catch (NSException *exception) {
    reject(@"SPEAKER_EMBEDDING_DETECT_FAILED",
           [NSString stringWithFormat:@"Speaker embedding detect failed: %@", exception.reason],
           nil);
  } @catch (...) {
    reject(@"SPEAKER_EMBEDDING_DETECT_FAILED", @"Native detection failed", nil);
  }
  });
}

@end
