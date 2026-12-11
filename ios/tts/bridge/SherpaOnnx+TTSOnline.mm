#import "../../SherpaOnnx.h"
#import "../../lifecycle/SherpaOnnxPipelineControlQueue.h"
#include "engine/TtsEngineStore.h"
#include "pipeline/TtsOfflineLivePipelineWorker.h"
#include "options/TtsGenerationOptionsHelpers.h"
#include "../../pipeline/bridge/SherpaOnnx+StreamingPipelineCompletion.h"
#include "../../pipeline/core/SherpaOnnx+StreamingPipeline.h"
#include "AudioRegistry.h"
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
        reject(@"TTS_PIPELINE_TEXT_BUFFER_NOT_FOUND", @"Input live text buffer id is required", nil);
        return;
    }
    if (!audioOutLiveBufferId || [audioOutLiveBufferId length] == 0) {
        reject(@"TTS_PIPELINE_AUDIO_BUFFER_NOT_FOUND", @"Output live audio buffer id is required", nil);
        return;
    }

    NSString *attachedSegmentationEngineId = attachedSegmentationEngineIdValue;
    if (attachedSegmentationEngineId == nil || [attachedSegmentationEngineId length] == 0) {
        reject(@"TTS_INVALID_ARGUMENT", @"options.attachedSegmentationEngineId is required", nil);
        return;
    }
    NSString *segmentLiveBufferId = segmentLiveBufferIdValue;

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

    auto textInputEntry = txt_get_live_entry(textBufferKey);
    if (!textInputEntry) {
        reject(@"TTS_PIPELINE_TEXT_BUFFER_NOT_FOUND",
               [NSString stringWithFormat:@"Input live text buffer not found: %@", textInLiveBufferId], nil);
        return;
    }
    if (!txt_live_is_recording(textInputEntry)) {
        reject(@"TTS_PIPELINE_BUFFER_NOT_RECORDING", @"Input text buffer is not in recording state", nil);
        return;
    }

    std::shared_ptr<PaLiveEntry> outputEntry;
    {
        std::lock_guard<std::mutex> lock(g_pa_mutex);
        auto it = g_pa_live.find(audioBufferKey);
        if (it == g_pa_live.end() || !it->second) {
            if (g_pa_invalidated_live_ids.find(audioBufferKey) != g_pa_invalidated_live_ids.end()) {
                reject(@"AUDIO_BUFFER_INVALIDATED",
                       [NSString stringWithFormat:@"Output live audio buffer %@ was moved into an offline buffer and is no longer valid", audioOutLiveBufferId], nil);
                return;
            }
            reject(@"TTS_PIPELINE_AUDIO_BUFFER_NOT_FOUND",
                   [NSString stringWithFormat:@"Output live audio buffer not found: %@", audioOutLiveBufferId], nil);
            return;
        }
        outputEntry = it->second;
    }
    if (outputEntry->state != PaLiveEntry::RECORDING) {
        reject(@"TTS_PIPELINE_BUFFER_NOT_RECORDING", @"Output audio buffer is not in recording state", nil);
        return;
    }

    if (!segmentBufferKey.empty()) {
        auto segmentInputEntry = seg_get_live_entry(segmentBufferKey);
        if (!segmentInputEntry) {
            reject(@"SEGMENT_BUFFER_NOT_FOUND",
                   [NSString stringWithFormat:@"Input live segment buffer not found: %@", segmentLiveBufferId ?: @""],
                   nil);
            return;
        }
        (void)segmentInputEntry;
    }

    int ttsSampleRate = inst->wrapper->getSampleRate();
    if (outputEntry->sampleRate != ttsSampleRate) {
        reject(@"TTS_PIPELINE_SAMPLE_RATE_MISMATCH",
               [NSString stringWithFormat:@"Output buffer sample rate (%d) does not match TTS model sample rate (%d)",
                outputEntry->sampleRate, ttsSampleRate], nil);
        return;
    }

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
                        reject(@"TTS_PIPELINE_ALREADY_RUNNING",
                               [NSString stringWithFormat:@"TTS pipeline already running for instance %@", instanceId],
                               nil);
                        return;
                    }
                    staleWorker = it->second;
                    g_streaming_pipelines.erase(it);
                }
            }
            if (staleWorker) {
                so_record_stopped_streaming_pipeline(existingPipelineId, staleWorker);
                staleWorker->release();
            }
            g_tts_instance_to_pipeline.erase(pit);
        }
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
                    TtsModelKindToNSString(modelKind)],
                   nil);
            return;
        }
        if (TtsModelKindRequiresVoiceCloneForNumSteps(modelKind)) {
            reject(@"TTS_NUM_STEPS_REQUIRES_VOICE_CLONE",
                   [NSString stringWithFormat:
                    @"numSteps for \"%@\" requires voiceClone.referenceAudio (referenceAudioBufferId).",
                    TtsModelKindToNSString(modelKind)],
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
          textInputEntry,
          outputEntry,
          inst->wrapper,
          defaultSid,
          defaultSpeed,
          std::move(voiceClone),
          std::move(defaultLang),
          std::move(defaultNumSteps),
          PhonemeCodepointsFromId(phonemeCodepointsValue),
          TokensFromId(tokensValue)
        );

        {
            std::lock_guard<std::mutex> lock(g_streaming_pipeline_mutex);
            g_streaming_pipelines[pipelineId] = worker;
        }
        worker->start();
        so_start_streaming_pipeline_completion_watcher(self, pipelineId, worker);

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
