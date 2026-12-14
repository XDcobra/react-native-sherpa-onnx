#import "../../SherpaOnnx.h"
#import "../../lifecycle/SherpaOnnxPipelineControlQueue.h"
#import "../../lifecycle/SherpaOnnxModelLifecycleQueue.h"
#import "../../lifecycle/SherpaOnnxInferenceQueue.h"
#import "../../detect/native/sherpa-onnx-paths-dict-bridge.h"
#include "sherpa-onnx-model-path-fill.h"

#include "AudioRegistry.h"
#include "SegmentRegistry.h"
#include "LiveStartCodes.h"
#include "OfflineRunCodes.h"
#include "SoReject.h"
#include "sherpa-onnx-vad-engine-wrapper.h"
#include "ort/NativeRunGuard.h"
#include "../pipeline/VadPipelineWorker.h"
#include "../../livePipeline/SoInstancePipelines.h"
#include "../../pipeline/bridge/SherpaOnnx+StreamingPipelineCompletion.h"

#include <cmath>
#include <optional>
#include <mutex>
#include <string>
#include <unordered_map>
#include <optional>
#include <future>
#include <algorithm>

#include "sherpa-onnx-model-detect.h"
#include "../../detect/native/sherpa-onnx-public-language-row-bridge.h"
#include "sherpa-onnx-model-path-fill.h"
#include "sherpa-onnx-validate-vad.h"
#include <map>
#import "../../provider/SherpaProviderErrors.h"
#include "SoObjC.h"
#include "SoOptionMap.h"
#include "init/SoReinit.h"
#include "sherpa-onnx-vad-init.h"

namespace {
// Instance id -> engine. An id whose (re-)init failed stays registered with no engine
// (common/init/SoReinit.h); every use then answers like an id that was never initialized.
sherpaonnx::SoEngineRegistry<sherpaonnx::VadEngineWrapper> g_vad_engines;

// What a call needs of an initialized instance; the rate and window are the engine's own
// (resolved natively at init), the copy holds the engine, so a destroy that follows cannot pull it away.
struct VadInstanceView {
  std::shared_ptr<sherpaonnx::VadEngineWrapper> runtime;
  int sampleRate = 0;
  int windowSize = 0;
};

VadInstanceView LookupVadInstance(const std::string &instanceId) {
  VadInstanceView view;
  view.runtime = g_vad_engines.get(instanceId);
  if (view.runtime) {
    view.sampleRate = view.runtime->sampleRate();
    view.windowSize = view.runtime->windowSize();
  }
  return view;
}

struct VadPipelineState {
  std::string instanceId;
  std::shared_ptr<VadPipelineWorker> worker;
  bool running = true;
  bool flushing = false;
  int queueDepth = 0;
  std::string error;
};

std::mutex g_vad_mutex;
std::unordered_map<std::string, VadPipelineState> g_vad_pipelines;
std::unordered_map<std::string, std::string> g_vad_instance_to_pipeline;

std::shared_ptr<VadPipelineWorker> DetachPipelineLocked(
  const std::string &pipelineId,
  std::string *instanceIdOut = nullptr
) {
  auto pipelineIt = g_vad_pipelines.find(pipelineId);
  if (pipelineIt == g_vad_pipelines.end()) {
    return nullptr;
  }
  if (instanceIdOut != nullptr) {
    *instanceIdOut = pipelineIt->second.instanceId;
  }
  auto worker = pipelineIt->second.worker;
  g_vad_pipelines.erase(pipelineIt);
  for (auto mapping = g_vad_instance_to_pipeline.begin();
       mapping != g_vad_instance_to_pipeline.end();) {
    if (mapping->second == pipelineId) {
      mapping = g_vad_instance_to_pipeline.erase(mapping);
    } else {
      ++mapping;
    }
  }
  return worker;
}

// A reset on a finished VAD pipeline rejects with its stored error code, otherwise
// PIPELINE_NOT_RUNNING; a flush does the same only when the pipeline failed (resolves otherwise).
void RejectFinishedVadControl(
  RCTPromiseRejectBlock reject, const std::string &pid, const StreamingPipelineStatus &finished) {
  std::string code, message;
  so_finished_streaming_pipeline_rejection(pid, finished, &code, &message);
  reject([NSString stringWithUTF8String:code.c_str()] ?: (!finished.hasError() ? @"PIPELINE_NOT_RUNNING" : @"PIPELINE_FAILED"),
         [NSString stringWithUTF8String:message.c_str()] ?: @"VAD pipeline already finished",
         so_finished_pipeline_failure_error(finished));
}

// Stops (joins) and records the live pipelines of an instance, then detaches them: a concurrent
// pipeline control call still finds the pipeline until its worker is stopped.
void StopVadPipelinesForInstance(const std::string &iid) {
  std::vector<std::string> pipelineIdsToStop;
  std::vector<std::shared_ptr<VadPipelineWorker>> workersToStop;
  {
    std::lock_guard<std::mutex> lock(g_vad_mutex);
    auto addPipeline = [&](const std::string &pipelineId) {
      auto stateIt = g_vad_pipelines.find(pipelineId);
      if (stateIt == g_vad_pipelines.end()) {
        return;
      }
      pipelineIdsToStop.push_back(pipelineId);
      workersToStop.push_back(stateIt->second.worker);
    };
    auto mapping = g_vad_instance_to_pipeline.find(iid);
    if (mapping != g_vad_instance_to_pipeline.end()) {
      addPipeline(mapping->second);
    }
    for (const auto &entry : g_vad_pipelines) {
      if (entry.second.instanceId == iid &&
          std::find(pipelineIdsToStop.begin(), pipelineIdsToStop.end(), entry.first) ==
              pipelineIdsToStop.end()) {
        pipelineIdsToStop.push_back(entry.first);
        workersToStop.push_back(entry.second.worker);
      }
    }
  }
  for (auto &w : workersToStop) {
    if (w) {
      so_mark_streaming_pipeline_stop_requested(w->pipelineId, w);
      w->stop();
      so_record_stopped_streaming_pipeline(w->pipelineId, w);
    }
  }
  {
    std::lock_guard<std::mutex> lock(g_vad_mutex);
    for (const auto &pipelineId : pipelineIdsToStop) {
      DetachPipelineLocked(pipelineId, nullptr);
    }
  }
}
} // namespace

