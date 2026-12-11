#import "../../SherpaOnnx.h"
#import "../../lifecycle/SherpaOnnxPipelineControlQueue.h"
#import "../../lifecycle/SherpaOnnxInferenceQueue.h"
#import <React/RCTLog.h>

#include "AudioRegistry.h"
#include "../../pipeline/bridge/SherpaOnnx+StreamingPipelineCompletion.h"
#include "SegmentRegistry.h"
#include "LiveStartCodes.h"
#include "OfflineAudioViewError.h"
#include "SoReject.h"
#include "../../livePipeline/SoInstancePipelines.h"
#include "../core/DiarizationBridgeState.h"
#include "../pipeline/DiarizationStreamingPipelineWorker.h"
#include "sherpa-onnx-streaming-diarization-wrapper.h"

#include <chrono>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#import "../../provider/SherpaProviderErrors.h"

namespace {

NSDictionary *FeedResultToDict(const sherpaonnx::StreamingDiarizationFeedResult &result) {
  NSMutableArray *segments = [NSMutableArray arrayWithCapacity:result.segments.size()];
  for (const auto &seg : result.segments) {
    [segments addObject:@{
      @"start": @(seg.start),
      @"end": @(seg.end),
      @"speaker": @(seg.speaker),
    }];
  }

  NSMutableDictionary *out = [@{
    @"success": @(result.success),
    @"segments": segments,
  } mutableCopy];

  if (!result.error.empty()) {
    out[@"error"] = [NSString stringWithUTF8String:result.error.c_str()];
  }
  if (!result.errorCode.empty()) {
    out[@"errorCode"] = [NSString stringWithUTF8String:result.errorCode.c_str()];
  }
  return out;
}

} // namespace

namespace {
/** Busy policy: a new start stops the running pipeline of the instance (after its buffer check). */
SoInstancePipelines &DiarizationLivePipelines() {
  static SoInstancePipelines pipelines;
  return pipelines;
}
}  // namespace

@implementation SherpaOnnx (DiarizationStreaming)

- (void)initializeStreamingDiarization:(NSString *)instanceId
                               options:(NSDictionary *)options
                               resolve:(RCTPromiseResolveBlock)resolve
                                reject:(RCTPromiseRejectBlock)reject {
  reject = SherpaInitReject(reject);
  if (instanceId == nil || [instanceId length] == 0) {
    reject(@"DIARIZATION_INVALID_ARGUMENT", @"instanceId is required", nil);
    return;
  }

  NSString *modelPath = options[@"model"];
  if (modelPath == nil || [modelPath length] == 0) {
    reject(@"DIARIZATION_INIT_FAILED", @"model path is required", nil);
    return;
  }

  NSString *metadataPath = options[@"metadata"] ?: @"";
  int numThreads = [options[@"numThreads"] intValue] > 0 ? [options[@"numThreads"] intValue] : 1;
  NSString *provider = options[@"provider"] ?: @"cpu";
  bool debug = [options[@"debug"] boolValue];

  float onset = options[@"onset"] ? [options[@"onset"] floatValue] : 0.5f;
  float offset = options[@"offset"] ? [options[@"offset"] floatValue] : 0.5f;
  // Padding crosses in µs, thresholds in ms; sherpa takes seconds.
  float padOnset = options[@"padOnsetUs"] ? (float)([options[@"padOnsetUs"] doubleValue] / 1e6) : 0.0f;
  float padOffset = options[@"padOffsetUs"] ? (float)([options[@"padOffsetUs"] doubleValue] / 1e6) : 0.0f;
  float minDurationOn = options[@"minDurationOnMs"] ? (float)([options[@"minDurationOnMs"] doubleValue] / 1000.0) : 0.0f;
  float minDurationOff = options[@"minDurationOffMs"] ? (float)([options[@"minDurationOffMs"] doubleValue] / 1000.0) : 0.5f;
  int medianWindow = options[@"medianWindow"] ? [options[@"medianWindow"] intValue] : 11;
  int chunkLen = options[@"chunkLen"] ? [options[@"chunkLen"] intValue] : -1;
  int rightContext = options[@"rightContext"] ? [options[@"rightContext"] intValue] : -1;
  int fifoLen = options[@"fifoLen"] ? [options[@"fifoLen"] intValue] : -1;
  NSString *latencyPreset = options[@"latencyPreset"] ?: @"";

  dispatch_async(SherpaOnnxInstanceQueue(@"streamingDiarization", instanceId), ^{
    std::string instId = [instanceId UTF8String];
    auto wrapper = std::make_shared<sherpaonnx::StreamingDiarizationWrapper>();

    auto res = wrapper->initialize(
        [modelPath UTF8String],
        [metadataPath UTF8String],
        numThreads,
        [provider UTF8String],
        debug,
        onset,
        offset,
        padOnset,
        padOffset,
        minDurationOn,
        minDurationOff,
        medianWindow,
        chunkLen,
        rightContext,
        fifoLen,
        [latencyPreset UTF8String]);

    if (!res.success) {
      NSString *err = [NSString stringWithUTF8String:res.error.c_str()];
      NSString *code = [NSString stringWithUTF8String:res.errorCode.c_str()];
      SherpaRejectInit(reject, code, err, res.providerReport, @"DIARIZATION_PROVIDER_FAILED");
      return;
    }

    {
      std::lock_guard<std::mutex> lock(sherpaonnx::diarization::bridge::g_streaming_diarization_mutex);
      sherpaonnx::diarization::bridge::g_streaming_diarization_instances[instId] = wrapper;
    }

    resolve(@{
      @"success": @YES,
      @"sampleRate": @(res.sampleRate),
      @"maxSpeakers": @(res.maxSpeakers),
      @"feedSamples": @(res.feedSamples),
      @"strideSamples": @(res.strideSamples),
      @"latencySeconds": @(res.latencySeconds),
      @"executionProvider": SherpaExecutionProviderString(res.executionProvider),
      @"providerAttempts": SherpaProviderAttempts(res.providerReport),
    });
  });
}

