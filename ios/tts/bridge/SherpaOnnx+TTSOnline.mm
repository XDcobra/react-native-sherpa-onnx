#import "../../SherpaOnnx.h"
#import "../../lifecycle/SherpaOnnxPipelineControlQueue.h"
#include "engine/TtsEngineStore.h"
#include "pipeline/TtsOfflineLivePipelineWorker.h"
#include "options/TtsGenerationOptionsHelpers.h"
#include "../../pipeline/bridge/SherpaOnnx+StreamingPipelineCompletion.h"
#include "../../pipeline/core/SherpaOnnx+StreamingPipeline.h"
#include "AudioRegistry.h"
#include "LiveStartCodes.h"
#include "SoReject.h"
#include "TextRegistry.h"
#include "SegmentRegistry.h"
#include "PaLiveEntry.h"

// Instance → active pipeline tracking
static std::unordered_map<std::string, std::string> g_tts_instance_to_pipeline;
static std::mutex g_tts_pipeline_mutex;

@interface SherpaOnnx (TTSOnlineInternal)
- (void)so_createPcmPlayer:(NSString *)playerId
          audioBufferId:(NSString *)audioBufferId
              volume:(double)volume
           startAtUs:(double)startAtUs
            autoplay:(BOOL)autoplay
                     resolve:(RCTPromiseResolveBlock)resolve
                      reject:(RCTPromiseRejectBlock)reject;
- (void)so_pausePcmPlayer:(NSString *)playerId
                   resolve:(RCTPromiseResolveBlock)resolve
                    reject:(RCTPromiseRejectBlock)reject;
- (void)so_resumePcmPlayer:(NSString *)playerId
                    resolve:(RCTPromiseResolveBlock)resolve
                     reject:(RCTPromiseRejectBlock)reject;
- (void)so_seekPcmPlayer:(NSString *)playerId
              positionUs:(double)positionUs
                 resolve:(RCTPromiseResolveBlock)resolve
                  reject:(RCTPromiseRejectBlock)reject;
- (void)so_restartPcmPlayer:(NSString *)playerId
                     resolve:(RCTPromiseResolveBlock)resolve
                      reject:(RCTPromiseRejectBlock)reject;
- (void)so_getPcmPlayerStatus:(NSString *)playerId
                      resolve:(RCTPromiseResolveBlock)resolve
                       reject:(RCTPromiseRejectBlock)reject;
- (void)so_destroyPcmPlayer:(NSString *)playerId
                      resolve:(RCTPromiseResolveBlock)resolve
                       reject:(RCTPromiseRejectBlock)reject;
- (void)so_listAvailableOutputDevicesResolve:(RCTPromiseResolveBlock)resolve
                                       reject:(RCTPromiseRejectBlock)reject;
@end

@implementation SherpaOnnx (TTSOnline)