@implementation SherpaOnnx (VAD)

- (void)detectVadModel:(NSString *)modelDir
             assetName:(NSString * _Nullable)assetName
             modelType:(NSString * _Nullable)modelType
          quantization:(NSString * _Nullable)quantization
               resolve:(RCTPromiseResolveBlock)resolve
                reject:(RCTPromiseRejectBlock)reject
{
  SherpaOnnxRunDetect( ^{
  @try {
    auto modelDirOpt = OptionalUtf8String(modelDir);
    auto assetNameOpt = OptionalUtf8String(assetName);
    const std::string quantStr =
        (quantization != nil && [quantization length] > 0) ? [quantization UTF8String] : "";
    const std::string modelTypeStr =
        (modelType != nil && [modelType length] > 0) ? [modelType UTF8String] : "auto";

    sherpaonnx::VadDetectResult result =
        sherpaonnx::DetectVadModel(modelDirOpt, assetNameOpt, modelTypeStr, quantStr);

    NSMutableDictionary *resultDict = [NSMutableDictionary dictionary];
    resultDict[@"success"] = @(result.ok);
    resultDict[@"isStreaming"] = @(result.isStreaming);
    if (!result.error.empty()) {
      resultDict[@"error"] = [NSString stringWithUTF8String:result.error.c_str()];
    }
    resultDict[@"modelType"] = @(sherpaonnx::VadModelKindToString(result.selectedKind));

    NSMutableArray *detectedModels = [NSMutableArray array];
    for (const auto &model : result.detectedModels) {
      [detectedModels addObject:@{
        @"type": [NSString stringWithUTF8String:model.type.c_str()] ?: @"",
        @"modelDir": [NSString stringWithUTF8String:model.modelDir.c_str()] ?: @""
      }];
    }
    resultDict[@"detectedModels"] = detectedModels;

    if (!result.detectionSources.empty()) {
      NSMutableArray *sources = [NSMutableArray array];
      for (const auto source : result.detectionSources) {
        [sources addObject:[NSString stringWithUTF8String:sherpaonnx::DetectionSourceToLiteral(source)]];
      }
      resultDict[@"detectionSources"] = sources;
    }

    if (!result.derivedLanguages.empty()) {
      resultDict[@"languages"] =
          sherpaonnx::detect::bridge::PublicLanguageRowsToNSArray(result.derivedLanguages);
    }

    if (!result.quantization.empty()) {
      resultDict[@"quantization"] = [NSString stringWithUTF8String:result.quantization.c_str()];
    }

    if (NSDictionary *paths = sherpaonnx::detect::bridge::PathsMapToNSDictionary(
            sherpaonnx::VadModelPathsToStringMap(result.paths))) {
      resultDict[@"paths"] = paths;
    }

    resolve(resultDict);
  } @catch (NSException *exception) {
    reject(@"VAD_DETECT_FAILED",
           [NSString stringWithFormat:@"VAD detect failed: %@", exception.reason],
           nil);
  } @catch (...) {
    reject(@"VAD_DETECT_FAILED",
           [NSString stringWithFormat:@"VAD detect failed: %@", @"unexpected native error"],
           nil);
  }
  });
}