- (void)startStreamingDiarizationPipeline:(NSString *)instanceId
                          audioInBufferId:(NSString *)audioInBufferId
                      segmentsOutBufferId:(NSString *)segmentsOutBufferId
                                  options:(NSDictionary *)options
                                  resolve:(RCTPromiseResolveBlock)resolve
                                   reject:(RCTPromiseRejectBlock)reject {
  SherpaOnnxRunPipelineStartOnInstance(@"streamingDiarization", instanceId, @"DIARIZATION_FAILED", reject, ^{
  if (instanceId == nil || [instanceId length] == 0) {
    reject(@"DIARIZATION_INVALID_ARGUMENT", @"instanceId is required", nil);
    return;
  }

  std::string instId = [instanceId UTF8String];
  auto wrapper = sherpaonnx::diarization::bridge::LookupStreamingDiarization(instId);
  if (!wrapper) {
    reject(@"DIARIZATION_NOT_INITIALIZED", @"Streaming diarization instance not found", nil);
    return;
  }

  // An id of another kind is DIARIZATION_BUFFER_KIND_MISMATCH (an existing buffer of another kind
  // gets the same code from the shared check below), an empty one DIARIZATION_BUFFER_NOT_FOUND.
  if (audioInBufferId == nil || audioInBufferId.length == 0) {
    reject(@"DIARIZATION_BUFFER_NOT_FOUND", @"audioInBufferId is required", nil);
    return;
  }
  if (![audioInBufferId hasPrefix:@"live_"]) {
    reject(@"DIARIZATION_BUFFER_KIND_MISMATCH", @"audioInBufferId must be a live audio buffer (live_*)", nil);
    return;
  }
  if (segmentsOutBufferId == nil || segmentsOutBufferId.length == 0) {
    reject(@"DIARIZATION_BUFFER_NOT_FOUND", @"segmentsOutBufferId is required", nil);
    return;
  }
  if (![segmentsOutBufferId hasPrefix:@"seg_live_"]) {
    reject(@"DIARIZATION_BUFFER_KIND_MISMATCH", @"segmentsOutBufferId must be a live segment buffer (seg_live_*)", nil);
    return;
  }

  std::string audioInIdStr = [audioInBufferId UTF8String];
  std::string segmentsOutIdStr = [segmentsOutBufferId UTF8String];

  // Buffers, in one shared check (lookup, moved, state, the input at the model's rate) that also
  // opens the input cursor. It holds no lock when it returns.
  const int modelSampleRate = wrapper->getSampleRate();
  const BufSpec specs[] = {
      {sobuf::BufKind::LiveAudio, sobuf::Role::In, sobuf::Need::Recording,
       {modelSampleRate > 0 ? modelSampleRate : 0, 0}, /*openCursor=*/true},
      {sobuf::BufKind::LiveSeg, sobuf::Role::Out, sobuf::Need::Recording},
  };
  const std::string ids[] = {audioInIdStr, segmentsOutIdStr};
  StartLease lease;
  if (SoRejectIfFailed(buf_acquire_start(so_start_codes::kDiarization, specs, ids, 2, &lease),
                       reject)) {
    return;
  }

  DiarizationStreamingPipelineWorker::Config config;
  config.sampleRate = modelSampleRate;
  config.chunkSize = options[@"chunkSize"] ? [options[@"chunkSize"] intValue] : 4096;
  config.sourceAudioBufferId = audioInIdStr;
  config.segmentOutBufferId = segmentsOutIdStr;
  config.wrapper = wrapper;

  try {
    std::string pipelineId =
        std::string("diar_live_") +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());

    __weak SherpaOnnx *weakSelf = self;
    auto emitEvent = [weakSelf, instId, pipelineId](
        const std::string &type,
        const std::unordered_map<std::string, double> &numeric,
        const std::unordered_map<std::string, std::string> &text,
        const std::unordered_map<std::string, bool> &boolean) {
      SherpaOnnx *strongSelf = weakSelf;
      if (!strongSelf) return;

      NSMutableDictionary *data = [NSMutableDictionary dictionary];
      for (const auto &pair : numeric) {
        data[[NSString stringWithUTF8String:pair.first.c_str()]] = @(pair.second);
      }
      for (const auto &pair : text) {
        data[[NSString stringWithUTF8String:pair.first.c_str()]] =
            [NSString stringWithUTF8String:pair.second.c_str()];
      }
      for (const auto &pair : boolean) {
        data[[NSString stringWithUTF8String:pair.first.c_str()]] = @(pair.second);
      }

      NSDictionary *event = @{
        @"instanceId": [NSString stringWithUTF8String:instId.c_str()],
        @"pipelineId": [NSString stringWithUTF8String:pipelineId.c_str()],
        @"type": [NSString stringWithUTF8String:type.c_str()],
        @"data": data,
      };

      [strongSelf sendEventWithName:@"SherpaOnnxDiarizationEvent" body:event];
    };

    if (!DiarizationLivePipelines().stopActive(instId)) {
      // The old pipeline still runs after the wait: do not run a second one on the same engine.
      reject(@"DIARIZATION_PIPELINE_ALREADY_RUNNING",
             [NSString stringWithFormat:@"Diarization pipeline already running for instance: %@ (the previous one did not stop in time)", [NSString stringWithUTF8String:instId.c_str()]],
             nil);
      return;
    }
    auto worker = std::make_shared<DiarizationStreamingPipelineWorker>(
        instId, lease.liveAudio(0), lease.cursor(0), config, emitEvent);
    // The worker owns the cursor from here on (it releases it even if it never runs).
    lease.claimCursor(0);
    worker->pipelineId = pipelineId;

    {
      std::lock_guard<std::mutex> lock(g_streaming_pipeline_mutex);
      g_streaming_pipelines[pipelineId] = worker;
    }

    try {
      worker->start();
    } catch (...) {
      // A worker that did not start leaves no pipeline behind.
      std::lock_guard<std::mutex> lock(g_streaming_pipeline_mutex);
      g_streaming_pipelines.erase(pipelineId);
      throw;
    }
    so_start_streaming_pipeline_completion_watcher(self, pipelineId, worker);
    DiarizationLivePipelines().track(instId, pipelineId);

    resolve(@{ @"pipelineId": [NSString stringWithUTF8String:pipelineId.c_str()] });
  } catch (const std::exception &e) {
    reject(@"DIARIZATION_FAILED", [NSString stringWithUTF8String:e.what()], nil);
  } catch (...) {
    reject(@"DIARIZATION_FAILED", @"Failed to start streaming diarization pipeline", nil);
  }
  });
}

