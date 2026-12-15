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
#include "init/SoEngineRegistry.h"
#include "sherpa-onnx-vad-init.h"

namespace {
// Instance id -> engine, with leases (common/init/SoEngineRegistry.h): every use below holds a
// lease while it touches the engine; a live pipeline holds one for its run.
sherpaonnx::SoEngineRegistry<sherpaonnx::VadEngineWrapper> g_vad_engines;
using VadLease = sherpaonnx::SoEngineLease<sherpaonnx::VadEngineWrapper>;

std::string VadInstanceIdOf(NSString *instanceId) {
  return instanceId != nil ? std::string([instanceId UTF8String] ?: "") : std::string();
}

/** Rejects with the code of `error` (the VAD code row of the shared C++). */
void RejectVad(RCTPromiseRejectBlock reject, const sherpaonnx::SoInitError &error) {
  reject([NSString stringWithUTF8String:sherpaonnx::kVadCodes.codeFor(error.kind)],
         [NSString stringWithUTF8String:error.message.c_str()], nil);
}

/** The lease of `iid`, or none after rejecting VAD_INVALID_ARGUMENT / VAD_INSTANCE_NOT_FOUND. */
VadLease AcquireVadOrReject(const std::string &iid, RCTPromiseRejectBlock reject) {
  sherpaonnx::SoRegistryStatus status = sherpaonnx::SoRegistryStatus::kOk;
  VadLease lease = g_vad_engines.acquire(iid, &status);
  if (!lease) RejectVad(reject, sherpaonnx::SoRegistryError(status, "VAD", iid));
  return lease;
}

/** The live pipeline of each VAD instance and the start reservations (common/SoStartReservations.h). */
SoInstancePipelines &VadPipelines() {
  static SoInstancePipelines pipelines;
  return pipelines;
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
  // The quiesce step first: it revokes the starts that are on their way (they stop their own
  // worker) and stops the pipeline the tracker knows.
  VadPipelines().stopActive(iid);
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
  const std::string iid = VadInstanceIdOf(instanceId);
  if (const sherpaonnx::SoInitError invalid = sherpaonnx::SoCheckInstanceId(iid); invalid.failed()) {
    SherpaRejectInitFailure(reject, sherpaonnx::kVadCodes.codeFor(invalid.kind), invalid.message, "");
    return;
  }
  // The codegen options struct only lives for the duration of this call, so it is converted into
  // owned typed maps here, before the block runs on another queue. A converter only: the keys are
  // the public option names (the envelope plus the rows of vad/sherpa-onnx-vad-init.h, guarded by
  // jest against the codegen spec); an option the caller did not set is not in the map.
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
  putNumber("numThreads", options.numThreads());
  putString("provider", options.provider());
  if (const auto debug = options.debug(); debug.has_value()) {
    optionMap["debug"] = sherpaonnx::OptionValue::Bool(*debug);
  }
  putNumber("sampleRate", options.sampleRate());
  putNumber("scoreThreshold", options.scoreThreshold());
  putNumber("minSpeechDurationMs", options.minSpeechDurationMs());
  putNumber("minSilenceDurationMs", options.minSilenceDurationMs());
  putNumber("maxSpeechDurationMs", options.maxSpeechDurationMs());
  putNumber("windowSize", options.windowSize());
  sherpaonnx::OptionMap pathMap;
  std::string pathError;
  id pathsRaw = options.modelPaths();
  if ([pathsRaw isKindOfClass:[NSDictionary class]] &&
      !SoOptionMapFromDictionary((NSDictionary *)pathsRaw, &pathMap, &pathError)) {
    SherpaRejectInitFailure(reject, sherpaonnx::kVadCodes.codeFor(sherpaonnx::SoInitErrorKind::kInvalidOption),
                            "modelPaths: " + pathError, "");
    return;
  }

  SherpaOnnxRunModelLifecycle(@"vad", ^{
  // Resolved first (a failure leaves the old engine untouched); then the registry re-inits the id:
  // busy check, close, stop the live pipeline, drain, release, load (common/init/SoEngineRegistry.h).
  sherpaonnx::VadEngineConfig config;
  sherpaonnx::SoInitError error = sherpaonnx::ResolveVadInit(optionMap, pathMap, &config);
  sherpaonnx::VadEngineInitializeResult load;
  if (!error.failed()) {
    const sherpaonnx::SoRegistryStatus status = g_vad_engines.reinit(
        iid,
        [&](sherpaonnx::VadEngineWrapper &engine) {
          load = engine.initialize(config);
          return load.success;
        },
        [&] { StopVadPipelinesForInstance(iid); });
    error = sherpaonnx::SoRegistryError(status, "VAD", iid, sherpaonnx::VadLoadError(load));
  }
  if (error.failed()) {
    SherpaRejectInitFailure(reject, sherpaonnx::kVadCodes.codeFor(error.kind), error.message, load.providerReport);
    return;
  }
  resolve(@{ @"executionProvider": SherpaExecutionProviderString(load.executionProvider),
      @"providerAttempts": SherpaProviderAttempts(load.providerReport) });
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
  std::string iid = VadInstanceIdOf(instanceId);
  // Reserved before any lease: a destroy or re-init that runs from here on revokes the start, so
  // it can never miss the pipeline (common/SoStartReservations.h).
  auto reservation = VadPipelines().reserve(iid);
  // The instance first: its engine, leased for the whole run of the pipeline.
  VadLease engine = AcquireVadOrReject(iid, reject);
  if (!engine) return;
  if (audioInBufferId == nil || [audioInBufferId length] == 0 ||
      segmentOutBufferId == nil || [segmentOutBufferId length] == 0) {
    reject(@"VAD_INVALID_ARGUMENT", @"audioInBufferId and segmentOutBufferId are required", nil);
    return;
  }
  std::string aid = [audioInBufferId UTF8String];
  std::string sid = [segmentOutBufferId UTF8String];
  std::shared_ptr<VadPipelineWorker> staleWorker;
  const int sampleRate = engine->sampleRate();
  const int windowSize = engine->windowSize();

  if (![audioInBufferId hasPrefix:@"live_"] || ![segmentOutBufferId hasPrefix:@"seg_live_"]) {
    reject(@"VAD_BUFFER_KIND_MISMATCH", @"VAD live pipeline requires live audio + live segment buffers", nil);
    return;
  }
  // Buffers, in one shared check (lookup, moved, state, the input at the model's rate) that also
  // opens the input cursor. It holds no lock when it returns.
  const BufSpec specs[] = {
    {sobuf::BufKind::LiveAudio, sobuf::Role::In, sobuf::Need::Recording, {sampleRate, 0},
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
  if (!VadPipelines().replaceActive(iid) ||
      (staleWorker && !so_stop_pipeline_for_replace(staleWorker->pipelineId, staleWorker))) {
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
      sampleRate,
      chunkSize,
      windowSize,
      aid,
      sid,
      std::move(engine),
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
    if (!reservation.commit(worker->pipelineId)) {
      // A destroy or re-init of the id ran since the start began and may have missed the worker.
      so_stop_pipeline_for_replace(worker->pipelineId, worker);
      {
        std::lock_guard<std::mutex> lock(g_vad_mutex);
        DetachPipelineLocked(worker->pipelineId, nullptr);
      }
      RejectVad(reject, sherpaonnx::SoRegistryError(sherpaonnx::SoRegistryStatus::kNotFound, "VAD", iid));
      return;
    }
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
  // Leased here, on the module queue: a re-init or destroy that follows waits for the run (or
  // answers busy), so the run below, off the module queue, keeps its engine.
  VadLease lease = AcquireVadOrReject(VadInstanceIdOf(instanceId), reject);
  if (!lease) return;
  auto engine = std::make_shared<VadLease>(std::move(lease));
  SherpaOnnxRunInference(@"vad", instanceId, ^{
  sherpaonnx::VadEngineWrapper &vad = **engine;

  // The one order of the offline runs (common/OfflineRunCodes.h): kind, existence, not empty.
  PaOfflineSampleView pcmView;
  if (SoRejectIfFailed(so_acquire_offline_input(so_offline_run::kVad,
                                                [audioInBufferId UTF8String] ?: "", -1, -1,
                                                &pcmView),
                       reject)) {
    return;
  }
  // The segment output (an empty offline segment buffer) is checked before the run, as on
  // Android; a live segment output is appended to.
  if (![segmentOutBufferId hasPrefix:@"seg_live_"] &&
      SoRejectIfFailed(so_check_offline_segment_out(so_offline_run::kVad,
                                                    [segmentOutBufferId UTF8String] ?: ""),
                       reject)) {
    return;
  }
  const int sampleRate = pcmView.sampleRate > 0 ? pcmView.sampleRate : vad.sampleRate();
  const int frameSize = vad.windowSize();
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
      r.sampleRate = sampleRate;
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
        vad.reset();
        while (pcmData != nullptr && pcmCount - pcmIndex >= frameSize) {
          vad.acceptWaveform(pcmData + pcmIndex, frameSize);
          chunksProcessed += 1;
          appendSegments(vad.popSegments());
          pcmIndex += frameSize;
        }
        if (pcmData != nullptr && pcmIndex < pcmCount) {
          // A partial last window: the detector keeps it. The flush adds it to an open segment;
          // without one the engine wrapper scores it in a zero-padded window (positions clamped
          // to the real input), so speech starting there is kept.
          vad.acceptWaveform(pcmData + pcmIndex, pcmCount - pcmIndex);
          chunksProcessed += 1;
          appendSegments(vad.popSegments());
        }
        vad.flush();
        finalSegments = vad.popSegments();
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
    r.sampleRate = sampleRate;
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
  const std::string iid = VadInstanceIdOf(instanceId);
  VadLease instance = AcquireVadOrReject(iid, reject);
  if (!instance) return;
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
  resolve(@(instance->isSpeechDetected()));
}

- (void)destroyVad:(NSString *)instanceId
          resolve:(RCTPromiseResolveBlock)resolve
           reject:(RCTPromiseRejectBlock)reject
{
    SherpaOnnxRunModelLifecycle(@"vad", ^{
  const std::string iid = VadInstanceIdOf(instanceId);
  // Deferred-free: the id is gone at once (no new use), its live pipelines are stopped, and the
  // engine is released when its last running use ends. Never waits, never busy; an uninitialized
  // id is dropped too, an unknown one is a no-op.
  const sherpaonnx::SoRegistryStatus status =
      g_vad_engines.remove(iid, [&] { StopVadPipelinesForInstance(iid); });
  if (status == sherpaonnx::SoRegistryStatus::kOk || status == sherpaonnx::SoRegistryStatus::kNotFound) {
    resolve(nil);
    return;
  }
  RejectVad(reject, sherpaonnx::SoRegistryError(status, "VAD", iid));
    });
}

@end