- (void)initializeVad:(NSString *)instanceId
              options:(JS::NativeSherpaOnnx::VadInitBridgeOptions &)options
              resolve:(RCTPromiseResolveBlock)resolve
               reject:(RCTPromiseRejectBlock)reject
{
  reject = SherpaInitReject(reject);
  // The codegen options struct only lives for the duration of this call, so it is converted into
  // owned typed maps here, before the block runs on another queue. A converter only: the shared
  // C++ owns the init mode rules, the model detection, the defaults and every range check
  // (vad/sherpa-onnx-vad-init.h); an option the caller did not set is not in the map.
  sherpaonnx::OptionMap optionMap;
  const auto putString = [&](const char *key, NSString *value) {
    if (value != nil) optionMap[key] = sherpaonnx::OptionValue::String([value UTF8String]);
  };
  const auto putNumber = [&](const char *key, std::optional<double> value) {
    if (value.has_value()) optionMap[key] = sherpaonnx::OptionValue::Number(*value);
  };
  putString("initMode", options.initMode());
  putString("modelDir", options.modelDir());
  putString("modelType", options.modelType());
  putString("quantization", options.quantization());
  putString("provider", options.provider());
  putNumber("sampleRate", options.sampleRate());
  putNumber("numThreads", options.numThreads());
  putNumber("threshold", options.threshold());
  putNumber("minSpeechDurationMs", options.minSpeechDurationMs());
  putNumber("speechDurationMs", options.speechDurationMs());
  putNumber("silenceDurationMs", options.silenceDurationMs());
  putNumber("windowSize", options.windowSize());
  putNumber("maxSpeechDurationS", options.maxSpeechDurationS());
  if (const auto debug = options.debug(); debug.has_value()) {
    optionMap["debug"] = sherpaonnx::OptionValue::Bool(*debug);
  }
  sherpaonnx::OptionMap pathMap;
  std::string pathError;
  id pathsRaw = options.modelPaths();
  if ([pathsRaw isKindOfClass:[NSDictionary class]] &&
      !SoOptionMapFromDictionary((NSDictionary *)pathsRaw, &pathMap, &pathError)) {
    reject(@"VAD_INIT_FAILED", [NSString stringWithUTF8String:pathError.c_str()], nil);
    return;
  }

  SherpaOnnxRunModelLifecycle(@"vad", ^{
  if (instanceId == nil || [instanceId length] == 0) {
    reject(@"VAD_INVALID_ARGUMENT", @"instanceId is required", nil);
    return;
  }
  const std::string instanceIdStr = [instanceId UTF8String];

  // Re-init: the live pipeline of the instance stops first, then the engine is released and the
  // new one loads (common/init/SoReinit.h); a failed init leaves the id uninitialized.
  StopVadPipelinesForInstance(instanceIdStr);
  sherpaonnx::VadEngineInitializeResult init;
  sherpaonnx::VadEngineConfig config;
  std::shared_ptr<sherpaonnx::VadEngineWrapper> loaded;
  const sherpaonnx::SoReinitResult state = g_vad_engines.reinit(
      instanceIdStr,
      [&](sherpaonnx::VadEngineWrapper &engine) {
        sherpaonnx::VadInitResolved resolved;
        std::string error;
        if (!sherpaonnx::ResolveVadInit(optionMap, pathMap, &resolved, &error)) {
          init.error = error;
          return false;
        }
        config = resolved.config;
        init = engine.initialize(config);
        return init.success;
      },
      &loaded);
  if (state == sherpaonnx::SoReinitResult::kDestroyed) {
    init.success = false;
    init.error = "VAD instance was destroyed during init";
  }
  if (!init.success) {
    NSString *message = [NSString stringWithUTF8String:(init.error.empty()
                                                           ? "Failed to create iOS VAD runtime"
                                                           : init.error.c_str())];
    if (init.outOfMemory) {
      SherpaRejectOutOfMemory(reject, @"VAD_OUT_OF_MEMORY", message, init.providerReport);
    } else {
      SherpaRejectInit(reject, @"VAD_INIT_FAILED", message, init.providerReport);
    }
    return;
  }
  resolve(@{ @"executionProvider": SherpaExecutionProviderString(init.executionProvider),
      @"providerAttempts": SherpaProviderAttempts(init.providerReport) });
    });
}

