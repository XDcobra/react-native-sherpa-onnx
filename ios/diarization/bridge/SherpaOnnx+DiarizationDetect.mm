#include "common/DetectResultValue.h"
#include "SoValueObjC.h"
#import "../../SherpaOnnx.h"
#import "../../lifecycle/SherpaOnnxInferenceQueue.h"

#include "../core/DiarizationBridgeUtils.h"

#include <optional>
#include <string>
#include "SoObjC.h"

namespace {

}  // namespace

@implementation SherpaOnnx (Diarization)

- (void)detectDiarizationModel:(NSString *)modelDir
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
        sherpaonnx::diarization::bridge::ModelTypeOrAuto(modelType);

    auto result =
        sherpaonnx::DetectDiarizationModel(modelDirOpt, assetNameOpt, modelTypeStr, quantStr);
    resolve(SoValueToNSDictionary(sherpaonnx::BuildDetectResultValue(result)));
  } @catch (NSException *exception) {
    reject(@"DIARIZATION_DETECT_FAILED",
           [NSString stringWithFormat:@"Diarization detect failed: %@", exception.reason],
           nil);
  } @catch (...) {
    reject(@"DIARIZATION_DETECT_FAILED", @"Native detection failed", nil);
  }
  });
}

@end
