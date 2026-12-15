#include "common/DetectResultValue.h"
#include "SoValueObjC.h"
#import "../../SherpaOnnx.h"
#import "../../lifecycle/SherpaOnnxInferenceQueue.h"

#include "../native/sherpa-onnx-validate-custom-bridge.h"
#include "sherpa-onnx-model-detect-unified.h"
#include "sherpa-onnx-validate-custom.h"

#include <map>
#include <optional>
#include <string>
#include <vector>
#include "SoObjC.h"

namespace {

std::vector<sherpaonnx::UnifiedModelDetectInput> InputsFromNSArray(NSArray *inputs) {
    std::vector<sherpaonnx::UnifiedModelDetectInput> out;
    if (inputs == nil) {
        return out;
    }
    for (id item in inputs) {
        if (![item isKindOfClass:[NSDictionary class]]) {
            continue;
        }
        NSDictionary *entry = (NSDictionary *)item;
        sherpaonnx::UnifiedModelDetectInput input;
        input.model_dir = OptionalUtf8String(entry[@"modelDir"]);
        input.asset_name = OptionalUtf8String(entry[@"assetName"]);
        auto q = OptionalUtf8String(entry[@"quantization"]);
        if (q.has_value()) {
            input.quantization = *q;
        }
        out.push_back(std::move(input));
    }
    return out;
}

}  // namespace

@implementation SherpaOnnx (ModelDetect)

- (void)detectModel:(NSString *)modelDir
          assetName:(NSString * _Nullable)assetName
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
        auto result = sherpaonnx::DetectModel(modelDirOpt, assetNameOpt, quantStr);
        resolve(SoValueToNSDictionary(sherpaonnx::BuildDetectResultValue(result)));
    } @catch (NSException *exception) {
        reject(@"DETECT_FAILED",
               [NSString stringWithFormat:@"Unified model detect failed: %@", exception.reason],
               nil);
    } @catch (...) {
        reject(@"DETECT_FAILED", @"Native detection failed", nil);
    }
  });
}

- (void)detectModelsBatch:(NSArray *)inputs
                  resolve:(RCTPromiseResolveBlock)resolve
                   reject:(RCTPromiseRejectBlock)reject
{
  SherpaOnnxRunDetect( ^{
    @try {
        auto nativeInputs = InputsFromNSArray(inputs);
        auto results = sherpaonnx::DetectModelsBatch(nativeInputs);
        NSMutableArray *out = [NSMutableArray arrayWithCapacity:results.size()];
        for (const auto &result : results) {
            [out addObject:SoValueToNSDictionary(sherpaonnx::BuildDetectResultValue(result))];
        }
        resolve(out);
    } @catch (NSException *exception) {
        reject(@"DETECT_FAILED",
               [NSString stringWithFormat:@"Unified batch model detect failed: %@", exception.reason],
               nil);
    } @catch (...) {
        reject(@"DETECT_FAILED", @"Native detection failed", nil);
    }
  });
}

- (void)validateCustomModelPaths:(NSString *)category
                       modelType:(NSString *)modelType
                           paths:(NSDictionary *)paths
                         resolve:(RCTPromiseResolveBlock)resolve
                          reject:(RCTPromiseRejectBlock)reject
{
    @try {
        if (category == nil || [category length] == 0 ||
            modelType == nil || [modelType length] == 0) {
            reject(@"DETECT_VALIDATE_FAILED", @"category and modelType are required", nil);
            return;
        }
        auto pathMap = StringMapFromDictionary(paths);
        auto result = sherpaonnx::ValidateCustomModelPaths(
            std::string([category UTF8String]),
            std::string([modelType UTF8String]),
            pathMap,
            "custom");
        resolve(sherpaonnx::detect::bridge::CustomValidationResultToDict(result));
    } @catch (NSException *exception) {
        reject(@"DETECT_VALIDATE_FAILED",
               [NSString stringWithFormat:@"Custom model path validation failed: %@", exception.reason],
               nil);
    }
}

- (void)getCustomModelPathRequirements:(NSString *)category
                             modelType:(NSString *)modelType
                               resolve:(RCTPromiseResolveBlock)resolve
                                reject:(RCTPromiseRejectBlock)reject
{
    @try {
        if (category == nil || [category length] == 0 ||
            modelType == nil || [modelType length] == 0) {
            reject(@"DETECT_VALIDATE_FAILED", @"category and modelType are required", nil);
            return;
        }
        auto requirements = sherpaonnx::GetCustomModelPathRequirements(
            std::string([category UTF8String]),
            std::string([modelType UTF8String]));
        resolve(sherpaonnx::detect::bridge::CustomPathRequirementsToDict(requirements));
    } @catch (NSException *exception) {
        reject(@"DETECT_VALIDATE_FAILED",
               [NSString stringWithFormat:@"Custom model path requirements failed: %@", exception.reason],
               nil);
    }
}

@end