- (void)startVadPipeline:(NSString *)instanceId
         audioInBufferId:(NSString *)audioInBufferId
      segmentOutBufferId:(NSString *)segmentOutBufferId
                 options:(NSDictionary *)options
                 resolve:(RCTPromiseResolveBlock)resolve
                  reject:(RCTPromiseRejectBlock)reject
{
  SherpaOnnxRunPipelineStart(@"vad", @"VAD_FAILED", reject, ^{
  if (instanceId == nil || [instanceId length] == 0) {
    reject(@"VAD_INVALID_ARGUMENT", @"instanceId is required", nil);
    return;
  }
  if (audioInBufferId == nil || [audioInBufferId length] == 0 ||
      segmentOutBufferId == nil || [segmentOutBufferId length] == 0) {
    reject(@"VAD_INVALID_ARGUMENT", @"audioInBufferId and segmentOutBufferId are required", nil);
    return;
  }
  std::string iid = [instanceId UTF8String];
  std::string aid = [audioInBufferId UTF8String];
  std::string sid = [segmentOutBufferId UTF8String];
  std::shared_ptr<VadPipelineWorker> staleWorker;
  const VadInstanceView cfg = LookupVadInstance(iid);
  if (!cfg.runtime) {
    reject(@"VAD_INVALID_ARGUMENT", @"VAD instance not initialized", nil);
    return;
  }

  if (![audioInBufferId hasPrefix:@"live_"] || ![segmentOutBufferId hasPrefix:@"seg_live_"]) {
    reject(@"VAD_BUFFER_KIND_MISMATCH", @"VAD live pipeline requires live audio + live segment buffers", nil);
    return;
  }
  // Buffers, in one shared check (lookup, moved, state, the input at the model's rate) that also
  // opens the input cursor. It holds no lock when it returns.
  const BufSpec specs[] = {
    {sobuf::BufKind::LiveAudio, sobuf::Role::In, sobuf::Need::Recording, {cfg.sampleRate, 0},
     /*openCursor=*/true},
    {sobuf::BufKind::LiveSeg, sobuf::Role::Out, sobuf::Need::Recording},
  };
  const std::string ids[] = {aid, sid};
  StartLease lease;
  if (SoRejectIfFailed(buf_acquire_start(so_start_codes::kVad, specs, ids, 2, &lease), reject)) {
    return;
  }
  const int chunkSize = ([options[@"chunkSize"] respondsToSelector:@selector(intValue)] ? MAX(1, [options[@"chunkSize"] intValue]) : 512);
  // Busy, after the buffers: the old pipeline of the instance stops (the shared replace path:
  // stop -> wait -> record -> drop); one that still runs after the wait is not run next to.
  std::string stalePipelineId;
  {
    std::lock_guard<std::mutex> lock(g_vad_mutex);
    auto pit = g_vad_instance_to_pipeline.find(iid);
    if (pit != g_vad_instance_to_pipeline.end()) {
      stalePipelineId = pit->second;
      auto stateIt = g_vad_pipelines.find(stalePipelineId);
      if (stateIt != g_vad_pipelines.end()) {
        staleWorker = stateIt->second.worker;
      }
    }
  }
  // Stop and record first, then detach: a destroy that runs meanwhile still finds the pipeline
  // and waits for its stop instead of unloading the detector under the running worker. The
  // replaced pipeline completes with reason `stopped`.
  if (staleWorker && !so_stop_pipeline_for_replace(staleWorker->pipelineId, staleWorker)) {
    reject(@"VAD_PIPELINE_ALREADY_RUNNING",
           [NSString stringWithFormat:@"VAD pipeline already running for instance: %@ (the previous one did not stop in time)",
                                      instanceId],
           nil);
    return;
  }
  if (!stalePipelineId.empty()) {
    std::lock_guard<std::mutex> lock(g_vad_mutex);
    DetachPipelineLocked(stalePipelineId, nullptr);
  }

  auto worker = std::make_shared<VadPipelineWorker>(
    iid,
    lease.liveAudio(0),
    lease.cursor(0),
    VadPipelineWorker::Config{
      cfg.sampleRate,
      chunkSize,
      MAX(1, cfg.windowSize),
      aid,
      sid,
      cfg.runtime,
    },
    [weakSelf = self, iid](const std::string &type,
                           const std::unordered_map<std::string, double> &numbers,
                           const std::unordered_map<std::string, std::string> &strings,
                           const std::unordered_map<std::string, bool> &flags) {
      if (!weakSelf) return;
      std::string pid;
      {
        std::lock_guard<std::mutex> lock(g_vad_mutex);
        auto it = g_vad_instance_to_pipeline.find(iid);
        if (it != g_vad_instance_to_pipeline.end()) {
          pid = it->second;
        }
      }
      NSString *pipelineId = [NSString stringWithUTF8String:pid.c_str()];
      NSMutableDictionary *body = [NSMutableDictionary dictionary];
      body[@"type"] = [NSString stringWithUTF8String:type.c_str()];
      body[@"instanceId"] = [NSString stringWithUTF8String:iid.c_str()];
      body[@"pipelineId"] = pipelineId;
      body[@"ts"] = @((double)([[NSDate date] timeIntervalSince1970] * 1000.0));

      for (const auto &it : numbers) {
        body[[NSString stringWithUTF8String:it.first.c_str()]] = @(it.second);
      }
      for (const auto &it : strings) {
        body[[NSString stringWithUTF8String:it.first.c_str()]] = [NSString stringWithUTF8String:it.second.c_str()];
      }
      for (const auto &it : flags) {
        body[[NSString stringWithUTF8String:it.first.c_str()]] = @(it.second);
      }

      dispatch_async(dispatch_get_main_queue(), ^{
        [weakSelf sendEventWithName:@"vadEvent" body:body];
      });
    }
  );
  // The worker owns the cursor from here on (it releases it even if it never runs).
  lease.claimCursor(0);

  {
    std::lock_guard<std::mutex> lock(g_vad_mutex);
    VadPipelineState state;
    state.instanceId = iid;
    state.worker = worker;
    state.running = true;
    g_vad_pipelines[worker->pipelineId] = state;
    g_vad_instance_to_pipeline[iid] = worker->pipelineId;
  }

  try {
    // Registered like every streaming pipeline: the generic control calls find it and its end
    // is reported as `streamingPipelineCompleted` (reason `stopped` after a stop or a replace).
    so_register_and_start_streaming_pipeline(self, worker->pipelineId, worker);
  } catch (...) {
    // A worker that did not start leaves no pipeline behind for the instance.
    std::lock_guard<std::mutex> lock(g_vad_mutex);
    g_vad_pipelines.erase(worker->pipelineId);
    auto pit = g_vad_instance_to_pipeline.find(iid);
    if (pit != g_vad_instance_to_pipeline.end() && pit->second == worker->pipelineId) {
      g_vad_instance_to_pipeline.erase(pit);
    }
    throw;
  }
  resolve(@{ @"pipelineId": [NSString stringWithUTF8String:worker->pipelineId.c_str()] });
  });
}