- (void)startTtsOfflineLivePipeline:(NSString *)instanceId
                textInLiveBufferId:(NSString *)textInLiveBufferId
               audioOutLiveBufferId:(NSString *)audioOutLiveBufferId
                            options:(JS::NativeSherpaOnnx::SpecStartTtsOfflineLivePipelineOptions &)options
                            resolve:(RCTPromiseResolveBlock)resolve
                             reject:(RCTPromiseRejectBlock)reject
{
  // The codegen options struct only lives for the duration of this call, so
  // copy every field into an owned local before the block runs on another queue.
  const auto attachedSegmentationEngineIdValue = options.attachedSegmentationEngineId();
  const auto segmentLiveBufferIdValue = options.segmentLiveBufferId();
  const auto sidValue = options.sid();
  const auto speedValue = options.speed();
  const auto langValue = options.lang();
  const auto numStepsValue = options.numSteps();
  const auto referenceAudioBufferIdValue = options.referenceAudioBufferId();
  const auto referenceTextValue = options.referenceText();
  const auto silenceScaleValue = options.silenceScale();
  const auto phonemeCodepointsValue = options.phonemeCodepoints();
  const auto tokensValue = options.tokens();

  SherpaOnnxRunPipelineStart(@"tts", @"TTS_OFFLINE_LIVE_PIPELINE_FAILED", reject, ^{
    if (!instanceId || [instanceId length] == 0) {
        reject(@"TTS_PIPELINE_INSTANCE_NOT_FOUND", @"TTS engine instance not found", nil);
        return;
    }
    if (!textInLiveBufferId || [textInLiveBufferId length] == 0) {
        reject(@"TTS_BUFFER_NOT_FOUND", @"Input live text buffer id is required", nil);
        return;
    }
    if (!audioOutLiveBufferId || [audioOutLiveBufferId length] == 0) {
        reject(@"TTS_BUFFER_NOT_FOUND", @"Output live audio buffer id is required", nil);
        return;
    }

    NSString *attachedSegmentationEngineId = attachedSegmentationEngineIdValue;
    if (attachedSegmentationEngineId == nil || [attachedSegmentationEngineId length] == 0) {
        reject(@"PIPELINE_OFFLINE_SEGMENTATION_REQUIRED", @"PIPELINE_OFFLINE_SEGMENTATION_REQUIRED: options.attachedSegmentationEngineId is required", nil);
        return;
    }
    NSString *segmentLiveBufferId = segmentLiveBufferIdValue;
    if (segmentLiveBufferId == nil || [segmentLiveBufferId length] == 0) {
        reject(@"PIPELINE_OFFLINE_SEGMENTATION_REQUIRED", @"PIPELINE_OFFLINE_SEGMENTATION_REQUIRED: options.segmentLiveBufferId is required", nil);
        return;
    }

    std::string instanceKey = [instanceId UTF8String];
    std::string textBufferKey = [textInLiveBufferId UTF8String];
    std::string audioBufferKey = [audioOutLiveBufferId UTF8String];
    std::string attachedEngineKey = [attachedSegmentationEngineId UTF8String];
    std::string segmentBufferKey =
      segmentLiveBufferId ? std::string([segmentLiveBufferId UTF8String]) : "";

    std::shared_ptr<TtsInstanceState> inst;
    {
        std::lock_guard<std::mutex> lock(g_tts_mutex);
        auto it = g_tts_instances.find(instanceKey);
        if (it == g_tts_instances.end() || !it->second || !it->second->wrapper || !it->second->wrapper->isInitialized()) {
            reject(@"TTS_PIPELINE_INSTANCE_NOT_FOUND",
                   [NSString stringWithFormat:@"TTS engine instance not found: %@", instanceId], nil);
            return;
        }
        inst = it->second;
    }

    // A rate of 0 never means "any rate": an engine without one is gone.
    const int ttsSampleRate = inst->wrapper->getSampleRate();
    if (ttsSampleRate <= 0) {
        reject(@"TTS_PIPELINE_INSTANCE_NOT_FOUND",
               [NSString stringWithFormat:@"TTS engine instance not found: %@", instanceId], nil);
        return;
    }

    // Buffers, in one shared check (lookup, moved, kind, state, output rate; no cursor: the
    // worker reads committed text segments). In-roles first: text in, the optional segment
    // buffer, audio out.
    const BufSpec specs[] = {
        {sobuf::BufKind::LiveText, sobuf::Role::In, sobuf::Need::Recording},
        {sobuf::BufKind::LiveSeg, sobuf::Role::In, sobuf::Need::Any, {}, false,
         /*optional=*/true},
        {sobuf::BufKind::LiveAudio, sobuf::Role::Out, sobuf::Need::Recording, {ttsSampleRate, 0}},
    };
    const std::string ids[] = {textBufferKey, segmentBufferKey, audioBufferKey};
    StartLease lease;
    if (SoRejectIfFailed(buf_acquire_start(so_start_codes::kTts, specs, ids, 3, &lease),
                         reject)) {
        return;
    }

    // Busy, after the buffers: a running pipeline of the instance refuses the start; a finished
    // one is dropped. The reject runs with no lock held.
    bool alreadyRunning = false;
    {
        std::lock_guard<std::mutex> tpLock(g_tts_pipeline_mutex);
        auto pit = g_tts_instance_to_pipeline.find(instanceKey);
        if (pit != g_tts_instance_to_pipeline.end()) {
            std::string existingPipelineId = pit->second;
            std::shared_ptr<StreamingPipelineWorker> staleWorker;
            {
                std::lock_guard<std::mutex> lock(g_streaming_pipeline_mutex);
                auto it = g_streaming_pipelines.find(existingPipelineId);
                if (it != g_streaming_pipelines.end()) {
                    if (it->second && it->second->isRunning()) {
                        alreadyRunning = true;
                    } else {
                        staleWorker = it->second;
                        g_streaming_pipelines.erase(it);
                    }
                }
            }
            if (!alreadyRunning) {
                if (staleWorker) {
                    so_record_stopped_streaming_pipeline(existingPipelineId, staleWorker);
                    staleWorker->release();
                }
                g_tts_instance_to_pipeline.erase(pit);
            }
        }
    }
    if (alreadyRunning) {
        reject(@"TTS_PIPELINE_ALREADY_RUNNING",
               [NSString stringWithFormat:@"TTS pipeline already running for instance %@", instanceId],
               nil);
        return;
    }

    int32_t defaultSid = 0;
    float defaultSpeed = 1.0f;
    if (auto sidOpt = sidValue) defaultSid = static_cast<int32_t>(sidOpt.value());
    if (auto speedOpt = speedValue) defaultSpeed = static_cast<float>(speedOpt.value());

    std::optional<std::string> defaultLang;
    NSString *langStr = langValue;
    if (langStr != nil && [langStr length] > 0) {
        defaultLang = std::string([langStr UTF8String]);
    }

    std::optional<int32_t> defaultNumSteps;
    if (auto stepsOpt = numStepsValue) {
        defaultNumSteps = static_cast<int32_t>(stepsOpt.value());
    }

    std::optional<sherpaonnx::VoiceCloneOptions> voiceClone;
    NSString *refBufferId = referenceAudioBufferIdValue;
    if (refBufferId != nil && [refBufferId length] > 0) {
        auto modelKind = inst->wrapper->getModelKind();
        if (modelKind != sherpaonnx::TtsModelKind::kPocket) {
            reject(@"TTS_PIPELINE_VOICE_CLONE_UNSUPPORTED",
                   @"Voice cloning in pipeline mode is only supported for Pocket TTS", nil);
            return;
        }
        PaOfflineSampleView refView;
        std::string refErrCode;
        std::string refErrMsg;
        if (!pa_acquire_offline_sample_view(std::string([refBufferId UTF8String]), -1, -1, &refView,
                                            &refErrCode, &refErrMsg) ||
            refView.count == 0 || refView.data == nullptr) {
            reject(@"TTS_PIPELINE_VOICE_CLONE_REF_NOT_FOUND",
                   [NSString stringWithFormat:@"Reference audio buffer not found: %@", refBufferId], nil);
            return;
        }

        sherpaonnx::VoiceCloneOptions clone;
        clone.reference_pcm = refView.data;
        clone.reference_pcm_count = static_cast<int32_t>(refView.count);
        clone.reference_keepalive = refView.entry;
        clone.reference_sample_rate = static_cast<int32_t>(refView.sampleRate);
        NSString *refText = referenceTextValue;
        clone.reference_text = refText != nil ? std::string([refText UTF8String] ?: "") : "";
        if (auto silenceOpt = silenceScaleValue) {
            clone.silence_scale = static_cast<float>(silenceOpt.value());
        } else {
            clone.silence_scale = 0.2f;
        }
        if (defaultNumSteps.has_value()) {
            clone.num_steps = *defaultNumSteps;
            clone.apply_num_steps = true;
        } else {
            clone.num_steps = kDefaultVoiceCloneNumSteps;
        }
        clone.phoneme_codepoints = PhonemeCodepointsFromId(phonemeCodepointsValue);
        clone.tokens = TokensFromId(tokensValue);
        voiceClone = std::move(clone);
    } else if (defaultNumSteps.has_value()) {
        auto modelKind = inst->wrapper->getModelKind();
        if (!TtsModelKindSupportsNumSteps(modelKind)) {
            reject(@"TTS_NUM_STEPS_UNSUPPORTED",
                   [NSString stringWithFormat:
                    @"numSteps is not supported for model type \"%@\". Supported: supertonic, zipvoice, pocket.",
                    @(sherpaonnx::TtsModelKindToString(modelKind))],
                   nil);
            return;
        }
        if (TtsModelKindRequiresVoiceCloneForNumSteps(modelKind)) {
            reject(@"TTS_NUM_STEPS_REQUIRES_VOICE_CLONE",
                   [NSString stringWithFormat:
                    @"numSteps for \"%@\" requires voiceClone.referenceAudio (referenceAudioBufferId).",
                    @(sherpaonnx::TtsModelKindToString(modelKind))],
                   nil);
            return;
        }
    }

    try {
        std::string pipelineId = std::string("tts_offline_live_") +
          std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        auto worker = std::make_shared<TtsOfflineLivePipelineWorker>(
          pipelineId,
          attachedEngineKey,
          lease.liveText(0),
          lease.liveAudio(2),
          inst->wrapper,
          defaultSid,
          defaultSpeed,
          std::move(voiceClone),
          std::move(defaultLang),
          std::move(defaultNumSteps),
          PhonemeCodepointsFromId(phonemeCodepointsValue),
          TokensFromId(tokensValue)
        );

        // A start() that throws leaves no registered pipeline behind.
        so_register_and_start_streaming_pipeline(self, pipelineId, worker);

        {
            std::lock_guard<std::mutex> tpLock(g_tts_pipeline_mutex);
            g_tts_instance_to_pipeline[instanceKey] = pipelineId;
        }
        resolve(@{ @"pipelineId": [NSString stringWithUTF8String:pipelineId.c_str()] ?: @"" });
    } catch (const std::exception &e) {
        reject(@"TTS_OFFLINE_LIVE_PIPELINE_FAILED", [NSString stringWithUTF8String:e.what()], nil);
    } catch (...) {
        reject(@"TTS_OFFLINE_LIVE_PIPELINE_FAILED", @"Failed to start offline live TTS pipeline", nil);
    }
  });
}