- (void)feedStreamingDiarization:(NSString *)instanceId
                 audioInBufferId:(NSString *)audioInBufferId
                         resolve:(RCTPromiseResolveBlock)resolve
                          reject:(RCTPromiseRejectBlock)reject {
  if (instanceId == nil || [instanceId length] == 0) {
    reject(@"DIARIZATION_INVALID_ARGUMENT", @"instanceId is required", nil);
    return;
  }

  std::string instId = [instanceId UTF8String];
  auto wrapper = sherpaonnx::diarization::bridge::LookupStreamingDiarization(instId);
  if (!wrapper) {
    reject(@"DIARIZATION_NOT_INITIALIZED", @"Streaming diarization instance not found", nil);
    return;
  }

  if (audioInBufferId == nil || [audioInBufferId length] == 0) {
    reject(@"DIARIZATION_BUFFER_NOT_FOUND", @"audioInBufferId is required", nil);
    return;
  }

  std::string audioInIdStr = [audioInBufferId UTF8String];
  auto pcmKeep = std::make_shared<PaOfflineSampleView>();
  std::string pcmErrCode;
  std::string pcmErrMsg;
  if (!pa_acquire_offline_sample_view(audioInIdStr, -1, -1, pcmKeep.get(), &pcmErrCode, &pcmErrMsg)) {
    // Missing: DIARIZATION_BUFFER_NOT_FOUND; a file changed in place keeps its audio code. An
    // empty buffer feeds nothing (as on Android).
    SoRejectIfFailed(so_offline_audio_view_error("DIARIZATION_BUFFER_NOT_FOUND", audioInIdStr,
                                                 pcmErrCode, pcmErrMsg),
                     reject);
    return;
  }

  dispatch_async(SherpaOnnxInstanceQueue(@"streamingDiarization", instanceId), ^{
    auto res = wrapper->feed(pcmKeep->data, pcmKeep->count);
    if (res.errorCode == "DIARIZATION_NOT_INITIALIZED") {
      reject(@"DIARIZATION_NOT_INITIALIZED", @(res.error.c_str()), nil);
      return;
    }
    resolve(FeedResultToDict(res));
  });
}