- (void)runVadOffline:(NSString *)instanceId
      audioInBufferId:(NSString *)audioInBufferId
   segmentOutBufferId:(NSString *)segmentOutBufferId
              options:(NSDictionary *)options
              resolve:(RCTPromiseResolveBlock)resolve
               reject:(RCTPromiseRejectBlock)reject
{
  (void)options;
  if (instanceId == nil || [instanceId length] == 0) {
    reject(@"VAD_INVALID_ARGUMENT", @"instanceId is required", nil);
    return;
  }

  std::string iid = [instanceId UTF8String];
  const VadInstanceView cfgLookup = LookupVadInstance(iid);
  if (!cfgLookup.runtime) {
    reject(@"VAD_INVALID_ARGUMENT", @"VAD instance not initialized", nil);
    return;
  }
  // Looked up above on the module queue (a destroy that follows cannot pull the instance
  // away); the copy holds the runtime, so the run below is off the module queue and safe.
  SherpaOnnxRunInference(@"vad", instanceId, ^{
  VadInstanceView cfg = cfgLookup;

  // The one order of the offline runs (common/OfflineRunCodes.h): kind, existence, not empty.
  PaOfflineSampleView pcmView;
  if (SoRejectIfFailed(so_acquire_offline_input(so_offline_run::kVad,
                                                [audioInBufferId UTF8String] ?: "", -1, -1,
                                                &pcmView),
                       reject)) {
    return;
  }
  if (pcmView.sampleRate > 0) cfg.sampleRate = pcmView.sampleRate;
  const int frameSize = MAX(1, cfg.windowSize);
  int segmentCount = 0;
  int64_t speechDurationUs = 0;
  int chunksProcessed = 0;
  std::vector<SegRecord> records;
  const float *pcmData = pcmView.data;
  const int pcmCount = static_cast<int>(pcmView.count);
  int pcmIndex = 0;
  auto appendSegments = [&](const std::vector<sherpaonnx::VadEngineSegment> &segments) {
    for (const auto &segment : segments) {
      SegRecord r;
      r.id = "seg_off_" + std::to_string(segment.startSample) + "_" +
             std::to_string(segment.endSample);
      r.kind = "speech";
      r.sourceAudioBufferId = [audioInBufferId UTF8String];
      r.startSample = sherpaonnx::VadPositionToSegmentSample(segment.startSample);
      r.endSample = sherpaonnx::VadPositionToSegmentSample(segment.endSample);
      r.sampleRate = cfg.sampleRate;
      r.durationUs = segment.durationUs;
      r.hasConfidence = true;
      r.confidence = 1.0;
      r.payloadJson = "{\"source\":\"vad\",\"engine\":\"vad\",\"decision\":\"model\"}";
      records.push_back(r);
      segmentCount++;
      speechDurationUs += segment.durationUs;
    }
  };
  // The detector throws (Ort::Exception, bad_alloc) on a Run / execution-provider
  // error; that must reject instead of terminating the process.
  std::vector<sherpaonnx::VadEngineSegment> finalSegments;
  sherpaonnx::NativeRunFailure vadRunFailure;
  if (!sherpaonnx::GuardNativeRunReport("SherpaOnnxVoiceActivityDetector", &vadRunFailure, [&] {
        cfg.runtime->reset();
        while (pcmData != nullptr && pcmCount - pcmIndex >= frameSize) {
          cfg.runtime->acceptWaveform(pcmData + pcmIndex, frameSize);
          chunksProcessed += 1;
          appendSegments(cfg.runtime->popSegments());
          pcmIndex += frameSize;
        }
        if (pcmData != nullptr && pcmIndex < pcmCount) {
          // A partial last window: the detector keeps it. The flush adds it to an open segment;
          // without one the engine wrapper scores it in a zero-padded window (positions clamped
          // to the real input), so speech starting there is kept.
          cfg.runtime->acceptWaveform(pcmData + pcmIndex, pcmCount - pcmIndex);
          chunksProcessed += 1;
          appendSegments(cfg.runtime->popSegments());
        }
        cfg.runtime->flush();
        finalSegments = cfg.runtime->popSegments();
      })) {
    if (vadRunFailure.outOfMemory) {
      reject(@"VAD_OUT_OF_MEMORY",
             [NSString stringWithFormat:@"Not enough memory for offline voice activity detection. "
                                        @"Use a streaming VAD pipeline for large inputs. (%s)",
                                        vadRunFailure.message.c_str()],
             nil);
      return;
    }
    reject(@"VAD_INTERNAL_ERROR",
           [NSString stringWithFormat:@"VAD failed: %s", vadRunFailure.message.c_str()], nil);
    return;
  }
  for (const auto &segment : finalSegments) {
    SegRecord r;
    r.id = "seg_off_" + std::to_string(segment.startSample) + "_" +
           std::to_string(segment.endSample);
    r.kind = "speech";
    r.sourceAudioBufferId = [audioInBufferId UTF8String];
    r.startSample = sherpaonnx::VadPositionToSegmentSample(segment.startSample);
    r.endSample = sherpaonnx::VadPositionToSegmentSample(segment.endSample);
    r.sampleRate = cfg.sampleRate;
    r.durationUs = segment.durationUs;
    r.hasConfidence = true;
    r.confidence = 1.0;
    r.payloadJson = "{\"source\":\"vad\",\"engine\":\"vad\",\"decision\":\"model\"}";
    records.push_back(r);
    segmentCount++;
    speechDurationUs += segment.durationUs;
  }

  std::string outId = [segmentOutBufferId UTF8String];
  if ([segmentOutBufferId hasPrefix:@"seg_off_"]) {
    {
      std::lock_guard<std::mutex> lock(g_seg_mutex);
      auto it = g_seg_offline.find(outId);
      if (it != g_seg_offline.end()) {
        it->second->segments = records;
        resolve(@{
          @"chunksProcessed": @((double)chunksProcessed),
          @"unitsRead": @((double)pcmView.count),
          @"unitsWritten": @((double)segmentCount),
          @"segmentCount": @((double)segmentCount),
          @"speechDurationUs": @((double)speechDurationUs)
        });
        return;
      }
    }
    reject(@"VAD_BUFFER_NOT_FOUND", @"Output offline segment buffer not found", nil);
    return;
  }

  if ([segmentOutBufferId hasPrefix:@"seg_live_"]) {
    for (const auto &record : records) {
      std::string segId;
      int segIndex = -1;
      std::string err;
      const bool ok = seg_live_append_segment(
        outId,
        record.kind,
        record.sourceAudioBufferId,
        record.startSample,
        record.endSample,
        record.sampleRate,
        record.durationUs,
        record.hasConfidence,
        record.confidence,
        record.payloadJson,
        &segId,
        &segIndex,
        &err
      );
      if (!ok) {
        reject(@"VAD_BUFFER_KIND_MISMATCH",
               [NSString stringWithUTF8String:err.empty() ? "Failed to append VAD segments to live segment buffer" : err.c_str()],
               nil);
        return;
      }
    }
    resolve(@{
      @"chunksProcessed": @((double)chunksProcessed),
      @"unitsRead": @((double)pcmView.count),
      @"unitsWritten": @((double)segmentCount),
      @"segmentCount": @((double)segmentCount),
      @"speechDurationUs": @((double)speechDurationUs)
    });
    return;
  }

  reject(@"VAD_BUFFER_KIND_MISMATCH", @"runVadOffline expects seg_off_* or seg_live_* segment output buffer", nil);
  });
}

