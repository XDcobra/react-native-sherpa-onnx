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

// Destroy (deferred free): the id is gone at once and the live pipeline of the id stops
// (quiesce), as do its batch generations that have an operationId (they reject TTS_CANCELLED); the engine is released when the last use of it ends (at once when nobody uses it).
// It never waits and is never TTS_INSTANCE_BUSY: an unknown id resolves, a blank id is
// TTS_INVALID_ARGUMENT.
- (void)so_destroyTts:(NSString *)instanceId
     resolve:(RCTPromiseResolveBlock)resolve
     reject:(RCTPromiseRejectBlock)reject
{
    const std::string iid = TtsInstanceIdOf(instanceId);
    SherpaOnnxRunModelLifecycle(@"tts", ^{
        const sherpaonnx::SoRegistryStatus status =
            g_tts_engines.remove(iid, [&] {
                TtsLivePipelines().stopActive(iid);
                sherpaonnx::TtsRuns().StopAll(iid);
            });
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