- (void)flushStreamingDiarization:(NSString *)instanceId
                          resolve:(RCTPromiseResolveBlock)resolve
                           reject:(RCTPromiseRejectBlock)reject {
  if (instanceId == nil || [instanceId length] == 0) {
    reject(@"DIARIZATION_INVALID_ARGUMENT", @"instanceId is required", nil);
    return;
  }

  std::string instId = [instanceId UTF8String];
  auto wrapper = sherpaonnx::diarization::bridge::LookupStreamingDiarization(instId);
  if (!wrapper) {
    reject(@"DIARIZATION_NOT_INITIALIZED", @"Streaming diarization instance not found", nil);
    return;
  }

  dispatch_async(SherpaOnnxInstanceQueue(@"streamingDiarization", instanceId), ^{
    auto res = wrapper->flush();
    if (res.errorCode == "DIARIZATION_NOT_INITIALIZED") {
      reject(@"DIARIZATION_NOT_INITIALIZED", @(res.error.c_str()), nil);
      return;
    }
    resolve(FeedResultToDict(res));
  });
}

- (void)resetStreamingDiarization:(NSString *)instanceId
                          resolve:(RCTPromiseResolveBlock)resolve
                           reject:(RCTPromiseRejectBlock)reject {
  if (instanceId == nil || [instanceId length] == 0) {
    reject(@"DIARIZATION_INVALID_ARGUMENT", @"instanceId is required", nil);
    return;
  }

  std::string instId = [instanceId UTF8String];
  auto wrapper = sherpaonnx::diarization::bridge::LookupStreamingDiarization(instId);
  if (wrapper) {
    wrapper->reset();
  }
  resolve(nil);
}

- (void)destroyStreamingDiarization:(NSString *)instanceId
                            resolve:(RCTPromiseResolveBlock)resolve
                             reject:(RCTPromiseRejectBlock)reject {
  if (instanceId == nil || [instanceId length] == 0) {
    reject(@"DIARIZATION_INVALID_ARGUMENT", @"instanceId is required", nil);
    return;
  }

  std::string instId = [instanceId UTF8String];
  std::shared_ptr<sherpaonnx::StreamingDiarizationWrapper> doomed;
  {
    std::lock_guard<std::mutex> lock(sherpaonnx::diarization::bridge::g_streaming_diarization_mutex);
    auto it = sherpaonnx::diarization::bridge::g_streaming_diarization_instances.find(instId);
    if (it != sherpaonnx::diarization::bridge::g_streaming_diarization_instances.end()) {
      doomed = std::move(it->second);
      sherpaonnx::diarization::bridge::g_streaming_diarization_instances.erase(it);
    }
  }
  if (doomed) {
    doomed->release();
  }
  resolve(nil);
}

@end
