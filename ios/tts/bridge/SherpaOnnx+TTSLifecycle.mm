/**
 * SherpaOnnx+TTSLifecycle.mm — Sample rate, speakers, unload. Each is one leased read or one
 * registry call of the shared engine registry; the shared C++ names the code of every failure
 * (the TTS code row).
 */

#import "SherpaOnnx.h"
#import "../../lifecycle/SherpaOnnxModelLifecycleQueue.h"
#import <React/RCTLog.h>

#include "engine/TtsEngineStore.h"

#include <string>

@implementation SherpaOnnx (TTSLifecycle)

- (void)so_getTtsSampleRate:(NSString *)instanceId
            resolve:(RCTPromiseResolveBlock)resolve
            reject:(RCTPromiseRejectBlock)reject
{
    TtsLease lease = AcquireTtsOrReject(TtsInstanceIdOf(instanceId), reject);
    if (!lease) return;
    resolve(@(lease->getSampleRate()));
}

- (void)so_getTtsNumSpeakers:(NSString *)instanceId
             resolve:(RCTPromiseResolveBlock)resolve
             reject:(RCTPromiseRejectBlock)reject
{
    TtsLease lease = AcquireTtsOrReject(TtsInstanceIdOf(instanceId), reject);
    if (!lease) return;
    resolve(@(lease->getNumSpeakers()));
}

// Destroy: the registry closes the id, the live pipeline of the id stops (quiesce), the uses
// drain, the engine is released and the id dropped (an uninitialized id too). An unknown id
// resolves; a blank id is TTS_INVALID_ARGUMENT, an init of the id running is TTS_INSTANCE_BUSY.
- (void)so_destroyTts:(NSString *)instanceId
     resolve:(RCTPromiseResolveBlock)resolve
     reject:(RCTPromiseRejectBlock)reject
{
    const std::string iid = TtsInstanceIdOf(instanceId);
    SherpaOnnxRunModelLifecycle(@"tts", ^{
        const sherpaonnx::SoRegistryStatus status =
            g_tts_engines.remove(iid, [&] { TtsLivePipelines().stopActive(iid); });
        if (status == sherpaonnx::SoRegistryStatus::kOk) {
            RCTLogInfo(@"TTS instance %@ released", instanceId);
        }
        if (status == sherpaonnx::SoRegistryStatus::kOk || status == sherpaonnx::SoRegistryStatus::kNotFound) {
            resolve(nil);
            return;
        }
        RejectTtsError(reject, sherpaonnx::SoRegistryError(status, "TTS", iid));
    });
}

@end