- (void)flushVad:(NSString *)pipelineId
         resolve:(RCTPromiseResolveBlock)resolve
          reject:(RCTPromiseRejectBlock)reject
{
  SherpaOnnxRunPipelineControl(pipelineId, @"VAD_FAILED", reject, ^{
  std::string pid = pipelineId ? [pipelineId UTF8String] : "";
  std::shared_ptr<VadPipelineWorker> worker;
  bool workerRunning = false;
  {
    std::lock_guard<std::mutex> lock(g_vad_mutex);
    auto it = g_vad_pipelines.find(pid);
    if (it == g_vad_pipelines.end()) {
      StreamingPipelineStatus finished;
      if (so_find_finished_streaming_pipeline(pid, &finished)) {
        if (!finished.hasError()) {
          resolve(nil); // finished well: nothing left to flush
        } else {
          RejectFinishedVadControl(reject, pid, finished);
        }
        return;
      }
      reject(@"VAD_PIPELINE_NOT_FOUND", @"VAD pipeline not found", nil);
      return;
    }
    worker = it->second.worker;
    // Read once: the same answer decides the flushing flag and the path below.
    workerRunning = worker && worker->isRunning();
    if (workerRunning) {
      it->second.flushing = true;
    }
  }
  if (!worker) {
    reject(@"VAD_PIPELINE_NOT_FOUND", @"VAD worker not found", nil);
    return;
  }
  if (!workerRunning) {
    // Ended but not stopped yet: the same answer as after the stop, whatever the event timing.
    const StreamingPipelineStatus ended = so_streaming_pipeline_final_status(pid, worker);
    if (!ended.hasError()) {
      resolve(nil);
    } else {
      RejectFinishedVadControl(reject, pid, ended);
    }
    return;
  }
  try {
    auto future = worker->flush();
    future.get();
  } catch (const std::exception &e) {
    {
      std::lock_guard<std::mutex> lock(g_vad_mutex);
      auto it = g_vad_pipelines.find(pid);
      if (it != g_vad_pipelines.end()) it->second.flushing = false;
    }
    reject(@"VAD_INTERNAL_ERROR", [NSString stringWithUTF8String:e.what()], nil);
    return;
  }

  {
    std::lock_guard<std::mutex> lock(g_vad_mutex);
    auto it = g_vad_pipelines.find(pid);
    if (it != g_vad_pipelines.end()) {
      it->second.flushing = false;
    }
  }
  resolve(nil);
  });
}

