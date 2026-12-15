/**
 * SherpaOnnx+TTSLifecycle.mm — Sample rate, speakers, unload. Each is one leased read or one
 * registry call of the shared engine registry; the shared C++ names the code of every failure
 * (the TTS code row).
 */

#import "SherpaOnnx.h"
#include "SoLifecycleGuard.h"
#import <React/RCTLog.h>

#include "engine/TtsEngineStore.h"

#include <string>
#include "SoObjC.h"
#include "SoReject.h"

@implementation SherpaOnnx (TTSLifecycle)

- (void)so_getTtsSampleRate:(NSString *)instanceId
            resolve:(RCTPromiseResolveBlock)resolve
            reject:(RCTPromiseRejectBlock)reject
{
    TtsLease lease = AcquireTtsOrReject(InstanceIdOf(instanceId), reject);
    if (!lease) return;
    resolve(@(lease->getSampleRate()));
}

- (void)so_getTtsNumSpeakers:(NSString *)instanceId
             resolve:(RCTPromiseResolveBlock)resolve
             reject:(RCTPromiseRejectBlock)reject
{
    TtsLease lease = AcquireTtsOrReject(InstanceIdOf(instanceId), reject);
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
  const SoLifecycleGuard guard{reject, sherpaonnx::kTtsCodes, SoLifecycleGuard::Destroy};
  try {
    const std::string iid = InstanceIdOf(instanceId);
    guard.enqueue(@"tts", ^{
        sherpaonnx::SoRegistryStatus status = sherpaonnx::SoRegistryStatus::kOk;
  if (!SoRemoveOrReject(reject, sherpaonnx::kTtsCodes, g_tts_engines, iid,
                        [&] {
                TtsLivePipelines().stopActive(iid);
                sherpaonnx::TtsRuns().StopAll(iid);
            }, &status)) {
    return;
  }
        if (status == sherpaonnx::SoRegistryStatus::kOk) {
            RCTLogInfo(@"TTS instance %@ released", instanceId);
        }
        if (status == sherpaonnx::SoRegistryStatus::kOk || status == sherpaonnx::SoRegistryStatus::kNotFound) {
            resolve(nil);
            return;
        }
        SoRejectInitError(reject, sherpaonnx::kTtsCodes, sherpaonnx::SoRegistryError(status, "TTS", iid));
    });
  } catch (...) {
    guard.rejectException();
  }
}

@end
