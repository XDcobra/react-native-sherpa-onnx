#import "SherpaOnnx.h"
#import "../../provider/SherpaProviderErrors.h"
#import "../../lifecycle/SherpaOnnxInferenceQueue.h"

@interface SherpaOnnx (TTSCommonInternal)
- (void)so_initializeTts:(NSString *)instanceId
                 options:(JS::NativeSherpaOnnx::TtsInitBridgeOptions &)options
                 resolve:(RCTPromiseResolveBlock)resolve
                  reject:(RCTPromiseRejectBlock)reject;
- (void)so_detectTtsModel:(NSString *)modelDir
                assetName:(NSString *)assetName
                modelType:(NSString *)modelType
             quantization:(NSString *)quantization
                  resolve:(RCTPromiseResolveBlock)resolve
                   reject:(RCTPromiseRejectBlock)reject;
- (void)so_getTtsSampleRate:(NSString *)instanceId
                     resolve:(RCTPromiseResolveBlock)resolve
                      reject:(RCTPromiseRejectBlock)reject;
- (void)so_getTtsNumSpeakers:(NSString *)instanceId
                      resolve:(RCTPromiseResolveBlock)resolve
                       reject:(RCTPromiseRejectBlock)reject;
- (void)so_destroyTts:(NSString *)instanceId
               resolve:(RCTPromiseResolveBlock)resolve
                reject:(RCTPromiseRejectBlock)reject;
@end

@implementation SherpaOnnx (TTSCommon)

- (void)initializeTts:(NSString *)instanceId
              options:(JS::NativeSherpaOnnx::TtsInitBridgeOptions &)options
              resolve:(RCTPromiseResolveBlock)resolve
               reject:(RCTPromiseRejectBlock)reject {
  reject = SherpaInitReject(reject);
  [self so_initializeTts:instanceId options:options resolve:resolve reject:reject];
}

- (void)detectTtsModel:(NSString *)modelDir
             assetName:(NSString * _Nullable)assetName
             modelType:(NSString * _Nullable)modelType
          quantization:(NSString * _Nullable)quantization
               resolve:(RCTPromiseResolveBlock)resolve
                reject:(RCTPromiseRejectBlock)reject {
  SherpaOnnxRunDetect( ^{
  [self so_detectTtsModel:modelDir assetName:assetName modelType:modelType quantization:quantization resolve:resolve reject:reject];
  });
}

- (void)getTtsSampleRate:(NSString *)instanceId
                 resolve:(RCTPromiseResolveBlock)resolve
                  reject:(RCTPromiseRejectBlock)reject {
  [self so_getTtsSampleRate:instanceId resolve:resolve reject:reject];
}

- (void)getTtsNumSpeakers:(NSString *)instanceId
                    resolve:(RCTPromiseResolveBlock)resolve
                     reject:(RCTPromiseRejectBlock)reject {
  [self so_getTtsNumSpeakers:instanceId resolve:resolve reject:reject];
}

- (void)destroyTts:(NSString *)instanceId
           resolve:(RCTPromiseResolveBlock)resolve
            reject:(RCTPromiseRejectBlock)reject {
  [self so_destroyTts:instanceId resolve:resolve reject:reject];
}

@end
