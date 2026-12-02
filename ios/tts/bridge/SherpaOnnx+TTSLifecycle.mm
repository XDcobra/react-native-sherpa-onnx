/**
 * SherpaOnnx+TTSLifecycle.mm — Sample rate, speakers, unload.
 */

#import "SherpaOnnx.h"
#import "../../lifecycle/SherpaOnnxModelLifecycleQueue.h"
#import <React/RCTLog.h>
#import <AVFoundation/AVFoundation.h>

#include "engine/TtsEngineStore.h"
#include "sherpa-onnx-tts-engine-wrapper.h"

#include <mutex>
#include <string>

@implementation SherpaOnnx (TTSLifecycle)

- (void)so_getTtsSampleRate:(NSString *)instanceId
            resolve:(RCTPromiseResolveBlock)resolve
            reject:(RCTPromiseRejectBlock)reject
{
    if (instanceId == nil || [instanceId length] == 0) {
        reject(@"TTS_INVALID_ARGUMENT", @"instanceId is required", nil);
        return;
    }
    std::string instanceIdStr = [instanceId UTF8String];
    std::lock_guard<std::mutex> lock(g_tts_mutex);
    auto it = g_tts_instances.find(instanceIdStr);
    if (it == g_tts_instances.end() || it->second->wrapper == nullptr || !it->second->wrapper->isInitialized()) {
        reject(@"TTS_NOT_INITIALIZED", @"TTS not initialized. Call initializeTts() first.", nil);
        return;
    }
    try {
        int32_t sampleRate = it->second->wrapper->getSampleRate();
        resolve(@(sampleRate));
    } catch (const std::exception &e) {
        NSString *errorMsg = [NSString stringWithFormat:@"Failed to get sample rate: %s", e.what()];
        RCTLogError(@"%@", errorMsg);
        reject(@"TTS_QUERY_FAILED", errorMsg, nil);
    } catch (...) {
        reject(@"TTS_QUERY_FAILED", @"Failed to get sample rate", nil);
    }
}

- (void)so_getTtsNumSpeakers:(NSString *)instanceId
             resolve:(RCTPromiseResolveBlock)resolve
             reject:(RCTPromiseRejectBlock)reject
{
    if (instanceId == nil || [instanceId length] == 0) {
        reject(@"TTS_INVALID_ARGUMENT", @"instanceId is required", nil);
        return;
    }
    std::string instanceIdStr = [instanceId UTF8String];
    std::lock_guard<std::mutex> lock(g_tts_mutex);
    auto it = g_tts_instances.find(instanceIdStr);
    if (it == g_tts_instances.end() || it->second->wrapper == nullptr || !it->second->wrapper->isInitialized()) {
        reject(@"TTS_NOT_INITIALIZED", @"TTS not initialized. Call initializeTts() first.", nil);
        return;
    }
    try {
        int32_t numSpeakers = it->second->wrapper->getNumSpeakers();
        resolve(@(numSpeakers));
    } catch (const std::exception &e) {
        NSString *errorMsg = [NSString stringWithFormat:@"Failed to get number of speakers: %s", e.what()];
        RCTLogError(@"%@", errorMsg);
        reject(@"TTS_QUERY_FAILED", errorMsg, nil);
    } catch (...) {
        reject(@"TTS_QUERY_FAILED", @"Failed to get number of speakers", nil);
    }
}

- (void)so_destroyTts:(NSString *)instanceId
     resolve:(RCTPromiseResolveBlock)resolve
     reject:(RCTPromiseRejectBlock)reject
{
    SherpaOnnxRunModelLifecycle(@"tts", ^{
    if (instanceId == nil || [instanceId length] == 0) {
        resolve(nil);
        return;
    }
    std::string instanceIdStr = [instanceId UTF8String];
    @try {
        // Drop map ownership only; TtsWrapper dtor/release runs when last shared_ptr
        // (e.g. live worker) is released — avoids UAF during in-flight generate.
        std::shared_ptr<TtsInstanceState> removed;
        {
            std::lock_guard<std::mutex> lock(g_tts_mutex);
            auto it = g_tts_instances.find(instanceIdStr);
            if (it != g_tts_instances.end()) {
                removed = std::move(it->second);
                g_tts_instances.erase(it);
            }
        }
        if (removed) {
            removed->sink.clear();
            removed->modelDir = nil;
            removed->modelType = nil;
            removed->provider = nil;
            removed->noiseScale = nil;
            removed->noiseScaleW = nil;
            removed->lengthScale = nil;
            removed->ruleFsts = nil;
            removed->ruleFars = nil;
            removed->maxNumSentences = nil;
            removed->silenceScale = nil;
            // Do not call wrapper->release() here — last shared_ptr drop does that.
            removed->wrapper.reset();
        }
        RCTLogInfo(@"TTS instance %@ released", instanceId);
        resolve(nil);
    } @catch (NSException *exception) {
        NSString *errorMsg = [NSString stringWithFormat:@"Exception during TTS destroy: %@", exception.reason];
        RCTLogError(@"%@", errorMsg);
        reject(@"TTS_DESTROY_FAILED", errorMsg, nil);
    } @catch (...) {
        NSString *errorMsg = [NSString stringWithFormat:@"Exception during TTS destroy: %@", @"unexpected native error"];
        RCTLogError(@"%@", errorMsg);
        reject(@"TTS_DESTROY_FAILED", errorMsg, nil);
    }
    });
}

@end
