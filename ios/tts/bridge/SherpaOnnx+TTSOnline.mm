#import "../../SherpaOnnx.h"
#import "../../lifecycle/SherpaOnnxPipelineControlQueue.h"
#include "engine/TtsEngineStore.h"
#include "pipeline/TtsOfflineLivePipelineWorker.h"
#include "options/TtsGenerationOptionsHelpers.h"
#include "SoOptionMap.h"
#include "sherpa-onnx-tts-generation-options.h"
#include "../../pipeline/bridge/SherpaOnnx+StreamingPipelineCompletion.h"
#include "../../pipeline/core/SherpaOnnx+StreamingPipeline.h"
#include "AudioRegistry.h"
#include "LiveStartCodes.h"
#include "SoReject.h"
#include "TextRegistry.h"
#include "SegmentRegistry.h"
#include "PaLiveEntry.h"
#include "SoObjC.h"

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
    // The instance first: its engine, leased for the whole run of the pipeline (a blank id or an id
    // without a usable engine is a coded failure of the shared registry).
    // Reserved before any lease: a destroy or re-create that runs from here on revokes the start,
    // so it can never miss the pipeline (common/SoStartReservations.h).
    auto reservation = TtsLivePipelines().reserve(InstanceIdOf(instanceId));
    TtsLease engine = AcquireTtsOrReject(InstanceIdOf(instanceId), reject);
    if (!engine) return;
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

    const int ttsSampleRate = engine->getSampleRate();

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
    // one is dropped (the shared per-instance pipeline tracking).
    if (TtsLivePipelines().isRunning(instanceKey) ||
        !TtsLivePipelines().replaceActive(instanceKey)) {
        reject(@"TTS_PIPELINE_ALREADY_RUNNING",
               [NSString stringWithFormat:@"TTS pipeline already running for instance %@", instanceId],
               nil);
        return;
    }

    // The check order of a start, the same on both platforms: the instance, the buffers, busy, then the
    // reference audio (held below for the whole run), then the options against the model type (policy).
    PaOfflineSampleView refView;
    bool hasReference = false;
    NSString *referenceId = [referenceAudioBufferIdValue
        stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
    if (referenceId != nil && [referenceId length] > 0) {
        std::string refErrCode;
        std::string refErrMsg;
        if (!pa_acquire_offline_sample_view([referenceId UTF8String], -1, -1, &refView, &refErrCode, &refErrMsg) ||
            refView.count == 0 || refView.data == nullptr) {
            reject(@"TTS_PIPELINE_VOICE_CLONE_REF_NOT_FOUND",
                   [NSString stringWithFormat:@"Reference audio buffer not found: %@", referenceId], nil);
            return;
        }
        hasReference = true;
    }

    // The generation options, from the start options: the same shared parser and model type
    // policy (numSteps support, voice clone only for Pocket) every segment of a batch run uses.
    sherpaonnx::OptionMap scalarMap;
    if (sidValue.has_value()) scalarMap["sid"] = sherpaonnx::OptionValue::Number(*sidValue);
    if (speedValue.has_value()) scalarMap["speed"] = sherpaonnx::OptionValue::Number(*speedValue);
    if (numStepsValue.has_value()) scalarMap["numSteps"] = sherpaonnx::OptionValue::Number(*numStepsValue);
    if (silenceScaleValue.has_value()) {
        scalarMap["silenceScale"] = sherpaonnx::OptionValue::Number(*silenceScaleValue);
    }
    if (langValue != nil) scalarMap["lang"] = sherpaonnx::OptionValue::String([langValue UTF8String]);
    if (referenceAudioBufferIdValue != nil) {
        scalarMap["referenceAudioBufferId"] =
            sherpaonnx::OptionValue::String([referenceAudioBufferIdValue UTF8String]);
    }
    if (referenceTextValue != nil) {
        scalarMap["referenceText"] = sherpaonnx::OptionValue::String([referenceTextValue UTF8String]);
    }
    sherpaonnx::TtsGenerationOptions generation;
    const sherpaonnx::TtsGenerationError resolveError = sherpaonnx::ResolveTtsGenerationOptions(
        scalarMap, {}, engine->getModelKind(), sherpaonnx::TtsGenerationMode::kLivePipeline, &generation);
    if (resolveError.failed()) {
        reject([NSString stringWithUTF8String:resolveError.code.c_str()],
               [NSString stringWithUTF8String:resolveError.message.c_str()], nil);
        return;
    }
    generation.phonemeCodepoints = PhonemeCodepointsFromId(phonemeCodepointsValue);
    generation.tokens = TokensFromId(tokensValue);

    std::optional<sherpaonnx::VoiceCloneOptions> cloning =
        sherpaonnx::MakeTtsVoiceCloneOptions(generation, engine->config().silenceScale);
    if (hasReference && generation.hasVoiceClone()) {
        cloning->reference_pcm = refView.data;
        cloning->reference_pcm_count = static_cast<int32_t>(refView.count);
        cloning->reference_keepalive = refView.entry;
        cloning->reference_sample_rate = static_cast<int32_t>(refView.sampleRate);
    }

    try {
        std::string pipelineId = std::string("tts_offline_live_") +
          std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        auto worker = std::make_shared<TtsOfflineLivePipelineWorker>(
          pipelineId,
          attachedEngineKey,
          lease.liveText(0),
          lease.liveAudio(2),
          std::move(engine),
          std::move(generation),
          std::move(cloning)
        );

        // A start() that throws leaves no registered pipeline behind.
        so_register_and_start_streaming_pipeline(self, pipelineId, worker);

        if (!reservation.commit(pipelineId)) {
            // A destroy or re-create of the id ran since the start began and may have missed the worker.
            so_stop_pipeline_for_replace(pipelineId, worker);
            SoRejectInitError(reject, sherpaonnx::kTtsCodes, sherpaonnx::SoRegistryError(sherpaonnx::SoRegistryStatus::kNotFound, "TTS", instanceKey));
            return;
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