- (void)resetVad:(NSString *)pipelineId
         resolve:(RCTPromiseResolveBlock)resolve
          reject:(RCTPromiseRejectBlock)reject
{
  SherpaOnnxRunPipelineControl(pipelineId, @"VAD_FAILED", reject, ^{
  std::string pid = pipelineId ? [pipelineId UTF8String] : "";
  std::shared_ptr<VadPipelineWorker> worker;
  {
    std::lock_guard<std::mutex> lock(g_vad_mutex);
    auto it = g_vad_pipelines.find(pid);
    if (it == g_vad_pipelines.end()) {
      StreamingPipelineStatus finished;
      if (so_find_finished_streaming_pipeline(pid, &finished)) {
        RejectFinishedVadControl(reject, pid, finished);
        return;
      }
      reject(@"VAD_PIPELINE_NOT_FOUND", @"VAD pipeline not found", nil);
      return;
    }
    worker = it->second.worker;
  }
  if (!worker) {
    reject(@"VAD_PIPELINE_NOT_FOUND", @"VAD worker not found", nil);
    return;
  }
  if (!worker->isRunning()) {
    RejectFinishedVadControl(reject, pid, so_streaming_pipeline_final_status(pid, worker));
    return;
  }
  try {
    auto future = worker->reset();
    future.get();
  } catch (const std::exception &e) {
    reject(@"VAD_INTERNAL_ERROR", [NSString stringWithUTF8String:e.what()], nil);
    return;
  }
  resolve(nil);
  });
}