- (void)createPcmPlayer:(NSString *)playerId
         audioBufferId:(NSString *)audioBufferId
              volume:(double)volume
           startAtUs:(double)startAtUs
            autoplay:(BOOL)autoplay
                  resolve:(RCTPromiseResolveBlock)resolve
                   reject:(RCTPromiseRejectBlock)reject {
  [self so_createPcmPlayer:playerId
          audioBufferId:audioBufferId
              volume:volume
           startAtUs:startAtUs
            autoplay:autoplay
                    resolve:resolve
                     reject:reject];
}

- (void)listAvailableOutputDevices:(RCTPromiseResolveBlock)resolve
                             reject:(RCTPromiseRejectBlock)reject {
  [self so_listAvailableOutputDevicesResolve:resolve reject:reject];
}

- (void)pausePcmPlayer:(NSString *)playerId
               resolve:(RCTPromiseResolveBlock)resolve
                reject:(RCTPromiseRejectBlock)reject {
  [self so_pausePcmPlayer:playerId resolve:resolve reject:reject];
}

- (void)resumePcmPlayer:(NSString *)playerId
                resolve:(RCTPromiseResolveBlock)resolve
                 reject:(RCTPromiseRejectBlock)reject {
  [self so_resumePcmPlayer:playerId resolve:resolve reject:reject];
}

- (void)seekPcmPlayer:(NSString *)playerId
           positionUs:(double)positionUs
              resolve:(RCTPromiseResolveBlock)resolve
               reject:(RCTPromiseRejectBlock)reject {
  [self so_seekPcmPlayer:playerId positionUs:positionUs resolve:resolve reject:reject];
}

- (void)restartPcmPlayer:(NSString *)playerId
                 resolve:(RCTPromiseResolveBlock)resolve
                  reject:(RCTPromiseRejectBlock)reject {
  [self so_restartPcmPlayer:playerId resolve:resolve reject:reject];
}

- (void)getPcmPlayerStatus:(NSString *)playerId
                   resolve:(RCTPromiseResolveBlock)resolve
                    reject:(RCTPromiseRejectBlock)reject {
  [self so_getPcmPlayerStatus:playerId resolve:resolve reject:reject];
}

- (void)destroyPcmPlayer:(NSString *)playerId
                  resolve:(RCTPromiseResolveBlock)resolve
                   reject:(RCTPromiseRejectBlock)reject {
  [self so_destroyPcmPlayer:playerId resolve:resolve reject:reject];
}

@end