- (void)stopVadPipeline:(NSString *)pipelineId
                resolve:(RCTPromiseResolveBlock)resolve
                 reject:(RCTPromiseRejectBlock)reject
{
  SherpaOnnxRunPipelineControl(pipelineId, @"VAD_FAILED", reject, ^{
  std::string pid = [pipelineId UTF8String];
  std::string iid;
  std::shared_ptr<VadPipelineWorker> worker;
  {
    std::lock_guard<std::mutex> lock(g_vad_mutex);
    auto it = g_vad_pipelines.find(pid);
    if (it == g_vad_pipelines.end()) {
      if (so_find_finished_streaming_pipeline(pid)) {
        resolve(nil); // already stopped: stop is an idempotent no-op
        return;
      }
      reject(@"VAD_PIPELINE_NOT_FOUND", @"VAD pipeline not found", nil);
      return;
    }
    worker = it->second.worker;
  }

  // Stop (join) first, then detach: a destroy that runs meanwhile still finds the pipeline
  // and waits for its stop instead of unloading the detector under the running worker.
  if (worker) {
    so_mark_streaming_pipeline_stop_requested(pid, worker);
    worker->stop();
    so_record_stopped_streaming_pipeline(pid, worker);
  }
  {
    std::lock_guard<std::mutex> lock(g_vad_mutex);
    DetachPipelineLocked(pid, &iid);
  }
  resolve(nil);
  });
}

- (void)getVadPipelineStatus:(NSString *)pipelineId
                     resolve:(RCTPromiseResolveBlock)resolve
                      reject:(RCTPromiseRejectBlock)reject
{
  std::shared_ptr<VadPipelineWorker> worker;
  bool isFlushing = false;
  {
    std::lock_guard<std::mutex> lock(g_vad_mutex);
    auto it = g_vad_pipelines.find([pipelineId UTF8String]);
    if (it == g_vad_pipelines.end()) {
      StreamingPipelineStatus finished;
      if (so_find_finished_streaming_pipeline([pipelineId UTF8String], &finished)) {
        NSMutableDictionary *out = [so_streaming_pipeline_status_dictionary(pipelineId, finished) mutableCopy];
        out[@"isRunning"] = @NO;
        out[@"isFlushing"] = @NO;
        out[@"queueDepth"] = @0;
        resolve(out);
        return;
      }
      reject(@"VAD_PIPELINE_NOT_FOUND", @"VAD pipeline not found", nil);
      return;
    }
    worker = it->second.worker;
    isFlushing = it->second.flushing;
  }
  if (!worker) {
    reject(@"VAD_PIPELINE_NOT_FOUND", @"VAD worker not found", nil);
    return;
  }
  StreamingPipelineStatus status = worker->getStatus();
  NSMutableDictionary *out = [so_streaming_pipeline_status_dictionary(pipelineId, status) mutableCopy];
  out[@"isFlushing"] = @(isFlushing);
  out[@"queueDepth"] = @(worker->queueDepthNow());
  resolve(out);
}

- (void)isVadSpeechDetected:(NSString *)instanceId
                    resolve:(RCTPromiseResolveBlock)resolve
                     reject:(RCTPromiseRejectBlock)reject
{
  std::string iid = [instanceId UTF8String];
  const VadInstanceView instance = LookupVadInstance(iid);
  if (!instance.runtime) {
    reject(@"VAD_INVALID_ARGUMENT", @"VAD instance not initialized", nil);
    return;
  }
  std::shared_ptr<VadPipelineWorker> worker;
  {
    std::lock_guard<std::mutex> lock(g_vad_mutex);
    auto pit = g_vad_instance_to_pipeline.find(iid);
    if (pit != g_vad_instance_to_pipeline.end()) {
      auto p = g_vad_pipelines.find(pit->second);
      if (p != g_vad_pipelines.end()) {
        worker = p->second.worker;
      }
    }
  }
  if (worker) {
    resolve(@(worker->isSpeechDetectedNow()));
    return;
  }
  resolve(@(instance.runtime->isSpeechDetected()));
}

- (void)destroyVad:(NSString *)instanceId
          resolve:(RCTPromiseResolveBlock)resolve
           reject:(RCTPromiseRejectBlock)reject
{
    SherpaOnnxRunModelLifecycle(@"vad", ^{
  (void)reject;
  std::string iid = [instanceId UTF8String];
  // Drops the id too, so a destroy also clears an id whose re-init failed; the engine goes first,
  // so a start that follows finds no instance while the pipelines stop.
  std::shared_ptr<sherpaonnx::VadEngineWrapper> runtimeToClose = g_vad_engines.remove(iid);
  StopVadPipelinesForInstance(iid);
  if (runtimeToClose) {
    runtimeToClose->reset();
  }
  resolve(nil);
    });
}

@end
