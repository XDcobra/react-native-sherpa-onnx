/**
 * SherpaOnnx+PipelineAudio.mm
 *
 * Unified pipeline audio buffer registry for iOS.
 * Mirrors the Kotlin PipelineAudioRegistry with two buffer kinds:
 * - OfflineEntry: immutable PCM (in-memory or file-backed)
 * - LiveEntry: streaming PCM with ring buffer, optional WAV spool, consumer cursors
 *
 * Implements all TurboModule methods for createOfflineAudioBuffer*, createEmptyLiveAudioBuffer,
 * appendSamples*, finalize, save, info, release, and file ingest.
 * Mic capture methods are implemented in SherpaOnnx+PipelineAudioMic.mm.
 */

#import "../../SherpaOnnx.h"
#include "SoError.h"
#include "SoReject.h"
#import "../../lifecycle/SherpaOnnxInferenceQueue.h"
#import <React/RCTLog.h>
#import "fileio/FileIOResolver.h"
#import "fileio/FileIOStreamCopy.h"
#include "sherpa-onnx/c-api/cxx-api.h"
#include "PaLiveEntry.h"
#include "AudioRegistry.h"
#include "PaResample.h"
#include "AudioDecodeSession.h"
#include "AudioEncodeSession.h"
#include "AudioVisualization.h"
#include "AudioVisualizationSidecar.h"
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <string>
#include <set>
#include <fstream>
#include <functional>
#include <algorithm>
#include <cmath>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <cerrno>
#include <thread>
#include <chrono>
#include <memory>
#include <stdexcept>
#include <sys/mman.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>

// ==================== Error Codes ====================
static dispatch_queue_t SherpaAudioDecodeQueue(void) {
  static dispatch_once_t onceToken;
  static dispatch_queue_t queue;
  dispatch_once(&onceToken, ^{
    queue = dispatch_queue_create("com.sherpaonnx.audio-decode", DISPATCH_QUEUE_SERIAL);
  });
  return queue;
}

/**
 * Concurrent queue for file ingests (as Android's decode thread pool): an ingest with
 * backpressure 'block' waits for the readers of its live buffer (a player feeds it at playback
 * speed, a paused one not at all), so it must not hold up the serial decode queue.
 */
static dispatch_queue_t SherpaAudioIngestQueue(void) {
  static dispatch_once_t onceToken;
  static dispatch_queue_t queue;
  dispatch_once(&onceToken, ^{
    dispatch_queue_attr_t attr = dispatch_queue_attr_make_with_qos_class(
        DISPATCH_QUEUE_CONCURRENT, QOS_CLASS_USER_INITIATED, 0);
    queue = dispatch_queue_create("com.sherpaonnx.audio-ingest", attr);
  });
  return queue;
}

/** Concurrent queue for saveAudioAsFile encodes: off the module thread, several saves can run at once. */
static dispatch_queue_t SherpaAudioSaveQueue(void) {
  static dispatch_once_t onceToken;
  static dispatch_queue_t queue;
  dispatch_once(&onceToken, ^{
    dispatch_queue_attr_t attr = dispatch_queue_attr_make_with_qos_class(
        DISPATCH_QUEUE_CONCURRENT, QOS_CLASS_USER_INITIATED, 0);
    queue = dispatch_queue_create("com.sherpaonnx.audio-save", attr);
  });
  return queue;
}

static NSString *const kPAErrBufferNotFound   = @"AUDIO_BUFFER_NOT_FOUND";
static NSString *const kPAErrInvalidArgument  = @"AUDIO_INVALID_ARGUMENT";
static NSString *const kPAErrInvalidState     = @"AUDIO_INVALID_STATE";
// Set by the shared C++ registry (pa_create_offline_from_difference); listed for parity.
static NSString *const kPAErrSampleRateMismatch = @"AUDIO_SAMPLE_RATE_MISMATCH";
static NSString *const kPAErrChannelCountMismatch = @"AUDIO_CHANNEL_COUNT_MISMATCH";
static NSString *const kPAErrFileNotFound     = @"AUDIO_FILE_NOT_FOUND";
static NSString *const kPAErrFileReadError    = @"AUDIO_FILE_READ_FAILED";
static NSString *const kPAErrFileWriteError   = @"AUDIO_FILE_WRITE_FAILED";
static NSString *const kPAErrBufferNotRecording = @"AUDIO_BUFFER_NOT_RECORDING";
static NSString *const kPAErrTransferInvalidState = @"AUDIO_TRANSFER_INVALID_STATE";
static NSString *const kPAErrTransferSpoolUnavailable = @"AUDIO_TRANSFER_SPOOL_UNAVAILABLE";
static NSString *const kPAErrTransferCursorsActive = @"AUDIO_TRANSFER_CURSORS_ACTIVE";
static NSString *const kPAErrBufferInvalidated = @"AUDIO_BUFFER_INVALIDATED";
static NSString *const kPAErrSourceModified = @"AUDIO_BUFFER_SOURCE_MODIFIED";
static NSString *const kPAErrSpoolUnavailable = @"AUDIO_SPOOL_UNAVAILABLE";
static NSString *const kPAErrInternalError    = @"AUDIO_INTERNAL_ERROR";

// Source constants, pa_resampleLinear, pa_writeWavHeaderToStream, and PaLiveEntry are defined in PaLiveEntry.h (included above).

// ==================== WAV Utilities ====================

// pa_writeWavHeaderToStream is provided by PaLiveEntry.h

// PaMmapRegion / PaOfflineEntry / registry SoT: android/src/main/cpp/audiobuffer/
// (AudioRegistry.h / PaOfflineEntry.h / PaLiveEntry.h)

// PaLiveEntry is defined in PaLiveEntry.h (included above).

// omit / null / 0 → keep source rate; >0 force; <0 throws InvalidArgument (Android parity).
static int pa_resolveEffectiveTargetSampleRateHz(NSDictionary *options, int sourceRate) {
  if (options == nil) return sourceRate;
  id raw = options[@"targetSampleRateHz"];
  if (raw == nil || raw == [NSNull null]) return sourceRate;
  int requested = [raw intValue];
  if (requested == 0) return sourceRate;
  if (requested < 0) {
    @throw [NSException exceptionWithName:@"InvalidArgument"
                                   reason:@"targetSampleRateHz must be >= 0"
                                 userInfo:nil];
  }
  return requested;
}

// ==================== Registry ====================

// g_pa_* registry lives in AudioRegistry.cpp; cancel maps stay bridge-local.
static std::unordered_map<std::string, std::shared_ptr<std::atomic<bool>>> g_pa_saveCancelFlags;
static std::mutex g_pa_saveCancelMutex;
static std::unordered_map<std::string, std::shared_ptr<std::atomic<bool>>> g_pa_decodeCancelFlags;
static std::mutex g_pa_decodeCancelMutex;

// Module teardown (JS reload): ends every running decode and ingest, so none stays blocked
// behind a reader that stopped. See SherpaOnnx.mm invalidate.
extern "C" void paCancelAllDecodes(void) {
  std::lock_guard<std::mutex> lock(g_pa_decodeCancelMutex);
  for (auto &kv : g_pa_decodeCancelFlags) kv.second->store(true);
}

struct PaFileIngestStatus {
  bool isRunning = true;
  int64_t framesIngested = 0;
  int64_t totalFramesEstimate = 0;
  int percent = 0;
  std::string error;
  /** Set by the prune pass the first time it sees the ingest finished. */
  int64_t finishedSeenAtMs = 0;
};

struct PaVisualizationOptions {
  int barCount = 96;
  double minHz = 60.0;
  double maxHz = 0.0;
  int fftSize = 2048;
  int hopSize = 1024;
  bool includeTimeline = false;
  int frameCount = 0;
  double frameDurationUs = 0.0;
  double maxAnalysisDurationUs = 0.0;
  int levelsMaxStftFrames = 1024;
  int analysisSampleRateHz = 0;
  NSString *progressOperationId = nil;
  sherpa::AudioVisualizationAggregateMode aggregateMode =
      sherpa::AudioVisualizationAggregateMode::MAX_HOLD;
};

static void pa_emitVisualizationProgress(
  __weak SherpaOnnx *weakEmitter,
  NSString *operationId,
  NSString *phase,
  double phasePercent,
  int64_t framesDecoded,
  int64_t totalFramesEstimate,
  int64_t stftWindowsDone,
  int64_t stftWindowsTotal
) {
  if (!operationId || operationId.length == 0) {
    return;
  }
  dispatch_async(dispatch_get_main_queue(), ^{
    SherpaOnnx *emitter = weakEmitter;
    if (!emitter) {
      return;
    }
    [emitter sendEventWithName:@"visualizationProgress" body:@{
      @"operationId": operationId,
      @"phase": phase ?: @"analysis",
      @"phasePercent": @(std::max(0.0, std::min(1.0, phasePercent))),
      @"framesDecoded": @((double)framesDecoded),
      @"totalFramesEstimate": @((double)totalFramesEstimate),
      @"stftWindowsDone": @((double)stftWindowsDone),
      @"stftWindowsTotal": @((double)stftWindowsTotal),
    }];
  });
}

static bool pa_parseVisualizationOptions(
  NSDictionary *options,
  PaVisualizationOptions &out,
  NSString **errCode,
  NSString **errMsg
) {
  NSString *kind = options[@"kind"];
  if (kind != nil && ![kind isEqualToString:@"spectrum_bars"]) {
    if (errCode) *errCode = @"AUDIO_VISUALIZATION_INVALID_OPTIONS";
    if (errMsg) *errMsg = @"kind must be 'spectrum_bars'";
    return false;
  }

  NSString *timeAggregate = options[@"timeAggregate"];
  if (timeAggregate != nil) {
    if ([timeAggregate isEqualToString:@"max_hold"]) {
      out.aggregateMode = sherpa::AudioVisualizationAggregateMode::MAX_HOLD;
    } else if ([timeAggregate isEqualToString:@"mean"]) {
      out.aggregateMode = sherpa::AudioVisualizationAggregateMode::MEAN;
    } else {
      if (errCode) *errCode = @"AUDIO_VISUALIZATION_INVALID_OPTIONS";
      if (errMsg) *errMsg = @"timeAggregate must be 'max_hold' or 'mean'";
      return false;
    }
  }

  NSNumber *barCount = options[@"barCount"];
  if (barCount != nil) {
    out.barCount = std::max(8, std::min(512, [barCount intValue]));
  }

  NSNumber *minHz = options[@"minHz"];
  if (minHz != nil) {
    out.minHz = std::max(10.0, [minHz doubleValue]);
  }

  NSNumber *maxHz = options[@"maxHz"];
  if (maxHz != nil) {
    out.maxHz = [maxHz doubleValue];
  }

  NSNumber *frameCount = options[@"frameCount"];
  NSNumber *frameDurationUs = options[@"frameDurationUs"];
  NSNumber *includeTimeline = options[@"includeTimeline"];

  const bool hasFrameCount = frameCount != nil && [frameCount intValue] > 0;
  const bool hasFrameDuration = frameDurationUs != nil;
  out.includeTimeline =
    (includeTimeline != nil && [includeTimeline boolValue]) ||
    hasFrameCount ||
    hasFrameDuration;

  if (hasFrameCount) {
    out.frameCount = [frameCount intValue];
    if (out.frameCount < 8 || out.frameCount > 512) {
      if (errCode) *errCode = @"AUDIO_VISUALIZATION_INVALID_OPTIONS";
      if (errMsg) *errMsg = @"frameCount must be between 8 and 512";
      return false;
    }
    out.frameDurationUs = 0.0;
  } else if (hasFrameDuration) {
    out.frameDurationUs = [frameDurationUs doubleValue];
    if (out.frameDurationUs < 50000.0 || out.frameDurationUs > 10000000.0) {
      if (errCode) *errCode = @"AUDIO_VISUALIZATION_INVALID_OPTIONS";
      if (errMsg) *errMsg = @"frameDurationUs must be between 50000 and 10000000";
      return false;
    }
  }

  if (out.includeTimeline && out.frameCount <= 0 && out.frameDurationUs <= 0.0) {
    out.frameDurationUs = 500000.0;
  }

  NSNumber *maxAnalysisDurationUs = options[@"maxAnalysisDurationUs"];
  if (maxAnalysisDurationUs != nil) {
    out.maxAnalysisDurationUs = std::max(0.0, [maxAnalysisDurationUs doubleValue]);
  }

  NSNumber *levelsMaxStftFrames = options[@"levelsMaxStftFrames"];
  if (levelsMaxStftFrames != nil) {
    out.levelsMaxStftFrames = std::max(64, std::min(4096, [levelsMaxStftFrames intValue]));
  }

  NSNumber *analysisSampleRateHz = options[@"analysisSampleRateHz"];
  if (analysisSampleRateHz != nil) {
    const int raw = [analysisSampleRateHz intValue];
    if (raw == 0) {
      out.analysisSampleRateHz = 0;
    } else if (raw >= 4000 && raw <= 96000) {
      out.analysisSampleRateHz = raw;
    } else {
      if (errCode) *errCode = @"AUDIO_VISUALIZATION_INVALID_OPTIONS";
      if (errMsg) *errMsg = @"analysisSampleRateHz must be 0 or between 4000 and 96000";
      return false;
    }
  }

  NSString *progressOperationId = options[@"progressOperationId"];
  if (progressOperationId != nil) {
    NSString *trimmed = [progressOperationId stringByTrimmingCharactersInSet:
      [NSCharacterSet whitespaceAndNewlineCharacterSet]];
    if (trimmed.length > 0) {
      out.progressOperationId = trimmed;
    }
  }

  return true;
}

static sherpa::AudioVisualizationConfig pa_makeVisualizationConfig(
  int sampleRate,
  const PaVisualizationOptions &options
) {
  sherpa::AudioVisualizationConfig cfg;
  cfg.sampleRate = std::max(1, sampleRate);
  cfg.barCount = options.barCount;
  cfg.minHz = static_cast<float>(options.minHz);
  cfg.maxHz = static_cast<float>(options.maxHz);
  cfg.fftSize = options.fftSize;
  cfg.hopSize = options.hopSize;
  cfg.aggregateMode = options.aggregateMode;
  cfg.timeline.enabled = options.includeTimeline || options.frameCount > 0 || options.frameDurationUs > 0.0;
  cfg.timeline.frameCount = options.frameCount;
  cfg.timeline.frameDurationUs = options.frameDurationUs;
  cfg.timeline.maxAnalysisSamples =
    options.maxAnalysisDurationUs > 0.0
      ? static_cast<int64_t>((cfg.sampleRate * options.maxAnalysisDurationUs) / 1000000.0)
      : 0;
  cfg.levels.maxStftFrames =
    cfg.timeline.enabled ? 0 : std::max(0, options.levelsMaxStftFrames);
  return cfg;
}

static sherpa::AudioVisualizationProfile pa_computeVisualizationFromSamples(
  const float *samples,
  int sampleCount,
  int sampleRate,
  const PaVisualizationOptions &options,
  __weak SherpaOnnx *progressEmitter
) {
  auto cfg = pa_makeVisualizationConfig(sampleRate, options);
  sherpa::AudioVisualizationAccumulator accumulator(cfg);
  if (!options.includeTimeline && sampleCount > 0) {
    accumulator.setExpectedTotalSamples(static_cast<int64_t>(sampleCount));
  }
  if (options.progressOperationId.length > 0) {
    NSString *opId = options.progressOperationId;
    accumulator.setAnalysisProgressCallback(
      [progressEmitter, opId](int64_t stftDone, int64_t stftTotal) {
        const double pct = static_cast<double>(stftDone) /
          static_cast<double>(std::max<int64_t>(1, stftTotal));
        pa_emitVisualizationProgress(
          progressEmitter,
          opId,
          @"analysis",
          pct,
          0,
          0,
          stftDone,
          stftTotal);
      });
  }
  if (samples != nullptr && sampleCount > 0) {
    accumulator.feed(samples, sampleCount);
  }
  return accumulator.finish();
}

static sherpa::AudioVisualizationProfile pa_computeVisualizationFromFile(
  const std::string &path,
  const PaVisualizationOptions &options,
  __weak SherpaOnnx *progressEmitter
) {
  sherpa::AudioDecodeConfig decodeConfig;
  decodeConfig.targetSampleRate =
    options.analysisSampleRateHz > 0 ? options.analysisSampleRateHz : 0;
  decodeConfig.forceMono = true;
  decodeConfig.chunkSize = 8192;
  decodeConfig.allowDemuxerAutoProbe = true;

  int64_t probedDurationUs = -1;
  try {
    const auto probeResult = sherpa::probeFileDuration(path.c_str(), -1);
    probedDurationUs = probeResult.durationUs;
  } catch (...) {
    probedDurationUs = -1;
  }

  std::atomic<bool> cancelFlag(false);
  std::unique_ptr<sherpa::AudioVisualizationAccumulator> accumulator;
  int outputSampleRate = 16000;
  const bool hasProgress = options.progressOperationId.length > 0;
  NSString *progressOpId = options.progressOperationId;

  auto attachAnalysisProgress = [&](sherpa::AudioVisualizationAccumulator &acc) {
    if (!hasProgress) {
      return;
    }
    acc.setAnalysisProgressCallback(
      [progressEmitter, progressOpId](int64_t stftDone, int64_t stftTotal) {
        const double pct = static_cast<double>(stftDone) /
          static_cast<double>(std::max<int64_t>(1, stftTotal));
        pa_emitVisualizationProgress(
          progressEmitter,
          progressOpId,
          @"analysis",
          pct,
          0,
          0,
          stftDone,
          stftTotal);
      });
  };

  auto onStreamInfo = [&](int sourceSampleRate, int /* sourceChannels */) {
    outputSampleRate = options.analysisSampleRateHz > 0
      ? options.analysisSampleRateHz
      : (sourceSampleRate > 0 ? sourceSampleRate : 16000);
    auto cfg = pa_makeVisualizationConfig(outputSampleRate, options);
    accumulator = std::make_unique<sherpa::AudioVisualizationAccumulator>(cfg);
    if (probedDurationUs > 0 && !options.includeTimeline) {
      const int64_t expectedSamples =
          (probedDurationUs * static_cast<int64_t>(outputSampleRate)) / 1000000;
      accumulator->setExpectedTotalSamples(expectedSamples);
    }
    attachAnalysisProgress(*accumulator);
  };

  auto onChunk = [&](const float *samples, int frameCount) {
    if (!accumulator) {
      auto cfg = pa_makeVisualizationConfig(outputSampleRate, options);
      accumulator = std::make_unique<sherpa::AudioVisualizationAccumulator>(cfg);
      attachAnalysisProgress(*accumulator);
    }
    accumulator->feed(samples, frameCount);
    if (accumulator->isAnalysisCapReached()) {
      cancelFlag.store(true, std::memory_order_relaxed);
    }
  };

  sherpa::DecodeProgressCallback onDecodeProgress = nullptr;
  if (hasProgress) {
    onDecodeProgress = [progressEmitter, progressOpId](
        int64_t framesDecoded, int64_t totalEstimate, int percent) {
      pa_emitVisualizationProgress(
        progressEmitter,
        progressOpId,
        @"decode",
        static_cast<double>(percent) / 100.0,
        framesDecoded,
        totalEstimate,
        0,
        0);
    };
  }

  auto decodeResult = sherpa::decodeFile(
    path.c_str(),
    decodeConfig,
    onChunk,
    onDecodeProgress,
    onStreamInfo,
    cancelFlag
  );

  if (!accumulator) {
    auto cfg = pa_makeVisualizationConfig(
      decodeResult.sourceSampleRate > 0 ? decodeResult.sourceSampleRate : 16000,
      options
    );
    accumulator = std::make_unique<sherpa::AudioVisualizationAccumulator>(cfg);
  }

  return accumulator->finish();
}

static NSDictionary *pa_visualizationProfileToDict(
  sherpa::AudioVisualizationProfile profile
) {
  NSMutableArray *levels = [NSMutableArray arrayWithCapacity:profile.levels.size()];
  for (float raw : profile.levels) {
    double clamped = std::max(0.0, std::min(1.0, static_cast<double>(raw)));
    [levels addObject:@(clamped)];
  }

  NSString *framesTransferId = nil;
  if (profile.frameCount > 0 && !profile.frames.empty()) {
    std::string transferId = sherpa::storeVisualizationFramesForTransfer(std::move(profile.frames));
    if (!transferId.empty()) {
      framesTransferId = [NSString stringWithUTF8String:transferId.c_str()];
    }
  }

  NSMutableDictionary *out = [@{
    @"kind": @"spectrum_bars",
    @"sampleRate": @(std::max(0, profile.sampleRate)),
    @"durationUs": @(std::max<int64_t>(0, profile.durationUs)),
    @"barCount": @(profile.barCount),
    @"levels": levels,
    @"frameCount": @(std::max(0, profile.frameCount)),
    @"frameDurationUs": @(std::max(0.0, profile.frameDurationUs)),
  } mutableCopy];

  if (framesTransferId != nil && framesTransferId.length > 0) {
    out[@"framesTransferId"] = framesTransferId;
  }

  return out;
}

static std::unordered_map<std::string, std::shared_ptr<PaFileIngestStatus>> g_pa_fileIngestStatuses;
static std::mutex g_pa_fileIngestMutex;
// Live buffers with a file ingest running (under g_pa_fileIngestMutex): one ingest per buffer at
// a time, two would interleave their chunks into one stream.
static std::unordered_set<std::string> g_pa_ingestingLiveBuffers;

/** A finished ingest's status stays readable this long, then it is dropped. */
static constexpr int64_t kPaFinishedIngestRetentionMs = 10 * 60 * 1000;

/** Caller holds g_pa_fileIngestMutex. */
static void pa_pruneFinishedIngestsLocked()
{
  const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::steady_clock::now().time_since_epoch())
                          .count();
  for (auto it = g_pa_fileIngestStatuses.begin(); it != g_pa_fileIngestStatuses.end();) {
    auto &status = it->second;
    if (!status->isRunning) {
      if (status->finishedSeenAtMs == 0) status->finishedSeenAtMs = now;
      if (now - status->finishedSeenAtMs > kPaFinishedIngestRetentionMs) {
        it = g_pa_fileIngestStatuses.erase(it);
        continue;
      }
    }
    ++it;
  }
}

// pa_generate_id: AudioRegistry.cpp


// Threshold / tempDir / pa_* registry helpers: AudioRegistry.cpp
// Bridge keeps TurboModule methods below.

@implementation SherpaOnnx (PipelineAudio)

#if __has_include(<SherpaOnnxSpec/SherpaOnnxSpec.h>)

// ---- Offline: empty (output target for TTS) ----
- (void)createEmptyOfflineAudioBuffer:(double)sampleRate
                         channelCount:(NSNumber *)channelCount
                              resolve:(RCTPromiseResolveBlock)resolve
                               reject:(RCTPromiseRejectBlock)reject
{
  @try {
    if (sampleRate <= 0) { reject(kPAErrInvalidArgument, @"sampleRate must be > 0", nil); return; }
    int ch = channelCount ? [channelCount intValue] : 1;
    if (ch != 1) { reject(kPAErrInvalidArgument, @"Only mono (channelCount=1) is supported", nil); return; }

    std::string bufferId = pa_generate_id("off");
    auto entry = std::make_shared<PaOfflineEntry>();
    entry->bufferId = bufferId;
    entry->sampleRate = (int)sampleRate;
    entry->channelCount = ch;
    // samples is empty — will be populated by TTS synthesis
    {
      std::lock_guard<std::mutex> lock(g_pa_mutex);
      g_pa_offline[bufferId] = entry;
    }
    resolve(entry->toDict());
  } @catch (NSException *e) {
    reject(kPAErrInternalError, e.reason, nil);
  }
}

// ---- Offline: decode file (parity with Android decodeFileToOfflineBuffer + decodeProgress) ----
- (void)decodeFileToOfflineBuffer:(NSDictionary *)source
               targetSampleRateHz:(double)targetSampleRateHz
                        forceMono:(BOOL)forceMono
              allowDemuxerAutoProbe:(BOOL)allowDemuxerAutoProbe
                      operationId:(NSString *)operationId
                          resolve:(RCTPromiseResolveBlock)resolve
                           reject:(RCTPromiseRejectBlock)reject
{
  if (!source || [source count] == 0) {
    reject(kPAErrInvalidArgument, @"source is required", nil);
    return;
  }
  if (!operationId || [operationId length] == 0) {
    reject(kPAErrInvalidArgument, @"operationId is required", nil);
    return;
  }

  auto cancelFlag = std::make_shared<std::atomic<bool>>(false);
  std::string opId = [operationId UTF8String];
  {
    std::lock_guard<std::mutex> lock(g_pa_decodeCancelMutex);
    g_pa_decodeCancelFlags[opId] = cancelFlag;
  }

  NSString *errCode = nil;
  NSString *errMsg = nil;
  FileIOReadHandle *readHandle = [FileIOResolver resolveSource:source error:&errCode message:&errMsg];
  if (!readHandle) {
    {
      std::lock_guard<std::mutex> lock(g_pa_decodeCancelMutex);
      g_pa_decodeCancelFlags.erase(opId);
    }
    reject(errCode ?: kPAErrFileNotFound, errMsg ?: @"Failed to resolve audio source", nil);
    return;
  }

  NSString *sourcePath = nil;
  NSString *tmpPath = nil;
  if (readHandle.isFilePath) {
    sourcePath = readHandle.filePath;
  } else {
    tmpPath = [NSTemporaryDirectory() stringByAppendingPathComponent:
               [NSString stringWithFormat:@"fileio_buf_%@", [[NSUUID UUID] UUIDString]]];
    NSOutputStream *out = [NSOutputStream outputStreamToFileAtPath:tmpPath append:NO];
    [out open];
    [readHandle.stream open];
    uint8_t buf[65536];
    NSInteger bytesRead;
    while ((bytesRead = [readHandle.stream read:buf maxLength:sizeof(buf)]) > 0) {
      [out write:buf maxLength:bytesRead];
    }
    [out close];
    sourcePath = tmpPath;
  }

  __weak SherpaOnnx *weakSelf = self;
  std::string path = [sourcePath UTF8String];
  NSString *tmpPathCleanup = tmpPath;
  int targetRate = (int)targetSampleRateHz;

  dispatch_async(SherpaAudioDecodeQueue(), ^{
    @autoreleasepool {
      NSString *outF32 = [NSTemporaryDirectory() stringByAppendingPathComponent:
        [NSString stringWithFormat:@"pa_off_decode_%@.f32", [[NSUUID UUID] UUIDString]]];
      std::string outPathStr = [outF32 UTF8String];
      FILE *outFile = fopen(outPathStr.c_str(), "wb");
      if (!outFile) {
        [readHandle cleanup];
        if (tmpPathCleanup) {
          [[NSFileManager defaultManager] removeItemAtPath:tmpPathCleanup error:nil];
        }
        {
          std::lock_guard<std::mutex> lk(g_pa_decodeCancelMutex);
          g_pa_decodeCancelFlags.erase(opId);
        }
        dispatch_async(dispatch_get_main_queue(), ^{
          reject(@"DECODE_INTERNAL_ERROR", @"Cannot open temp file for decoded PCM", nil);
        });
        return;
      }

      int64_t totalSamplesWritten = 0;
      bool writeError = false;
      // The chunk count is frames; the PCM is interleaved (frames * channels floats).
      int outChannels = 1;
      auto onChunk = [&](const float *samples, int frameCount) {
        if (writeError || cancelFlag->load()) return;
        const size_t count = (size_t)frameCount * (size_t)outChannels;
        size_t w = fwrite(samples, sizeof(float), count, outFile);
        if (w != count) {
          writeError = true;
        } else {
          totalSamplesWritten += (int64_t)count;
        }
      };

      int srcSampleRate = 0;
      int srcChannels = 0;
      auto onStreamInfo = [&srcSampleRate, &srcChannels, &outChannels, forceMono](int sr, int ch) {
        srcSampleRate = sr;
        srcChannels = ch;
        outChannels = forceMono ? 1 : std::max(ch, 1);
      };

      auto onProgress = [weakSelf, operationId, &srcSampleRate, &srcChannels](
          int64_t framesDecoded, int64_t totalEstimate, int percent) {
        SherpaOnnx *strongSelf = weakSelf;
        if (!strongSelf) return;
        // Copy now: srcSampleRate/srcChannels live on the decode block's stack
        // (captured by reference), which is gone when the main queue runs this.
        const int sampleRate = srcSampleRate;
        const int channels = srcChannels;
        dispatch_async(dispatch_get_main_queue(), ^{
          [strongSelf sendEventWithName:@"decodeProgress" body:@{
            @"operationId": operationId,
            @"framesDecoded": @((double)framesDecoded),
            @"totalFramesEstimate": @((double)totalEstimate),
            @"percent": @(percent),
            @"sourceSampleRate": @(sampleRate),
            @"sourceChannels": @(channels),
          }];
        });
      };

      try {
        sherpa::AudioDecodeConfig config;
        config.targetSampleRate = targetRate;
        config.forceMono = forceMono;
        config.chunkSize = 8192;
        config.allowDemuxerAutoProbe = allowDemuxerAutoProbe;

        auto result = sherpa::decodeFile(path.c_str(), config, onChunk, onProgress, onStreamInfo, *cancelFlag);
        fclose(outFile);
        outFile = NULL;

        [readHandle cleanup];
        if (tmpPathCleanup) {
          [[NSFileManager defaultManager] removeItemAtPath:tmpPathCleanup error:nil];
        }

        if (writeError) {
          unlink(outPathStr.c_str());
          {
            std::lock_guard<std::mutex> lk(g_pa_decodeCancelMutex);
            g_pa_decodeCancelFlags.erase(opId);
          }
          dispatch_async(dispatch_get_main_queue(), ^{
            reject(@"DECODE_INTERNAL_ERROR", @"Write error while decoding audio", nil);
          });
          return;
        }

        int numSamples = (int)totalSamplesWritten;
        int srcSr = result.sourceSampleRate > 0 ? result.sourceSampleRate : srcSampleRate;
        int outSampleRate = targetRate > 0 ? targetRate : (srcSr > 0 ? srcSr : 16000);
        if (outSampleRate <= 0) {
          outSampleRate = 16000;
        }

        if (numSamples <= 0) {
          unlink(outPathStr.c_str());
          {
            std::lock_guard<std::mutex> lk(g_pa_decodeCancelMutex);
            g_pa_decodeCancelFlags.erase(opId);
          }
          dispatch_async(dispatch_get_main_queue(), ^{
            reject(@"DECODE_EMPTY", @"No samples decoded", nil);
          });
          return;
        }

        long rawSize = (long)numSamples * 4L;
        long threshold = pa_file_origin_threshold_bytes();
        std::string bufferId = pa_generate_id("off");

        std::shared_ptr<PaOfflineEntry> entry = std::make_shared<PaOfflineEntry>();
        entry->bufferId = bufferId;
        entry->sampleRate = outSampleRate;
        // Interleaved PCM written by decodeFile: 1 when forceMono, else the source channel count.
        entry->channelCount = result.outputChannels > 0 ? result.outputChannels : 1;

        if (rawSize >= threshold) {
          auto region = PaMmapRegion::mapFile(outPathStr, 0, true);
          if (!region) {
            unlink(outPathStr.c_str());
            {
              std::lock_guard<std::mutex> lk(g_pa_decodeCancelMutex);
              g_pa_decodeCancelFlags.erase(opId);
            }
            dispatch_async(dispatch_get_main_queue(), ^{
              reject(kPAErrInternalError, @"Failed to mmap decoded audio", nil);
            });
            return;
          }
          entry->mmapRegion = std::move(region);
        } else {
          std::vector<float> samples((size_t)numSamples);
          FILE *rf = fopen(outPathStr.c_str(), "rb");
          if (!rf) {
            unlink(outPathStr.c_str());
            {
              std::lock_guard<std::mutex> lk(g_pa_decodeCancelMutex);
              g_pa_decodeCancelFlags.erase(opId);
            }
            dispatch_async(dispatch_get_main_queue(), ^{
              reject(kPAErrInternalError, @"Failed to read decoded audio", nil);
            });
            return;
          }
          size_t nread = fread(samples.data(), sizeof(float), (size_t)numSamples, rf);
          fclose(rf);
          unlink(outPathStr.c_str());
          if (nread != (size_t)numSamples) {
            {
              std::lock_guard<std::mutex> lk(g_pa_decodeCancelMutex);
              g_pa_decodeCancelFlags.erase(opId);
            }
            dispatch_async(dispatch_get_main_queue(), ^{
              reject(kPAErrInternalError, @"Short read of decoded audio", nil);
            });
            return;
          }
          entry->samples = std::move(samples);
        }

        {
          std::lock_guard<std::mutex> lock(g_pa_mutex);
          g_pa_offline[bufferId] = entry;
        }
        {
          std::lock_guard<std::mutex> lk(g_pa_decodeCancelMutex);
          g_pa_decodeCancelFlags.erase(opId);
        }

        NSDictionary *dict = entry->toDict();
        dispatch_async(dispatch_get_main_queue(), ^{
          resolve(dict);
        });
      } catch (const SoCodedError &e) {
        if (outFile) {
          fclose(outFile);
        }
        unlink(outPathStr.c_str());
        [readHandle cleanup];
        if (tmpPathCleanup) {
          [[NSFileManager defaultManager] removeItemAtPath:tmpPathCleanup error:nil];
        }
        {
          std::lock_guard<std::mutex> lk(g_pa_decodeCancelMutex);
          g_pa_decodeCancelFlags.erase(opId);
        }
        std::string code = e.code().compare(0, 7, "DECODE_") == 0 ? e.code() : "DECODE_INTERNAL_ERROR";
        std::string message = e.message();
        dispatch_async(dispatch_get_main_queue(), ^{
          reject(SoNSString(code.c_str(), @"DECODE_INTERNAL_ERROR"),
                 SoNSString(message.c_str(), @"Native error"), nil);
        });
      } catch (const std::runtime_error &e) {
        if (outFile) {
          fclose(outFile);
        }
        unlink(outPathStr.c_str());
        [readHandle cleanup];
        if (tmpPathCleanup) {
          [[NSFileManager defaultManager] removeItemAtPath:tmpPathCleanup error:nil];
        }
        {
          std::lock_guard<std::mutex> lk(g_pa_decodeCancelMutex);
          g_pa_decodeCancelFlags.erase(opId);
        }
        std::string msg = e.what();
        NSString *nsMsg = [NSString stringWithUTF8String:msg.c_str()];
        dispatch_async(dispatch_get_main_queue(), ^{
          reject(@"DECODE_INTERNAL_ERROR", nsMsg, nil);
        });
      } catch (...) {
        if (outFile) {
          fclose(outFile);
        }
        unlink(outPathStr.c_str());
        [readHandle cleanup];
        if (tmpPathCleanup) {
          [[NSFileManager defaultManager] removeItemAtPath:tmpPathCleanup error:nil];
        }
        {
          std::lock_guard<std::mutex> lk(g_pa_decodeCancelMutex);
          g_pa_decodeCancelFlags.erase(opId);
        }
        dispatch_async(dispatch_get_main_queue(), ^{
          reject(@"DECODE_INTERNAL_ERROR", @"Unknown error during file decode", nil);
        });
      }
    }
  });
}

// ---- Duration probe (container metadata only, no decode) ----
- (void)probeAudioFileDuration:(NSDictionary *)source
                       resolve:(RCTPromiseResolveBlock)resolve
                        reject:(RCTPromiseRejectBlock)reject
{
  if (!source || [source count] == 0) {
    reject(kPAErrInvalidArgument, @"source is required", nil);
    return;
  }

  NSString *errCode = nil;
  NSString *errMsg = nil;
  FileIOReadHandle *readHandle = [FileIOResolver resolveSource:source error:&errCode message:&errMsg];
  if (!readHandle) {
    reject(errCode ?: kPAErrFileNotFound, errMsg ?: @"Failed to resolve audio source", nil);
    return;
  }

  NSString *sourcePath = nil;
  NSString *tmpPath = nil;
  if (readHandle.isFilePath) {
    sourcePath = readHandle.filePath;
  } else {
    tmpPath = [NSTemporaryDirectory() stringByAppendingPathComponent:
               [NSString stringWithFormat:@"fileio_probe_%@", [[NSUUID UUID] UUIDString]]];
    NSOutputStream *out = [NSOutputStream outputStreamToFileAtPath:tmpPath append:NO];
    [out open];
    [readHandle.stream open];
    uint8_t buf[65536];
    NSInteger bytesRead;
    while ((bytesRead = [readHandle.stream read:buf maxLength:sizeof(buf)]) > 0) {
      [out write:buf maxLength:bytesRead];
    }
    [out close];
    sourcePath = tmpPath;
  }

  std::string path = [sourcePath UTF8String];
  NSString *tmpPathCleanup = tmpPath;

  dispatch_async(dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT, 0), ^{
    @autoreleasepool {
      try {
        auto result = sherpa::probeFileDuration(path.c_str(), -1);
        [readHandle cleanup];
        if (tmpPathCleanup) {
          [[NSFileManager defaultManager] removeItemAtPath:tmpPathCleanup error:nil];
        }

        if (result.durationUs < 0) {
          dispatch_async(dispatch_get_main_queue(), ^{
            reject(@"PROBE_DURATION_UNKNOWN", @"Could not determine duration", nil);
          });
          return;
        }

        dispatch_async(dispatch_get_main_queue(), ^{
          resolve(@{
            @"durationUs": @((double)result.durationUs),
            @"isExact": @(result.isExact),
          });
        });
      } catch (const SoCodedError &e) {
        [readHandle cleanup];
        if (tmpPathCleanup) {
          [[NSFileManager defaultManager] removeItemAtPath:tmpPathCleanup error:nil];
        }
        std::string code = e.code().compare(0, 6, "PROBE_") == 0 ? e.code() : "PROBE_INTERNAL_ERROR";
        std::string message = e.message();
        dispatch_async(dispatch_get_main_queue(), ^{
          reject(SoNSString(code.c_str(), @"PROBE_INTERNAL_ERROR"),
                 SoNSString(message.c_str(), @"Native error"), nil);
        });
      } catch (const std::runtime_error &e) {
        [readHandle cleanup];
        if (tmpPathCleanup) {
          [[NSFileManager defaultManager] removeItemAtPath:tmpPathCleanup error:nil];
        }
        std::string msg = e.what();
        NSString *nsMsg = [NSString stringWithUTF8String:msg.c_str()];
        dispatch_async(dispatch_get_main_queue(), ^{
          reject(@"PROBE_INTERNAL_ERROR", nsMsg, nil);
        });
      } catch (...) {
        [readHandle cleanup];
        if (tmpPathCleanup) {
          [[NSFileManager defaultManager] removeItemAtPath:tmpPathCleanup error:nil];
        }
        dispatch_async(dispatch_get_main_queue(), ^{
          reject(@"PROBE_INTERNAL_ERROR", @"Unknown error during duration probe", nil);
        });
      }
    }
  });
}

// ---- Container format probe (no PCM decode) ----
- (void)probeAudioFileContainer:(NSDictionary *)source
                         resolve:(RCTPromiseResolveBlock)resolve
                          reject:(RCTPromiseRejectBlock)reject
{
  if (!source || [source count] == 0) {
    reject(kPAErrInvalidArgument, @"source is required", nil);
    return;
  }

  NSString *errCode = nil;
  NSString *errMsg = nil;
  FileIOReadHandle *readHandle = [FileIOResolver resolveSource:source error:&errCode message:&errMsg];
  if (!readHandle) {
    reject(errCode ?: kPAErrFileNotFound, errMsg ?: @"Failed to resolve audio source", nil);
    return;
  }

  NSString *displayName = nil;
  if ([source[@"displayName"] isKindOfClass:[NSString class]]) {
    displayName = source[@"displayName"];
  }

  NSString *sourcePath = nil;
  NSString *tmpPath = nil;
  if (readHandle.isFilePath) {
    sourcePath = readHandle.filePath;
  } else {
    NSString *ext = @"";
    if (displayName.length > 0) {
      NSString *candidate = [displayName pathExtension];
      if (candidate.length > 0 && candidate.length <= 8) {
        ext = [NSString stringWithFormat:@".%@", candidate.lowercaseString];
      }
    }
    tmpPath = [NSTemporaryDirectory() stringByAppendingPathComponent:
               [NSString stringWithFormat:@"fileio_probe_%@%@", [[NSUUID UUID] UUIDString], ext]];
    NSOutputStream *out = [NSOutputStream outputStreamToFileAtPath:tmpPath append:NO];
    [out open];
    [readHandle.stream open];
    uint8_t buf[65536];
    NSInteger bytesRead;
    while ((bytesRead = [readHandle.stream read:buf maxLength:sizeof(buf)]) > 0) {
      [out write:buf maxLength:bytesRead];
    }
    [out close];
    sourcePath = tmpPath;
  }

  NSString *pathHint = displayName.length > 0 ? displayName : sourcePath;
  NSString *probePath = readHandle.isFilePath ? sourcePath : pathHint;
  std::string path = [probePath UTF8String];
  NSString *tmpPathCleanup = tmpPath;

  dispatch_async(dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT, 0), ^{
    @autoreleasepool {
      try {
        auto result = sherpa::probeFileContainer(path.c_str(), -1);
        [readHandle cleanup];
        if (tmpPathCleanup) {
          [[NSFileManager defaultManager] removeItemAtPath:tmpPathCleanup error:nil];
        }

        dispatch_async(dispatch_get_main_queue(), ^{
          resolve(@{
            @"inputFormatName": [NSString stringWithUTF8String:result.inputFormatName.c_str()],
            @"codecName": [NSString stringWithUTF8String:result.codecName.c_str()],
          });
        });
      } catch (const SoCodedError &e) {
        [readHandle cleanup];
        if (tmpPathCleanup) {
          [[NSFileManager defaultManager] removeItemAtPath:tmpPathCleanup error:nil];
        }
        std::string code = e.code().compare(0, 6, "PROBE_") == 0 ? e.code() : "PROBE_INTERNAL_ERROR";
        std::string message = e.message();
        dispatch_async(dispatch_get_main_queue(), ^{
          reject(SoNSString(code.c_str(), @"PROBE_INTERNAL_ERROR"),
                 SoNSString(message.c_str(), @"Native error"), nil);
        });
      } catch (const std::runtime_error &e) {
        [readHandle cleanup];
        if (tmpPathCleanup) {
          [[NSFileManager defaultManager] removeItemAtPath:tmpPathCleanup error:nil];
        }
        std::string msg = e.what();
        NSString *nsMsg = [NSString stringWithUTF8String:msg.c_str()];
        dispatch_async(dispatch_get_main_queue(), ^{
          reject(@"PROBE_INTERNAL_ERROR", nsMsg, nil);
        });
      } catch (...) {
        [readHandle cleanup];
        if (tmpPathCleanup) {
          [[NSFileManager defaultManager] removeItemAtPath:tmpPathCleanup error:nil];
        }
        dispatch_async(dispatch_get_main_queue(), ^{
          reject(@"PROBE_INTERNAL_ERROR", @"Unknown error during container probe", nil);
        });
      }
    }
  });
}

- (void)computeAudioVisualizationProfile:(NSDictionary *)input
                                 options:(NSDictionary *)options
                                 resolve:(RCTPromiseResolveBlock)resolve
                                  reject:(RCTPromiseRejectBlock)reject
{
  if (!input || ![input isKindOfClass:[NSDictionary class]]) {
    reject(@"AUDIO_VISUALIZATION_INVALID_INPUT", @"input object is required", nil);
    return;
  }

  if (!options || ![options isKindOfClass:[NSDictionary class]]) {
    reject(@"AUDIO_VISUALIZATION_INVALID_OPTIONS", @"options object is required", nil);
    return;
  }

  NSString *kind = input[@"kind"];
  if (![kind isKindOfClass:[NSString class]] || kind.length == 0) {
    reject(@"AUDIO_VISUALIZATION_INVALID_INPUT", @"input.kind is required", nil);
    return;
  }

  PaVisualizationOptions parsedOptions;
  NSString *optionsErrCode = nil;
  NSString *optionsErrMsg = nil;
  if (!pa_parseVisualizationOptions(options, parsedOptions, &optionsErrCode, &optionsErrMsg)) {
    reject(optionsErrCode ?: @"AUDIO_VISUALIZATION_INVALID_OPTIONS", optionsErrMsg ?: @"Invalid visualization options", nil);
    return;
  }

  NSDictionary *inputCopy = [input copy];
  NSString *kindCopy = [kind copy];
  __weak SherpaOnnx *weakSelf = self;

  dispatch_async(SherpaAudioDecodeQueue(), ^{
    @autoreleasepool {
      try {
        sherpa::AudioVisualizationProfile profile;

        if ([kindCopy isEqualToString:@"offline"]) {
          NSString *bufferId = inputCopy[@"bufferId"];
          if (![bufferId isKindOfClass:[NSString class]] || bufferId.length == 0) {
            throw SoCodedError("AUDIO_VISUALIZATION_INVALID_INPUT", "offline input requires bufferId");
          }

          std::shared_ptr<PaOfflineEntry> entry;
          {
            std::lock_guard<std::mutex> lock(g_pa_mutex);
            auto it = g_pa_offline.find([bufferId UTF8String]);
            if (it == g_pa_offline.end()) {
              throw SoCodedError("AUDIO_BUFFER_NOT_FOUND", "Offline buffer not found");
            }
            entry = it->second;
          }

          if (entry->sourceModified()) {
            throw SoCodedError("AUDIO_BUFFER_SOURCE_MODIFIED", "The file this audio buffer maps was changed after the buffer was created");
          }
          const float *samples = entry->floatPtr();
          int sampleCount = entry->numSamples();
          profile = pa_computeVisualizationFromSamples(
            samples,
            sampleCount,
            entry->sampleRate,
            parsedOptions,
            weakSelf
          );
        } else if ([kindCopy isEqualToString:@"live"]) {
          NSString *handle = inputCopy[@"handle"];
          if (![handle isKindOfClass:[NSString class]] || handle.length == 0) {
            throw SoCodedError("AUDIO_VISUALIZATION_INVALID_INPUT", "live input requires handle");
          }

          std::shared_ptr<PaLiveEntry> liveEntry;
          {
            std::lock_guard<std::mutex> lock(g_pa_mutex);
            auto it = g_pa_live.find([handle UTF8String]);
            if (it == g_pa_live.end()) {
              if (g_pa_invalidated_live_ids.find([handle UTF8String]) != g_pa_invalidated_live_ids.end()) {
                throw SoCodedError("AUDIO_BUFFER_INVALIDATED", std::string("Live audio buffer ") + [handle UTF8String] + " was moved into an offline buffer and is no longer valid");
              }
              throw SoCodedError("AUDIO_BUFFER_NOT_FOUND", "Live buffer not found");
            }
            liveEntry = it->second;
          }

          if (liveEntry->state != PaLiveEntry::FINISHED) {
            throw SoCodedError("AUDIO_INVALID_STATE", "Live buffer must be finalized before visualization");
          }

          if (liveEntry->hasActiveSpool && liveEntry->spoolFailed) {
            throw SoCodedError("AUDIO_TRANSFER_SPOOL_UNAVAILABLE", "A write to the recording's spool file failed, so the file does not hold the whole recording");
          }
          if (liveEntry->hasActiveSpool && !liveEntry->spoolPath.empty()) {
            profile = pa_computeVisualizationFromFile(
              liveEntry->spoolPath,
              parsedOptions,
              weakSelf);
          } else {
            auto snapshot = liveEntry->snapshotRing();
            profile = pa_computeVisualizationFromSamples(
              snapshot.empty() ? nullptr : snapshot.data(),
              (int)snapshot.size(),
              liveEntry->sampleRate,
              parsedOptions,
              weakSelf
            );
          }
        } else if ([kindCopy isEqualToString:@"file"]) {
          NSDictionary *source = inputCopy[@"source"];
          if (![source isKindOfClass:[NSDictionary class]] || source.count == 0) {
            throw SoCodedError("AUDIO_VISUALIZATION_INVALID_INPUT", "file input requires source");
          }

          NSString *errCode = nil;
          NSString *errMsg = nil;
          FileIOReadHandle *readHandle = nil;
          NSString *tmpPath = nil;

          try {
            readHandle = [FileIOResolver resolveSource:source error:&errCode message:&errMsg];
            if (!readHandle) {
              std::string code = errCode ? [errCode UTF8String] : "AUDIO_FILE_NOT_FOUND";
              std::string message = errMsg ? [errMsg UTF8String] : "Failed to resolve audio source";
              throw SoCodedError(code, message);
            }

            NSString *sourcePath = nil;
            if (readHandle.isFilePath) {
              sourcePath = readHandle.filePath;
            } else {
              tmpPath = [NSTemporaryDirectory() stringByAppendingPathComponent:
                [NSString stringWithFormat:@"fileio_viz_%@", [[NSUUID UUID] UUIDString]]];
              NSOutputStream *out = [NSOutputStream outputStreamToFileAtPath:tmpPath append:NO];
              [out open];
              [readHandle.stream open];

              uint8_t buffer[65536];
              NSInteger bytesRead = 0;
              while ((bytesRead = [readHandle.stream read:buffer maxLength:sizeof(buffer)]) > 0) {
                [out write:buffer maxLength:bytesRead];
              }
              [out close];
              sourcePath = tmpPath;
            }

            std::string path = [sourcePath UTF8String];
            profile = pa_computeVisualizationFromFile(path, parsedOptions, weakSelf);
          } catch (...) {
            if (readHandle) {
              [readHandle cleanup];
            }
            if (tmpPath) {
              [[NSFileManager defaultManager] removeItemAtPath:tmpPath error:nil];
            }
            throw;
          }

          if (readHandle) {
            [readHandle cleanup];
          }
          if (tmpPath) {
            [[NSFileManager defaultManager] removeItemAtPath:tmpPath error:nil];
          }
        } else {
          throw SoCodedError("AUDIO_VISUALIZATION_INVALID_INPUT", "unsupported input kind");
        }

        NSDictionary *result = pa_visualizationProfileToDict(profile);
        dispatch_async(dispatch_get_main_queue(), ^{
          resolve(result);
        });
      } catch (const SoCodedError &e) {
        std::string code = e.code();
        std::string message = e.message();
        bool keep = code.compare(0, 6, "AUDIO_") == 0 || code.compare(0, 7, "DECODE_") == 0;
        std::string nsCode = keep ? code : "AUDIO_VISUALIZATION_INTERNAL_ERROR";
        dispatch_async(dispatch_get_main_queue(), ^{
          reject(SoNSString(nsCode.c_str(), @"AUDIO_VISUALIZATION_INTERNAL_ERROR"),
                 SoNSString(message.c_str(), @"Native error"), nil);
        });
      } catch (const std::runtime_error &e) {
        std::string msg = e.what();
        NSString *nsMsg = [NSString stringWithUTF8String:msg.c_str()];
        dispatch_async(dispatch_get_main_queue(), ^{
          reject(@"AUDIO_VISUALIZATION_INTERNAL_ERROR", nsMsg, nil);
        });
      } catch (...) {
        dispatch_async(dispatch_get_main_queue(), ^{
          reject(@"AUDIO_VISUALIZATION_INTERNAL_ERROR", @"Unknown visualization error", nil);
        });
      }
    }
  });
}

- (void)saveAudioVisualizationProfile:(NSDictionary *)profile
                              persist:(NSDictionary *)persist
                              resolve:(RCTPromiseResolveBlock)resolve
                               reject:(RCTPromiseRejectBlock)reject
{
  if (![profile isKindOfClass:[NSDictionary class]] ||
      ![persist isKindOfClass:[NSDictionary class]]) {
    reject(@"AUDIO_VISUALIZATION_INVALID_OPTIONS", @"profile and persist are required", nil);
    return;
  }

  NSDictionary *destination = persist[@"destination"];
  if (![destination isKindOfClass:[NSDictionary class]]) {
    reject(@"AUDIO_VISUALIZATION_INVALID_OPTIONS", @"persist.destination is required", nil);
    return;
  }

  BOOL overwrite = NO;
  if ([persist[@"overwrite"] isKindOfClass:[NSNumber class]]) {
    overwrite = [persist[@"overwrite"] boolValue];
  }

  BOOL includeFramesExplicit = persist[@"includeFrames"] != nil;
  BOOL includeFramesFlag = includeFramesExplicit
    ? [persist[@"includeFrames"] boolValue]
    : YES;

  dispatch_async(SherpaAudioDecodeQueue(), ^{
    @autoreleasepool {
      try {
        sherpa::AudioVisualizationProfile nativeProfile;
        nativeProfile.sampleRate = [profile[@"sampleRate"] respondsToSelector:@selector(intValue)]
          ? [profile[@"sampleRate"] intValue]
          : 0;
        nativeProfile.durationUs = [profile[@"durationUs"] respondsToSelector:@selector(longLongValue)]
          ? [profile[@"durationUs"] longLongValue]
          : 0;
        nativeProfile.barCount = [profile[@"barCount"] respondsToSelector:@selector(intValue)]
          ? [profile[@"barCount"] intValue]
          : 0;
        nativeProfile.frameCount = [profile[@"frameCount"] respondsToSelector:@selector(intValue)]
          ? [profile[@"frameCount"] intValue]
          : 0;
        nativeProfile.frameDurationUs = [profile[@"frameDurationUs"] respondsToSelector:@selector(doubleValue)]
          ? [profile[@"frameDurationUs"] doubleValue]
          : 0.0;

        if (nativeProfile.barCount <= 0) {
          throw SoCodedError("AUDIO_VISUALIZATION_INVALID_PROFILE", "barCount required");
        }

        NSArray *levels = profile[@"levels"];
        if (![levels isKindOfClass:[NSArray class]] || (int)levels.count < nativeProfile.barCount) {
          throw SoCodedError("AUDIO_VISUALIZATION_INVALID_PROFILE", "levels required");
        }
        nativeProfile.levels.resize(static_cast<size_t>(nativeProfile.barCount));
        for (int i = 0; i < nativeProfile.barCount; ++i) {
          double raw = [levels[i] respondsToSelector:@selector(doubleValue)]
            ? [levels[i] doubleValue]
            : 0.0;
          nativeProfile.levels[static_cast<size_t>(i)] =
            static_cast<float>(std::max(0.0, std::min(1.0, raw)));
        }

        const bool wantFrames = includeFramesFlag && nativeProfile.frameCount > 0;
        if (wantFrames) {
          NSArray *frames = profile[@"frames"];
          const size_t expected =
            static_cast<size_t>(nativeProfile.frameCount) *
            static_cast<size_t>(nativeProfile.barCount);
          if (![frames isKindOfClass:[NSArray class]] || frames.count < expected) {
            throw SoCodedError("AUDIO_VISUALIZATION_INVALID_PROFILE", "frames required when includeFrames");
          }
          nativeProfile.frames.resize(expected);
          for (size_t i = 0; i < expected; ++i) {
            double raw = [frames[i] respondsToSelector:@selector(doubleValue)]
              ? [frames[i] doubleValue]
              : 0.0;
            nativeProfile.frames[i] =
              static_cast<float>(std::max(0.0, std::min(1.0, raw)));
          }
        } else {
          nativeProfile.frameCount = 0;
          nativeProfile.frameDurationUs = 0.0;
          nativeProfile.frames.clear();
        }

        sherpa::AudioVisualizationSidecarEncodeOptions encodeOptions;
        encodeOptions.includeFrames = wantFrames;
        std::string encodeError;
        std::string encodeErrorCode;
        auto bytes = sherpa::encodeAudioVisualizationSidecar(
          nativeProfile, encodeOptions, &encodeError, &encodeErrorCode);
        if (bytes.empty()) {
          throw SoCodedError(
            encodeErrorCode.empty() ? "AUDIO_VISUALIZATION_SIDECAR_ENCODE_FAILED" : encodeErrorCode,
            encodeError.empty() ? "AUDIO_VISUALIZATION_SIDECAR_ENCODE_FAILED" : encodeError);
        }

        NSString *errCode = nil, *errMsg = nil;
        FileIOWriteHandle *wh = [FileIOResolver resolveDestination:destination
                                                         overwrite:overwrite
                                           createParentDirectories:YES
                                                             error:&errCode
                                                           message:&errMsg];
        if (!wh) {
          dispatch_async(dispatch_get_main_queue(), ^{
            reject(errCode ?: @"FILEIO_RESOLVE_FAILED", errMsg ?: @"Failed to resolve destination", nil);
          });
          return;
        }

        NSData *data = [NSData dataWithBytes:bytes.data() length:bytes.size()];
        if (wh.isFilePath) {
          NSError *writeErr = nil;
          if (![data writeToFile:wh.filePath options:NSDataWritingAtomic error:&writeErr]) {
            [wh cleanup];
            dispatch_async(dispatch_get_main_queue(), ^{
              reject(@"FILEIO_WRITE_FAILED",
                     writeErr.localizedDescription ?: @"Write failed",
                     writeErr);
            });
            return;
          }
        } else {
          [wh cleanup];
          dispatch_async(dispatch_get_main_queue(), ^{
            reject(@"FILEIO_UNSUPPORTED_ON_PLATFORM",
                   @"Non-path FileDestination is not supported for visualization sidecars on iOS",
                   nil);
          });
          return;
        }

        NSString *outputPath = wh.resultPath ?: wh.filePath;
        [wh cleanup];

        NSDictionary *result = @{
          @"format": @"sherpa_viz_v1",
          @"kind": @"spectrum_bars",
          @"barCount": @(nativeProfile.barCount),
          @"durationUs": @(nativeProfile.durationUs),
          @"sampleRate": @(nativeProfile.sampleRate),
          @"hasFrames": @(wantFrames),
          @"output": @{
            @"outputKind": @"fs",
            @"outputPath": outputPath ?: @"",
          },
        };
        dispatch_async(dispatch_get_main_queue(), ^{
          resolve(result);
        });
      } catch (const SoCodedError &e) {
        std::string code = e.code();
        std::string message = e.message();
        bool keep = code.compare(0, 20, "AUDIO_VISUALIZATION_") == 0 || code.compare(0, 7, "FILEIO_") == 0;
        std::string nsCode = keep ? code : "AUDIO_VISUALIZATION_INTERNAL_ERROR";
        dispatch_async(dispatch_get_main_queue(), ^{
          reject(SoNSString(nsCode.c_str(), @"AUDIO_VISUALIZATION_INTERNAL_ERROR"),
                 SoNSString(message.c_str(), @"Native error"), nil);
        });
      } catch (const std::runtime_error &e) {
        std::string msg = e.what();
        NSString *nsMsg = [NSString stringWithUTF8String:msg.c_str()];
        dispatch_async(dispatch_get_main_queue(), ^{
          reject(@"AUDIO_VISUALIZATION_INTERNAL_ERROR", nsMsg, nil);
        });
      } catch (...) {
        dispatch_async(dispatch_get_main_queue(), ^{
          reject(@"AUDIO_VISUALIZATION_INTERNAL_ERROR", @"Unknown sidecar save error", nil);
        });
      }
    }
  });
}

- (void)loadAudioVisualizationProfile:(NSDictionary *)source
                              options:(NSDictionary *)options
                              resolve:(RCTPromiseResolveBlock)resolve
                               reject:(RCTPromiseRejectBlock)reject
{
  if (![source isKindOfClass:[NSDictionary class]]) {
    reject(@"AUDIO_VISUALIZATION_INVALID_INPUT", @"source is required", nil);
    return;
  }

  NSDictionary *resolvedSource = source;
  if ([source[@"kind"] isKindOfClass:[NSString class]] &&
      [source[@"kind"] isEqualToString:@"file"] &&
      [source[@"source"] isKindOfClass:[NSDictionary class]]) {
    resolvedSource = source[@"source"];
  }

  BOOL strict = YES;
  if ([options isKindOfClass:[NSDictionary class]] &&
      [options[@"strict"] isKindOfClass:[NSNumber class]]) {
    strict = [options[@"strict"] boolValue];
  }

  dispatch_async(SherpaAudioDecodeQueue(), ^{
    @autoreleasepool {
      NSString *errCode = nil, *errMsg = nil;
      FileIOReadHandle *rh = [FileIOResolver resolveSource:resolvedSource
                                                     error:&errCode
                                                   message:&errMsg];
      if (!rh) {
        dispatch_async(dispatch_get_main_queue(), ^{
          reject(errCode ?: @"FILEIO_RESOLVE_FAILED", errMsg ?: @"Failed to resolve source", nil);
        });
        return;
      }

      NSData *data = nil;
      @try {
        if (rh.isFilePath) {
          data = [NSData dataWithContentsOfFile:rh.filePath];
        } else if (rh.stream != nil) {
          [rh.stream open];
          NSMutableData *buffer = [NSMutableData data];
          uint8_t chunk[65536];
          NSInteger bytesRead = 0;
          while ((bytesRead = [rh.stream read:chunk maxLength:sizeof(chunk)]) > 0) {
            [buffer appendBytes:chunk length:bytesRead];
          }
          data = buffer;
        }
      } @finally {
        [rh cleanup];
      }

      if (data == nil || data.length == 0) {
        dispatch_async(dispatch_get_main_queue(), ^{
          reject(@"AUDIO_VISUALIZATION_SIDECAR_INVALID", @"empty payload", nil);
        });
        return;
      }

      try {
        sherpa::AudioVisualizationProfile profile;
        std::string decodeError;
        std::string decodeErrorCode;
        if (!sherpa::decodeAudioVisualizationSidecar(
              static_cast<const uint8_t *>(data.bytes),
              static_cast<size_t>(data.length),
              strict,
              &profile,
              &decodeError,
              &decodeErrorCode)) {
          throw SoCodedError(
            decodeErrorCode.empty() ? "AUDIO_VISUALIZATION_SIDECAR_INVALID" : decodeErrorCode,
            decodeError.empty() ? "AUDIO_VISUALIZATION_SIDECAR_INVALID" : decodeError);
        }

        NSDictionary *result = pa_visualizationProfileToDict(profile);
        dispatch_async(dispatch_get_main_queue(), ^{
          resolve(result);
        });
      } catch (const SoCodedError &e) {
        std::string code = e.code();
        std::string message = e.message();
        bool keep = code.compare(0, 20, "AUDIO_VISUALIZATION_") == 0 || code.compare(0, 7, "FILEIO_") == 0;
        std::string nsCode = keep ? code : "AUDIO_VISUALIZATION_INTERNAL_ERROR";
        dispatch_async(dispatch_get_main_queue(), ^{
          reject(SoNSString(nsCode.c_str(), @"AUDIO_VISUALIZATION_INTERNAL_ERROR"),
                 SoNSString(message.c_str(), @"Native error"), nil);
        });
      } catch (const std::runtime_error &e) {
        std::string msg = e.what();
        NSString *nsMsg = [NSString stringWithUTF8String:msg.c_str()];
        dispatch_async(dispatch_get_main_queue(), ^{
          reject(@"AUDIO_VISUALIZATION_INTERNAL_ERROR", nsMsg, nil);
        });
      } catch (...) {
        dispatch_async(dispatch_get_main_queue(), ^{
          reject(@"AUDIO_VISUALIZATION_INTERNAL_ERROR", @"Unknown sidecar load error", nil);
        });
      }
    }
  });
}

// ---- Offline: from live ----
- (void)createOfflineAudioBufferFromLive:(NSString *)liveBufferId
                                 options:(NSDictionary *)options
                                 resolve:(RCTPromiseResolveBlock)resolve
                                  reject:(RCTPromiseRejectBlock)reject
{
  dispatch_async(SherpaOnnxInstanceQueue(@"liveAudioCapture", @""), ^{
  @try {
    std::string liveId = [liveBufferId UTF8String];
    std::shared_ptr<PaLiveEntry> live;
    {
      std::lock_guard<std::mutex> lock(g_pa_mutex);
      auto it = g_pa_live.find(liveId);
      if (it == g_pa_live.end()) {
        if (g_pa_invalidated_live_ids.find(liveId) != g_pa_invalidated_live_ids.end()) {
          reject(kPAErrBufferInvalidated, [NSString stringWithFormat:@"Live audio buffer %@ was moved into an offline buffer and is no longer valid", liveBufferId], nil);
        } else {
          reject(kPAErrBufferNotFound, @"Live buffer not found", nil);
        }
        return;
      }
      live = it->second;
    }

    NSString *modeObj = options[@"mode"];
    std::string modeStr = (modeObj != nil && [modeObj isKindOfClass:[NSString class]] && modeObj.length > 0)
      ? [modeObj UTF8String]
      : "fullIfSpooled";
    if (modeStr != "fullIfSpooled" && modeStr != "windowSnapshot") {
      reject(kPAErrInvalidArgument, @"Unknown mode. Use 'fullIfSpooled' or 'windowSnapshot'.", nil);
      return;
    }

    int effectiveTarget = pa_resolveEffectiveTargetSampleRateHz(options, live->sampleRate);

    // fullIfSpooled always moves (same shared C++ move as Android): the spool is read in place
    // (adopted when the rate is kept), the new buffer is built first and only then the live id
    // is invalidated and its storage freed, so a failure keeps the recording. No duplication.
    // Perf keep: docs/internal/audiobuffer/performance/audiobuffer-perf-plan.md (C #9).
    if (modeStr == "fullIfSpooled") {
      std::string offlineId, errCode, errMsg;
      bool moved = false;
      try {
        moved = pa_move_live_to_offline_resampled(liveId, effectiveTarget, &offlineId, &errCode,
                                                  &errMsg);
      } catch (const std::exception &e) {
        errCode = "AUDIO_INTERNAL_ERROR";
        errMsg = e.what();
      }
      if (!moved) {
        NSString *nsCode = errCode.empty() ? kPAErrInternalError
                                           : [NSString stringWithUTF8String:errCode.c_str()];
        NSString *nsMsg = errMsg.empty() ? @"Failed to create offline buffer from live"
                                         : [NSString stringWithUTF8String:errMsg.c_str()];
        reject(nsCode, nsMsg, nil);
        return;
      }
      auto transferred = pa_get_offline_entry(offlineId);
      if (!transferred) {
        reject(kPAErrInternalError, @"Offline missing after transfer", nil);
        return;
      }
      resolve(transferred->toDict());
      return;
    }

    std::string bufferId = pa_generate_id("off");
    std::shared_ptr<PaOfflineEntry> entry;

    if (effectiveTarget == live->sampleRate) {
      // windowSnapshot — keep live registered.
      auto snapshot = live->snapshotRing();
      entry = pa_create_entry_with_threshold(bufferId, live->sampleRate, live->channelCount, snapshot);
    } else if (live->totalSamplesWritten <= 0) {
      // An empty ring gives an empty buffer at the new rate (same as the move and Android).
      std::vector<float> none;
      entry = pa_create_entry_with_threshold(bufferId, effectiveTarget, live->channelCount, none);
    } else {
      if (live->channelCount != 1) {
        reject(kPAErrInvalidArgument, @"Resampling live→offline requires mono (channelCount=1)", nil);
        return;
      }
      std::vector<float> pcm = live->snapshotRing();
      std::vector<float> resampled;
      std::string resampleErr;
      if (!pa_resample_mono(pcm.data(), pcm.size(), live->sampleRate, effectiveTarget,
                            &resampled, &resampleErr) ||
          resampled.empty()) {
        reject(kPAErrInvalidArgument,
               [NSString stringWithFormat:@"Resample live→offline failed: %s",
                                          resampleErr.c_str()],
               nil);
        return;
      }
      entry = pa_create_entry_with_threshold(bufferId, effectiveTarget, 1, resampled);
    }

    if (!entry) {
      reject(kPAErrInternalError, @"Failed to create offline buffer from live", nil);
      return;
    }

    {
      std::lock_guard<std::mutex> lock(g_pa_mutex);
      g_pa_offline[bufferId] = entry;
    }
    resolve(entry->toDict());
  } @catch (NSException *e) {
    if ([e.name isEqualToString:@"InvalidArgument"]) {
      reject(kPAErrInvalidArgument, e.reason, nil);
    } else {
      reject(kPAErrInternalError, e.reason, nil);
    }
  }
  });
}

// ---- Offline: from offline ----
- (void)createOfflineAudioBufferFromOffline:(NSString *)offlineBufferId
                                    options:(NSDictionary *)options
                                    resolve:(RCTPromiseResolveBlock)resolve
                                     reject:(RCTPromiseRejectBlock)reject
{
  dispatch_async(SherpaOnnxInstanceQueue(@"audioBufferCopy", offlineBufferId), ^{
  @try {
    std::string sourceId = [offlineBufferId UTF8String];
    std::shared_ptr<PaOfflineEntry> source;
    {
      std::lock_guard<std::mutex> lock(g_pa_mutex);
      auto it = g_pa_offline.find(sourceId);
      if (it == g_pa_offline.end()) {
        reject(kPAErrBufferNotFound, @"Offline buffer not found", nil);
        return;
      }
      source = it->second;
    }

    int effectiveTarget = pa_resolveEffectiveTargetSampleRateHz(options, source->sampleRate);
    if (effectiveTarget != source->sampleRate && source->channelCount != 1) {
      reject(kPAErrInvalidArgument, @"Resampling offline→offline requires mono (channelCount=1)", nil);
      return;
    }
    int64_t startFrame = 0;
    int64_t endFrame = -1;
    if ([options[@"fromUs"] respondsToSelector:@selector(doubleValue)]) {
      startFrame = llround([options[@"fromUs"] doubleValue] * source->sampleRate / 1000000.0);
    }
    if ([options[@"toUs"] respondsToSelector:@selector(doubleValue)]) {
      endFrame = llround([options[@"toUs"] doubleValue] * source->sampleRate / 1000000.0);
    }
    const bool fullRange = startFrame <= 0 && endFrame < 0;

    // A range, or a new rate: shared C++ copy reading the source in place,
    // band-limited resample (libswresample) when FFmpeg is linked.
    if (!fullRange || effectiveTarget != source->sampleRate) {
      std::string offlineId, errCode, errMsg;
      if (!pa_create_offline_from_offline_range(sourceId, startFrame, endFrame, effectiveTarget,
                                                &offlineId, &errCode, &errMsg)) {
        NSString *nsCode = errCode.empty() ? kPAErrInternalError
                                           : [NSString stringWithUTF8String:errCode.c_str()];
        reject(nsCode, [NSString stringWithUTF8String:errMsg.c_str()], nil);
        return;
      }
      auto created = pa_get_offline_entry(offlineId);
      if (!created) {
        reject(kPAErrInternalError, @"Offline missing after range copy", nil);
        return;
      }
      resolve(created->toDict());
      return;
    }

    // Same rate, whole buffer: one PCM copy via floatPtr (not readAllSamples + recreate).
    // Perf keep: docs/internal/audiobuffer/performance/audiobuffer-perf-plan.md (C #16).
    std::string offlineId, errCode, errMsg;
    if (!pa_clone_offline(sourceId, &offlineId, &errCode, &errMsg)) {
      NSString *nsCode = errCode.empty() ? kPAErrInternalError
                                         : [NSString stringWithUTF8String:errCode.c_str()];
      NSString *nsMsg = errMsg.empty() ? @"Failed to create offline buffer from offline"
                                       : [NSString stringWithUTF8String:errMsg.c_str()];
      reject(nsCode, nsMsg, nil);
      return;
    }
    auto cloned = pa_get_offline_entry(offlineId);
    if (!cloned) {
      reject(kPAErrInternalError, @"Offline missing after clone", nil);
      return;
    }
    resolve(cloned->toDict());
  } @catch (NSException *e) {
    if ([e.name isEqualToString:@"InvalidArgument"]) {
      reject(kPAErrInvalidArgument, e.reason, nil);
    } else {
      reject(kPAErrInternalError, e.reason, nil);
    }
  }
  });
}

// ---- Offline: difference of two offline buffers ----
- (void)createOfflineAudioBufferFromDifference:(NSString *)mixBufferId
                                  partBufferId:(NSString *)partBufferId
                                       options:(NSDictionary *)options
                                       resolve:(RCTPromiseResolveBlock)resolve
                                        reject:(RCTPromiseRejectBlock)reject
{
  dispatch_async(SherpaOnnxInstanceQueue(@"audioBufferCopy", mixBufferId), ^{
  @try {
    float gain = 1.0f;
    id rawGain = options[@"gain"];
    if ([rawGain isKindOfClass:[NSNumber class]]) {
      gain = [rawGain floatValue];
    }
    std::string offlineId, errCode, errMsg;
    if (!pa_create_offline_from_difference(std::string([mixBufferId UTF8String] ?: ""),
                                           std::string([partBufferId UTF8String] ?: ""), gain,
                                           &offlineId, &errCode, &errMsg)) {
      NSString *nsCode = errCode.empty() ? kPAErrInternalError
                                         : [NSString stringWithUTF8String:errCode.c_str()];
      NSString *nsMsg = errMsg.empty() ? @"Failed to create offline buffer from difference"
                                       : [NSString stringWithUTF8String:errMsg.c_str()];
      reject(nsCode, nsMsg, nil);
      return;
    }
    auto entry = pa_get_offline_entry(offlineId);
    if (!entry) {
      reject(kPAErrInternalError, @"Offline missing after difference", nil);
      return;
    }
    resolve(entry->toDict());
  } @catch (NSException *e) {
    reject(kPAErrInternalError, e.reason, nil);
  }
  });
}

- (void)transferOfflineAudioBufferFromLive:(NSString *)liveBufferId
                                      mode:(NSString *)mode
                                   resolve:(RCTPromiseResolveBlock)resolve
                                    reject:(RCTPromiseRejectBlock)reject
{
  dispatch_async(SherpaOnnxInstanceQueue(@"liveAudioCapture", @""), ^{
  @try {
    std::string liveId = [liveBufferId UTF8String];
    std::string modeStr = mode ? [mode UTF8String] : "fullIfSpooled";
    if (modeStr != "fullIfSpooled") {
      reject(kPAErrInvalidArgument, @"Unsupported transfer mode. Use 'fullIfSpooled'.", nil);
      return;
    }

    // The same shared move as createOfflineAudioBufferFromLive 'fullIfSpooled' (Android too):
    // a transfer keeps the live rate.
    std::string offlineId, errCode, errMsg;
    bool moved = false;
    try {
      moved = pa_move_live_to_offline_resampled(liveId, 0, &offlineId, &errCode, &errMsg);
    } catch (const std::exception &e) {
      errCode = "AUDIO_INTERNAL_ERROR";
      errMsg = e.what();
    }
    if (!moved) {
      NSString *nsCode = errCode.empty() ? kPAErrInternalError
                                         : [NSString stringWithUTF8String:errCode.c_str()];
      NSString *nsMsg = errMsg.empty() ? @"Failed to transfer live buffer to offline buffer"
                                       : [NSString stringWithUTF8String:errMsg.c_str()];
      reject(nsCode, nsMsg, nil);
      return;
    }
    auto entry = pa_get_offline_entry(offlineId);
    if (!entry) {
      reject(kPAErrInternalError, @"Offline missing after transfer", nil);
      return;
    }
    resolve(entry->toDict());
  } @catch (NSException *e) {
    reject(kPAErrInternalError, e.reason, nil);
  }
  });
}

- (void)populateOfflineAudioBufferIfEmpty:(NSString *)targetBufferId
                             sourceBufferId:(NSString *)sourceBufferId
                                    options:(NSDictionary *)options
                                    resolve:(RCTPromiseResolveBlock)resolve
                                     reject:(RCTPromiseRejectBlock)reject
{
  (void)options;
  @try {
    if (targetBufferId == nil || [targetBufferId length] == 0) {
      reject(kPAErrInvalidArgument, @"targetBufferId is required", nil);
      return;
    }
    if (sourceBufferId == nil || [sourceBufferId length] == 0) {
      reject(kPAErrInvalidArgument, @"sourceBufferId is required", nil);
      return;
    }

    std::string targetId = [targetBufferId UTF8String] ?: "";
    std::string sourceId = [sourceBufferId UTF8String] ?: "";
    std::string errCode;
    std::string errMsg;
    if (!pa_populate_offline_from_source_if_empty(targetId, sourceId, &errCode, &errMsg)) {
      NSString *message = [NSString stringWithUTF8String:errMsg.c_str()] ?: @"Failed to populate offline audio buffer";
      if (errCode == "AUDIO_BUFFER_NOT_FOUND") {
        reject(kPAErrBufferNotFound, message, nil);
        return;
      }
      if (errCode == "AUDIO_INVALID_STATE") {
        reject(kPAErrInvalidState, message, nil);
        return;
      }
      if (errCode == "AUDIO_INVALID_ARGUMENT") {
        reject(kPAErrInvalidArgument, message, nil);
        return;
      }
      reject(kPAErrInternalError, message, nil);
      return;
    }

    resolve(nil);
  } @catch (NSException *e) {
    reject(kPAErrInternalError, e.reason, nil);
  }
}

// ---- Live: create ----
- (void)createEmptyLiveAudioBuffer:(JS::NativeSherpaOnnx::SpecCreateEmptyLiveAudioBufferOptions &)options
                      resolve:(RCTPromiseResolveBlock)resolve
                       reject:(RCTPromiseRejectBlock)reject
{
  @try {
    int sr = (int)options.sampleRate();
    if (sr <= 0) { sr = 16000; }
    int ch = options.channelCount().has_value() ? (int)options.channelCount().value() : 1;
    if (ch != 1) { reject(kPAErrInvalidArgument, @"Only mono (channelCount=1) is supported", nil); return; }
    // Capacities cross in ms (policy); the ring is sized in seconds internally.
    double ringSec = (options.ringMs().has_value() ? options.ringMs().value() : 60000.0) / 1000.0;
    if (ringSec <= 0) { reject(kPAErrInvalidArgument, @"ringMs must be > 0", nil); return; }

    // Parse retention options
    NSString *retentionModeNS = options.retentionMode();
    std::string retentionMode = retentionModeNS ? [retentionModeNS UTF8String] : "auto";
    NSString *retentionPathNS = options.retentionPath();
    std::string retentionPath = retentionPathNS ? [retentionPathNS UTF8String] : "";
    double retentionMs = options.retentionMs().has_value() ? options.retentionMs().value() : 0.0;

    std::string spoolPath;
    bool isTemporary = false;
    // 0: the spool keeps the whole session; > 0: the newest seconds (PaLiveEntry enforces it).
    double spoolMaxSeconds = 0;
    auto validCap = [](double v) { return std::isfinite(v) && v > 0; };

    if (retentionMode == "none") {
      // No spool
      spoolPath = "";
    } else if (retentionMode == "auto" || retentionMode == "session" || retentionMode == "maxDuration") {
      if (retentionMode == "maxDuration") {
        if (!validCap(retentionMs)) {
          reject(kPAErrInvalidArgument, @"retention.mode 'maxDuration' requires a finite maxMs > 0", nil);
          return;
        }
        spoolMaxSeconds = retentionMs / 1000.0;
      }
      // 'auto' and 'session' keep the whole session.
      if (!retentionPath.empty()) {
        spoolPath = retentionPath;
      } else {
        NSString *tmpDir = NSTemporaryDirectory();
        NSString *tmpFile = [NSString stringWithFormat:@"live_spool_%@.wav", [[NSUUID UUID] UUIDString]];
        spoolPath = [[tmpDir stringByAppendingPathComponent:tmpFile] UTF8String];
      }
      // Only a spool path the SDK chose is deleted on release; a caller's path is kept.
      isTemporary = retentionPath.empty();
    } else if (retentionMode == "path") {
      spoolPath = retentionPath;
      // An SDK-internal accumulator owns its path: deleted on release, adopted by a move.
      isTemporary = options.retentionTemporary().has_value() && options.retentionTemporary().value();
      NSString *retentionTrimNS = options.retentionTrim();
      std::string retentionTrim = retentionTrimNS ? [retentionTrimNS UTF8String] : "session";
      if (retentionTrim == "maxDuration") {
        double trimMaxMs = options.retentionTrimMaxMs().has_value() ? options.retentionTrimMaxMs().value() : 0.0;
        if (!validCap(trimMaxMs)) {
          reject(kPAErrInvalidArgument, @"retention.trim.maxMs must be a finite number > 0", nil);
          return;
        }
        spoolMaxSeconds = trimMaxMs / 1000.0;
      } else if (retentionTrim != "auto" && retentionTrim != "session") {
        reject(kPAErrInvalidArgument, @"retention.trim must be 'auto', 'session', or {maxMs}", nil);
        return;
      }
    } else {
      reject(kPAErrInvalidArgument, [NSString stringWithFormat:@"Unknown retentionMode '%@'", retentionModeNS ?: @"(null)"], nil);
      return;
    }

    bool emitAppendedEvents = options.emitAppendedEvents().has_value() ? options.emitAppendedEvents().value() : false;
    int appendEventMinIntervalMs = options.appendEventMinIntervalMs().has_value()
      ? std::max(0, (int)options.appendEventMinIntervalMs().value())
      : 0;

    std::string bufferId = pa_generate_id("live");
    NSString *liveBufferId = [NSString stringWithUTF8String:bufferId.c_str()];
    __weak SherpaOnnx *weakSelf = self;

    auto onFramesAppended = [weakSelf, liveBufferId, sr](
      const PaLiveFramesAppendedPayload &event
    ) {
      SherpaOnnx *module = weakSelf;
      if (!module) return;

      NSMutableDictionary *payload = [NSMutableDictionary dictionary];
      payload[@"liveBufferId"] = liveBufferId ?: @"";
      payload[@"appendKind"] = [NSString stringWithUTF8String:pa_live_append_kind_wire(event.appendKind)];
      if (event.appendKind == PaLiveAppendKind::Ingress) {
        payload[@"ingressSource"] = [NSString stringWithUTF8String:pa_live_ingress_wire(event.ingressSource)];
      } else if (event.appendKind == PaLiveAppendKind::Pipeline) {
        payload[@"pipelineWriter"] = [NSString stringWithUTF8String:pa_live_pipeline_writer_wire(event.pipelineWriter)];
      }
      payload[@"sampleRate"] = @(sr);
      payload[@"frameCount"] = @(event.frameCount);
      payload[@"totalSamplesWritten"] = @((double)event.totalSamplesWritten);

      dispatch_async(dispatch_get_main_queue(), ^{
        [module sendEventWithName:@"pipelineLiveAudioChunk" body:payload];
      });
    };

    auto entry = std::make_shared<PaLiveEntry>(
      bufferId,
      sr,
      ch,
      ringSec,
      spoolPath,
      emitAppendedEvents,
      appendEventMinIntervalMs,
      onFramesAppended
    );
    if (!spoolPath.empty() && !entry->hasActiveSpool) {
      // A spool was asked for and the file cannot be created or its header written (bad
      // path, no permission, no space left): fail instead of recording without the
      // whole-session guarantee. A write that fails later sets spoolFailed.
      reject(kPAErrSpoolUnavailable,
             [NSString stringWithFormat:@"Cannot open the live spool file: %@",
                                        [NSString stringWithUTF8String:spoolPath.c_str()] ?: @""],
             nil);
      return;
    }
    if (isTemporary) {
      entry->isTemporarySpool = true;
    }
    if (entry->hasActiveSpool) {
      entry->setSpoolMaxSeconds(spoolMaxSeconds);
    }
    {
      std::lock_guard<std::mutex> lock(g_pa_mutex);
      g_pa_live[bufferId] = entry;
    }
    resolve(entry->toDict());
  } @catch (NSException *e) {
    reject(kPAErrInternalError, e.reason, nil);
  }
}

// ---- Live: append offline ----
- (void)appendOfflineToLiveAudioBuffer:(NSString *)liveBufferId
                       offlineBufferId:(NSString *)offlineBufferId
                               resolve:(RCTPromiseResolveBlock)resolve
                                reject:(RCTPromiseRejectBlock)reject
{
  dispatch_async(SherpaOnnxInstanceQueue(@"liveAudioCapture", @""), ^{
  @try {
    std::string liveId = [liveBufferId UTF8String];
    std::string offId = [offlineBufferId UTF8String];
    std::shared_ptr<PaLiveEntry> live;
    std::shared_ptr<PaOfflineEntry> offline;
    {
      std::lock_guard<std::mutex> lock(g_pa_mutex);
      auto lit = g_pa_live.find(liveId);
      if (lit == g_pa_live.end()) {
        if (g_pa_invalidated_live_ids.find(liveId) != g_pa_invalidated_live_ids.end()) {
          reject(kPAErrBufferInvalidated, [NSString stringWithFormat:@"Live audio buffer %@ was moved into an offline buffer and is no longer valid", liveBufferId], nil);
        } else {
          reject(kPAErrBufferNotFound, @"Live buffer not found", nil);
        }
        return;
      }
      live = lit->second;
      auto oit = g_pa_offline.find(offId);
      if (oit == g_pa_offline.end()) { reject(kPAErrBufferNotFound, @"Offline buffer not found", nil); return; }
      offline = oit->second;
    }
    if (live->state != PaLiveEntry::RECORDING) {
      reject(kPAErrBufferNotRecording, @"Live buffer is finalized", nil);
      return;
    }
    // Chunked floatPtr append (no full materialize).
    // Perf keep: docs/internal/audiobuffer/performance/audiobuffer-perf-plan.md (C #16).
    std::string errCode, errMsg;
    if (!pa_append_offline_to_live(liveId, offId, &errCode, &errMsg)) {
      NSString *nsCode = errCode.empty() ? kPAErrInternalError
                                         : [NSString stringWithUTF8String:errCode.c_str()];
      NSString *nsMsg = errMsg.empty() ? @"Failed to append offline to live"
                                       : [NSString stringWithUTF8String:errMsg.c_str()];
      reject(nsCode, nsMsg, nil);
      return;
    }
    resolve(nil);
  } @catch (NSException *e) {
    reject(kPAErrInternalError, e.reason, nil);
  }
  });
}

// ---- Live: finalize ----
- (void)finalizeLiveAudioBuffer:(NSString *)liveBufferId
                        resolve:(RCTPromiseResolveBlock)resolve
                         reject:(RCTPromiseRejectBlock)reject
{
  dispatch_async(SherpaOnnxInstanceQueue(@"liveAudioCapture", @""), ^{
  @try {
    std::string liveId = [liveBufferId UTF8String];
    std::shared_ptr<PaLiveEntry> live;
    {
      std::lock_guard<std::mutex> lock(g_pa_mutex);
      auto it = g_pa_live.find(liveId);
      if (it == g_pa_live.end()) {
        if (g_pa_invalidated_live_ids.find(liveId) != g_pa_invalidated_live_ids.end()) {
          reject(kPAErrBufferInvalidated, [NSString stringWithFormat:@"Live audio buffer %@ was moved into an offline buffer and is no longer valid", liveBufferId], nil);
        } else {
          reject(kPAErrBufferNotFound, @"Live buffer not found", nil);
        }
        return;
      }
      live = it->second;
    }
    live->finalize_();
    resolve(nil);
  } @catch (NSException *e) {
    reject(kPAErrInternalError, e.reason, nil);
  }
  });
}

// ---- Audio save helpers ----

static bool pa_validateSaveParams(const std::string &fmt, int rate,
                                   RCTPromiseRejectBlock reject) {
  static const std::set<std::string> supportedFormats = {"wav","mp3","flac","aac","m4a","opus","webm","mkv","ogg"};
  if (supportedFormats.find(fmt) == supportedFormats.end()) {
    reject(@"AUDIO_SAVE_UNSUPPORTED_FORMAT",
           [NSString stringWithFormat:@"Unsupported format: %s", fmt.c_str()], nil);
    return false;
  }
  if (rate < 0) {
    reject(@"AUDIO_SAVE_INVALID_SAMPLE_RATE", @"outputSampleRateHz must be >= 0", nil);
    return false;
  }
  if (fmt == "mp3" && rate != 0 && rate != 32000 && rate != 44100 && rate != 48000) {
    reject(@"AUDIO_SAVE_INVALID_SAMPLE_RATE",
           [NSString stringWithFormat:@"MP3 sample rate must be 32000, 44100, 48000, or 0. Got: %d", rate], nil);
    return false;
  }
  if ((fmt == "opus" || fmt == "ogg" || fmt == "webm" || fmt == "mkv") &&
      rate != 0 && rate != 8000 && rate != 12000 && rate != 16000 && rate != 24000 && rate != 48000) {
    reject(@"AUDIO_SAVE_INVALID_SAMPLE_RATE",
           [NSString stringWithFormat:@"Opus sample rate must be 8000, 12000, 16000, 24000, 48000, or 0. Got: %d", rate], nil);
    return false;
  }
  return true;
}

/**
 * After a failed encode: removes the output only when the encode created it, replaced it or
 * rewrote it in place (`before` is what the path named when the encode started). A file that was
 * already at the destination and is unchanged (refused or early failure) stays.
 */
static void pa_cleanupOutputFile(NSString *path, const PaOutputSnapshot &before) {
  if (path && pa_output_is_ours(before, std::string([path UTF8String]))) {
    [[NSFileManager defaultManager] removeItemAtPath:path error:nil];
  }
}

struct PaUsRange {
  double fromUs = 0;
  double toUs = 0;
};

struct PaFrameSpan {
  int64_t startFrame = 0;
  int64_t endFrame = 0;
  int64_t length() const { return std::max<int64_t>(0, endFrame - startFrame); }
};

static bool pa_parseUsRanges(NSArray *ranges, std::vector<PaUsRange> *out, NSString **errMsg) {
  out->clear();
  if (ranges == nil || ranges.count == 0) return true;
  for (NSUInteger i = 0; i < ranges.count; ++i) {
    id item = ranges[i];
    if (![item isKindOfClass:[NSDictionary class]]) {
      if (errMsg) {
        *errMsg = @"ranges must be objects with fromUs/toUs";
      }
      return false;
    }
    NSDictionary *map = (NSDictionary *)item;
    double fromUs = [map[@"fromUs"] respondsToSelector:@selector(doubleValue)]
                        ? [map[@"fromUs"] doubleValue]
                        : NAN;
    double toUs = [map[@"toUs"] respondsToSelector:@selector(doubleValue)]
                      ? [map[@"toUs"] doubleValue]
                      : NAN;
    if (!std::isfinite(fromUs) || !std::isfinite(toUs) || toUs <= fromUs) {
      if (errMsg) {
        *errMsg = @"each range requires finite fromUs < toUs (exclusive end)";
      }
      return false;
    }
    out->push_back(PaUsRange{fromUs, toUs});
  }
  return true;
}

static std::vector<PaUsRange> pa_normalizeUsRanges(std::vector<PaUsRange> ranges) {
  if (ranges.empty()) return ranges;
  std::sort(ranges.begin(), ranges.end(), [](const PaUsRange &a, const PaUsRange &b) {
    if (a.fromUs != b.fromUs) return a.fromUs < b.fromUs;
    return a.toUs < b.toUs;
  });
  std::vector<PaUsRange> merged;
  for (const auto &r : ranges) {
    if (merged.empty() || r.fromUs > merged.back().toUs) {
      merged.push_back(r);
    } else if (r.toUs > merged.back().toUs) {
      merged.back().toUs = r.toUs;
    }
  }
  return merged;
}

static int64_t pa_usToFrame(double us, int sampleRate) {
  if (!std::isfinite(us) || sampleRate <= 0) return 0;
  return std::max<int64_t>(0, (int64_t)std::floor(us * (double)sampleRate / 1000000.0));
}

static std::vector<PaFrameSpan> pa_toFrameSpans(
    const std::vector<PaUsRange> &rangesUs, int sampleRate, int64_t totalFrames) {
  std::vector<PaFrameSpan> spans;
  if (rangesUs.empty() || sampleRate <= 0 || totalFrames <= 0) return spans;
  for (const auto &r : rangesUs) {
    int64_t start = std::clamp(pa_usToFrame(r.fromUs, sampleRate), (int64_t)0, totalFrames);
    int64_t end = std::clamp(pa_usToFrame(r.toUs, sampleRate), (int64_t)0, totalFrames);
    if (end > start) spans.push_back(PaFrameSpan{start, end});
  }
  if (spans.empty()) return spans;
  std::sort(spans.begin(), spans.end(), [](const PaFrameSpan &a, const PaFrameSpan &b) {
    if (a.startFrame != b.startFrame) return a.startFrame < b.startFrame;
    return a.endFrame < b.endFrame;
  });
  std::vector<PaFrameSpan> merged;
  for (const auto &s : spans) {
    if (merged.empty() || s.startFrame > merged.back().endFrame) {
      merged.push_back(s);
    } else if (s.endFrame > merged.back().endFrame) {
      merged.back().endFrame = s.endFrame;
    }
  }
  return merged;
}

/**
 * Throttled `audioSaveProgress` for one save. Same rules as Android `AudioSaveProgressReporter`:
 * - report(): an "encode" event when the percent moved by >= 1 or 100 ms passed since the last
 *   event (the first call always emits). Percent is capped at 99 while encoding.
 * - complete(): one final "finalize" event with percent 100, not throttled, sent once.
 * Not thread-safe: one instance per save, used from the thread that runs the encode.
 */
struct PaSaveProgressThrottle {
  using EmitFn = std::function<void(const char *phase, int64_t framesProcessed,
                                    int64_t totalFramesEstimate, int percent)>;

  explicit PaSaveProgressThrottle(EmitFn fn) : emit_(std::move(fn)) {}

  static int percentOf(int64_t frames, int64_t total) {
    if (total <= 0 || frames <= 0) return 0;
    int pct = (int)((double)frames * 100.0 / (double)total);
    return std::clamp(pct, 0, 99);
  }

  void report(int64_t framesProcessed, int64_t totalFramesEstimate) {
    if (completed_ || !emit_) return;
    framesSeen_ = framesProcessed;
    const int pct = percentOf(framesProcessed, totalFramesEstimate);
    const auto now = std::chrono::steady_clock::now();
    if (lastPercent_ >= 0) {
      if (framesProcessed <= lastEmittedFrames_) return;
      const auto sinceLast =
          std::chrono::duration_cast<std::chrono::milliseconds>(now - lastEmit_).count();
      if (pct < lastPercent_ + 1 && sinceLast < kMinIntervalMs) return;
    }
    lastPercent_ = std::max(lastPercent_, pct);
    lastEmit_ = now;
    lastEmittedFrames_ = framesProcessed;
    emit_("encode", framesProcessed, std::max<int64_t>(0, totalFramesEstimate), lastPercent_);
  }

  void complete() {
    if (completed_) return;
    completed_ = true;
    if (emit_) emit_("finalize", framesSeen_, framesSeen_, 100);
  }

 private:
  static constexpr long long kMinIntervalMs = 100;
  EmitFn emit_;
  int lastPercent_ = -1;
  std::chrono::steady_clock::time_point lastEmit_{};
  int64_t lastEmittedFrames_ = -1;
  int64_t framesSeen_ = 0;
  bool completed_ = false;
};

/** Emitter for PaSaveProgressThrottle: sends `audioSaveProgress` on the main queue. */
static PaSaveProgressThrottle::EmitFn pa_makeSaveProgressEmitter(SherpaOnnx *module,
                                                                 NSString *operationId) {
  __weak SherpaOnnx *weakModule = module;
  NSString *opId = [operationId copy];
  return [weakModule, opId](const char *phase, int64_t framesProcessed,
                            int64_t totalFramesEstimate, int percent) {
    NSString *phaseStr = [NSString stringWithUTF8String:phase];
    dispatch_async(dispatch_get_main_queue(), ^{
      SherpaOnnx *strongModule = weakModule;
      if (!strongModule) return;
      [strongModule sendEventWithName:@"audioSaveProgress" body:@{
        @"operationId": opId,
        @"phase": phaseStr,
        @"framesProcessed": @((double)framesProcessed),
        @"totalFramesEstimate": @((double)totalFramesEstimate),
        @"percent": @(percent),
      }];
    });
  };
}

struct PaSaveError {
  std::string code;
  std::string message;
  std::string sourceCode;
};

static PaSaveError pa_saveFail(std::string code, std::string message) {
  PaSaveError err;
  err.code = std::move(code);
  err.message = std::move(message);
  return err;
}

static PaSaveError pa_encodeSessionFail(const sherpa::AudioEncodeSession &session, const std::string &message) {
  const std::string &code = session.lastErrorCode();
  return pa_saveFail(code.empty() ? "AUDIO_SAVE_ENCODE_FAILED" : code, message);
}

static bool pa_isCancelCode(const std::string &code) {
  return code == "AUDIO_SAVE_CANCELLED" || code == "ENCODE_CANCELLED" || code == "DECODE_CANCELLED";
}

static NSString *pa_publicSaveCode(const PaSaveError &err, bool fileSave) {
  const std::string &code = err.code;
  if (pa_isCancelCode(code) || pa_isCancelCode(err.sourceCode)) {
    return @"AUDIO_SAVE_CANCELLED";
  }
  if (code == "AUDIO_SAVE_BUFFER_EMPTY") return @"AUDIO_SAVE_BUFFER_EMPTY";
  if (code == "AUDIO_SAVE_INVALID_RANGE") return @"AUDIO_SAVE_INVALID_RANGE";
  if (code == "AUDIO_FILE_WRITE_FAILED") return @"AUDIO_SAVE_FILE_WRITE_FAILED";
  if (fileSave && code == "AUDIO_SAVE_SOURCE_NOT_FOUND") return @"AUDIO_SAVE_SOURCE_NOT_FOUND";
  return @"AUDIO_SAVE_ENCODE_FAILED";
}

static PaSaveError pa_encodeViaPcm(
    const float *samples, int numSamples, int sampleRate, int channelCount,
    const char *outputPath, const char *format, int outputSampleRateHz,
    int bitrate, int quality, std::atomic<bool> &cancelFlag,
    const std::vector<PaUsRange> &rangesUs = {},
    PaSaveProgressThrottle *progress = nullptr) {
  sherpa::AudioEncodeConfig config{};
  config.outputPath = outputPath;
  config.formatHint = format;
  config.inputSampleRate = sampleRate;
  config.inputChannelCount = channelCount;
  config.outputSampleRateHz = outputSampleRateHz;
  config.bitrate = bitrate;
  config.quality = quality;

  std::string errorOut;
  std::string errorCode;
  int64_t totalFrames = channelCount > 0 ? (numSamples / channelCount) : 0;
  std::vector<PaFrameSpan> spans;
  if (rangesUs.empty()) {
    spans.push_back(PaFrameSpan{0, totalFrames});
  } else {
    spans = pa_toFrameSpans(pa_normalizeUsRanges(rangesUs), sampleRate, totalFrames);
  }
  int64_t selectedFrames = 0;
  for (const auto &s : spans) selectedFrames += s.length();
  if (selectedFrames <= 0) return pa_saveFail("AUDIO_SAVE_BUFFER_EMPTY", "Buffer is empty");

  auto session = sherpa::AudioEncodeSession::create(
      config, (int)selectedFrames, nullptr, cancelFlag, errorOut, errorCode);
  if (!session) {
    return pa_saveFail(errorCode.empty() ? "AUDIO_SAVE_ENCODE_FAILED" : errorCode, errorOut);
  }

  const int chunkFrames = 4096;
  int64_t framesFed = 0;
  for (const auto &span : spans) {
    int64_t at = span.startFrame;
    while (at < span.endFrame) {
      int chunk = (int)std::min<int64_t>(chunkFrames, span.endFrame - at);
      std::string err = session->feedChunk(samples + at * channelCount, chunk);
      if (!err.empty()) return pa_encodeSessionFail(*session, err);
      at += chunk;
      framesFed += chunk;
      if (progress) progress->report(framesFed, selectedFrames);
    }
  }
  std::string finishErr = session->finish();
  if (!finishErr.empty()) return pa_encodeSessionFail(*session, finishErr);
  return {};
}

static PaSaveError pa_encodeViaDecodeFile(
    const char *inputPath, const char *outputPath, const char *format,
    int outputSampleRateHz, int bitrate, int quality,
    std::atomic<bool> &cancelFlag,
    const std::vector<PaUsRange> &rangesUs = {},
    PaSaveProgressThrottle *progress = nullptr) {
  sherpa::AudioDecodeConfig decConfig{};
  decConfig.targetSampleRate = 0; // keep source rate
  decConfig.forceMono = true;
  decConfig.chunkSize = 8192;

  const bool useRanges = !rangesUs.empty();
  std::vector<PaUsRange> normalized = useRanges ? pa_normalizeUsRanges(rangesUs) : std::vector<PaUsRange>{};
  std::vector<float> allSamples;
  std::unique_ptr<sherpa::AudioEncodeSession> session;
  int srcRate = 0;
  int64_t absoluteFrame = 0;
  int64_t fedFrames = 0;
  std::vector<PaFrameSpan> spans;
  int64_t selectedFramesEstimate = 0;  // progress total for the ranges path
  std::string encodeCreateError;
  std::string encodeCreateErrorCode;
  // Set when a failure thrown through the decode callbacks came from the encode side (session
  // create or feed), so it keeps its encode code instead of reading as a source failure.
  bool encodeStageFailed = false;
  auto sumSpans = [](const std::vector<PaFrameSpan> &v) {
    int64_t n = 0;
    for (const auto &s : v) n += s.length();
    return n;
  };

  auto ensureSession = [&](int rate, int64_t selectedEstimate) -> bool {
    if (session) return true;
    srcRate = rate;
    sherpa::AudioEncodeConfig config{};
    config.outputPath = outputPath;
    config.formatHint = format;
    config.inputSampleRate = rate;
    config.inputChannelCount = 1;
    config.outputSampleRateHz = outputSampleRateHz;
    config.bitrate = bitrate;
    config.quality = quality;
    session = sherpa::AudioEncodeSession::create(
        config, (int)selectedEstimate, nullptr, cancelFlag, encodeCreateError, encodeCreateErrorCode);
    return (bool)session;
  };

  auto onChunk = [&](const float *samples, int frameCount) {
    if (!useRanges) {
      allSamples.insert(allSamples.end(), samples, samples + frameCount);
      return;
    }
    if (srcRate <= 0) {
      // Wait for stream info — buffer briefly.
      allSamples.insert(allSamples.end(), samples, samples + frameCount);
      return;
    }
    const int64_t chunkStart = absoluteFrame;
    const int64_t chunkEnd = absoluteFrame + frameCount;
    for (const auto &span : spans) {
      if (span.endFrame <= chunkStart) continue;
      if (span.startFrame >= chunkEnd) break;
      const int64_t from = std::max(span.startFrame, chunkStart);
      const int64_t to = std::min(span.endFrame, chunkEnd);
      const int take = (int)(to - from);
      if (take <= 0) continue;
      if (!ensureSession(srcRate, std::max<int64_t>(1, fedFrames + take))) {
        encodeStageFailed = true;
        throw SoCodedError(
            encodeCreateErrorCode.empty() ? "AUDIO_SAVE_ENCODE_FAILED" : encodeCreateErrorCode,
            encodeCreateError.empty() ? "Failed to create encode session" : encodeCreateError);
      }
      const int localStart = (int)(from - chunkStart);
      std::string err = session->feedChunk(samples + localStart, take);
      if (!err.empty()) {
        encodeStageFailed = true;
        throw SoCodedError(
            session->lastErrorCode().empty() ? "AUDIO_SAVE_ENCODE_FAILED" : session->lastErrorCode(),
            err);
      }
      fedFrames += take;
      if (progress) progress->report(fedFrames, selectedFramesEstimate);
    }
    absoluteFrame = chunkEnd;
  };

  auto onStreamInfo = [&](int sourceSr, int /*sourceCh*/) {
    if (!useRanges || srcRate > 0 || sourceSr <= 0) return;
    srcRate = sourceSr;
    // Clamp with a large upper bound until decode finishes; EOF stops feed early.
    spans = pa_toFrameSpans(normalized, srcRate, (int64_t)1e15);
    if (spans.empty()) {
      throw SoCodedError("AUDIO_SAVE_BUFFER_EMPTY", "Buffer is empty");
    }
    selectedFramesEstimate = sumSpans(spans);
    if (!allSamples.empty()) {
      std::vector<float> pending = std::move(allSamples);
      allSamples.clear();
      absoluteFrame = 0;
      onChunk(pending.data(), (int)pending.size());
    }
  };

  sherpa::AudioDecodeResult decResult;
  try {
    decResult = sherpa::decodeFile(
        inputPath, decConfig, onChunk, nullptr,
        useRanges ? onStreamInfo : sherpa::DecodeStreamInfoCallback{},
        cancelFlag);
  } catch (const SoCodedError &e) {
    PaSaveError fail;
    if (encodeStageFailed || e.code().compare(0, 11, "AUDIO_SAVE_") == 0) {
      fail = pa_saveFail(e.code(), e.message());
    } else {
      fail = pa_saveFail("AUDIO_SAVE_SOURCE_NOT_FOUND", e.message());
    }
    fail.sourceCode = e.code();
    return fail;
  } catch (const std::exception &e) {
    return pa_saveFail("AUDIO_SAVE_SOURCE_NOT_FOUND", e.what());
  }

  if (!useRanges) {
    if (allSamples.empty()) {
      return pa_saveFail("AUDIO_SAVE_SOURCE_NOT_FOUND", "Decoded file is empty");
    }
    int rate = decResult.sourceSampleRate > 0 ? decResult.sourceSampleRate : 16000;
    return pa_encodeViaPcm(allSamples.data(), (int)allSamples.size(), rate, 1,
                           outputPath, format, outputSampleRateHz, bitrate, quality, cancelFlag,
                           {}, progress);
  }

  if (srcRate <= 0) {
    int rate = decResult.sourceSampleRate > 0 ? decResult.sourceSampleRate : 0;
    if (rate <= 0) return pa_saveFail("AUDIO_SAVE_SOURCE_NOT_FOUND", "Missing source sample rate");
    srcRate = rate;
    int64_t totalFrames = decResult.totalFramesDecoded > 0
                              ? decResult.totalFramesDecoded
                              : (int64_t)allSamples.size();
    spans = pa_toFrameSpans(normalized, srcRate, totalFrames);
    if (spans.empty()) return pa_saveFail("AUDIO_SAVE_BUFFER_EMPTY", "Buffer is empty");
    selectedFramesEstimate = sumSpans(spans);
    if (!allSamples.empty()) {
      std::vector<float> pending = std::move(allSamples);
      allSamples.clear();
      absoluteFrame = 0;
      try {
        onChunk(pending.data(), (int)pending.size());
      } catch (const SoCodedError &e) {
        PaSaveError fail = pa_saveFail(e.code(), e.message());
        fail.sourceCode = e.code();
        return fail;
      } catch (const std::exception &e) {
        return pa_saveFail("AUDIO_SAVE_ENCODE_FAILED", e.what());
      }
    }
  }

  if (fedFrames <= 0) return pa_saveFail("AUDIO_SAVE_BUFFER_EMPTY", "Buffer is empty");
  if (!session) return pa_saveFail("AUDIO_SAVE_ENCODE_FAILED", "Encode session was not created");
  std::string finishErr = session->finish();
  if (!finishErr.empty()) return pa_encodeSessionFail(*session, finishErr);
  return {};
}

// ---- Save audio buffer to file ----
// The registry lock (g_pa_mutex) is held only for the lookup. The encode runs on
// SherpaAudioSaveQueue so decode, release and playback calls are not blocked behind it,
// and cancelAudioSave (module thread) can reach a running encode.
- (void)saveAudioBufferToFile:(NSString *)bufferId
                  destination:(NSDictionary *)destination
                       format:(NSString *)format
           outputSampleRateHz:(double)outputSampleRateHz
                      bitrate:(double)bitrate
                      quality:(double)quality
                  operationId:(NSString *)operationId
                       ranges:(NSArray *)ranges
                      resolve:(RCTPromiseResolveBlock)resolve
                       reject:(RCTPromiseRejectBlock)reject
{
  int rate = (int)outputSampleRateHz;
  std::string fmt = [[format lowercaseString] UTF8String];

  if (!pa_validateSaveParams(fmt, rate, reject)) return;

  std::vector<PaUsRange> rangesUs;
  NSString *rangeErr = nil;
  if (!pa_parseUsRanges(ranges, &rangesUs, &rangeErr)) {
    reject(@"AUDIO_SAVE_INVALID_RANGE", rangeErr, nil);
    return;
  }

  // Register cancel flag
  auto cancelFlag = std::make_shared<std::atomic<bool>>(false);
  std::string opId = [operationId UTF8String];
  {
    std::lock_guard<std::mutex> lock(g_pa_saveCancelMutex);
    g_pa_saveCancelFlags[opId] = cancelFlag;
  }

  // Resolve destination
  NSString *errCode = nil, *errMsg = nil;
  // Parent directories are created, as on Android, so an app-relative path in a new folder works.
  FileIOWriteHandle *wh = [FileIOResolver resolveDestination:destination overwrite:YES
                                     createParentDirectories:YES error:&errCode message:&errMsg];
  if (!wh) {
    {
      std::lock_guard<std::mutex> lock(g_pa_saveCancelMutex);
      g_pa_saveCancelFlags.erase(opId);
    }
    reject(errCode, errMsg, nil);
    return;
  }

  NSString *outputPath = wh.filePath;
  NSString *outputKind = @"fs";
  NSString *resultPath = wh.resultPath;

  std::string bid = [bufferId UTF8String];
  std::string outputPathStr = [outputPath UTF8String];

  // Look up the buffer and take what the encode needs. An offline entry is kept by
  // shared_ptr: releasePipelineAudioBuffer only frees its PCM when it holds the last
  // reference, so a release during the encode leaves the samples valid until we finish.
  // A live buffer gives either its spool path (decoded from disk) or the entry itself,
  // held only until its ring has been copied.
  std::shared_ptr<PaOfflineEntry> offline;
  std::shared_ptr<PaLiveEntry> liveForSnapshot;
  std::string spoolPath;
  int liveSampleRate = 0;
  NSString *lookupErrCode = nil;
  NSString *lookupErrMsg = nil;
  {
    std::lock_guard<std::mutex> lock(g_pa_mutex);
    if (bid.rfind("off_", 0) == 0) {
      auto it = g_pa_offline.find(bid);
      if (it == g_pa_offline.end()) {
        lookupErrCode = @"AUDIO_SAVE_BUFFER_NOT_FOUND";
        lookupErrMsg = @"Offline buffer not found";
      } else if (it->second->numSamples() == 0) {
        lookupErrCode = @"AUDIO_SAVE_BUFFER_EMPTY";
        lookupErrMsg = @"Buffer is empty";
      } else if (it->second->sourceModified()) {
        lookupErrCode = kPAErrSourceModified;
        lookupErrMsg = @"The file this audio buffer maps was changed after the buffer was created";
      } else {
        offline = it->second;
      }
    } else if (bid.rfind("live_", 0) == 0) {
      auto it = g_pa_live.find(bid);
      if (it == g_pa_live.end()) {
        if (g_pa_invalidated_live_ids.find(bid) != g_pa_invalidated_live_ids.end()) {
          lookupErrCode = kPAErrBufferInvalidated;
          lookupErrMsg = [NSString stringWithFormat:@"Live audio buffer %s was moved into an offline buffer and is no longer valid", bid.c_str()];
        } else {
          lookupErrCode = @"AUDIO_SAVE_BUFFER_NOT_FOUND";
          lookupErrMsg = @"Live buffer not found";
        }
      } else if (it->second->state != PaLiveEntry::FINISHED) {
        lookupErrCode = @"AUDIO_SAVE_BUFFER_NOT_FINALIZED";
        lookupErrMsg = @"Live buffer must be finalized before saving";
      } else if (it->second->totalSamplesWritten == 0) {
        lookupErrCode = @"AUDIO_SAVE_BUFFER_EMPTY";
        lookupErrMsg = @"Buffer is empty";
      } else if (it->second->hasActiveSpool && it->second->spoolFailed) {
        // The file lacks the end of the recording, and the ring only holds its last window.
        lookupErrCode = @"AUDIO_TRANSFER_SPOOL_UNAVAILABLE";
        lookupErrMsg = @"A write to the recording's spool file failed, so the file does not hold the whole recording";
      } else if (it->second->hasActiveSpool) {
        spoolPath = it->second->spoolPath;
      } else {
        liveForSnapshot = it->second;
        liveSampleRate = it->second->sampleRate;
      }
    } else {
      lookupErrCode = @"AUDIO_SAVE_SOURCE_NOT_FOUND";
      lookupErrMsg = @"Invalid buffer ID prefix: expected off_ or live_";
    }
  }
  if (lookupErrCode) {
    // Nothing was written: a file already at the destination stays.
    [wh cleanup];
    { std::lock_guard<std::mutex> lk(g_pa_saveCancelMutex); g_pa_saveCancelFlags.erase(opId); }
    reject(lookupErrCode, lookupErrMsg, nil);
    return;
  }

  __weak SherpaOnnx *weakSelf = self;
  NSString *opIdNs = [operationId copy];
  const int bitrateKbps = (int)bitrate;
  const int qualityLevel = (int)quality;
  __block std::shared_ptr<PaLiveEntry> liveHold = std::move(liveForSnapshot);

  dispatch_async(SherpaAudioSaveQueue(), ^{
    @autoreleasepool {
      PaSaveProgressThrottle progress(pa_makeSaveProgressEmitter(weakSelf, opIdNs));
      // What the destination names before the encoder opens it (see pa_cleanupOutputFile).
      const PaOutputSnapshot outputBefore = pa_snapshot_output(outputPathStr);
      PaSaveError err;
      try {
        if (offline) {
          err = pa_encodeViaPcm(offline->floatPtr(), offline->numSamples(),
                                offline->sampleRate, offline->channelCount,
                                outputPathStr.c_str(), fmt.c_str(), rate,
                                bitrateKbps, qualityLevel, *cancelFlag, rangesUs, &progress);
        } else if (!spoolPath.empty()) {
          err = pa_encodeViaDecodeFile(spoolPath.c_str(), outputPathStr.c_str(), fmt.c_str(),
                                       rate, bitrateKbps, qualityLevel, *cancelFlag, rangesUs,
                                       &progress);
        } else {
          std::vector<float> snapshot = liveHold->snapshotRing();
          liveHold.reset();
          err = pa_encodeViaPcm(snapshot.data(), (int)snapshot.size(), liveSampleRate, 1,
                                outputPathStr.c_str(), fmt.c_str(), rate,
                                bitrateKbps, qualityLevel, *cancelFlag, rangesUs, &progress);
        }
      } catch (const SoCodedError &e) {
        err = pa_saveFail("AUDIO_SAVE_ENCODE_FAILED", e.message());
        err.sourceCode = e.code();
      } catch (const std::exception &e) {
        err = pa_saveFail("AUDIO_SAVE_ENCODE_FAILED", e.what());
      }
      liveHold.reset();

      {
        std::lock_guard<std::mutex> lk(g_pa_saveCancelMutex);
        g_pa_saveCancelFlags.erase(opId);
      }

      if (!err.code.empty()) {
        // Delete first: cleanup may end the access to a security-scoped destination.
        pa_cleanupOutputFile(outputPath, outputBefore);
        [wh cleanup];
        NSString *nsErr = SoNSString(err.message.c_str(), @"");
        NSString *code = pa_publicSaveCode(err, false);
        dispatch_async(dispatch_get_main_queue(), ^{
          reject(code, nsErr, nil);
        });
        return;
      }

      [wh cleanup];
      // Final 100 % event; it is queued on the main queue before the resolve below.
      progress.complete();
      dispatch_async(dispatch_get_main_queue(), ^{
        resolve(@{ @"outputKind": outputKind, @"outputPath": resultPath });
      });
    }
  });
}

// ---- Save file as audio file (file-to-file, no buffer registry) ----
- (void)saveFileAsAudioFile:(NSDictionary *)source
                destination:(NSDictionary *)destination
                     format:(NSString *)format
         outputSampleRateHz:(double)outputSampleRateHz
                    bitrate:(double)bitrate
                    quality:(double)quality
                operationId:(NSString *)operationId
                     ranges:(NSArray *)ranges
                    resolve:(RCTPromiseResolveBlock)resolve
                     reject:(RCTPromiseRejectBlock)reject
{
  int rate = (int)outputSampleRateHz;
  std::string fmt = [[format lowercaseString] UTF8String];

  if (!pa_validateSaveParams(fmt, rate, reject)) return;

  std::vector<PaUsRange> rangesUs;
  NSString *rangeErr = nil;
  if (!pa_parseUsRanges(ranges, &rangesUs, &rangeErr)) {
    reject(@"AUDIO_SAVE_INVALID_RANGE", rangeErr, nil);
    return;
  }

  // Register cancel flag
  auto cancelFlag = std::make_shared<std::atomic<bool>>(false);
  std::string opId = [operationId UTF8String];
  {
    std::lock_guard<std::mutex> lock(g_pa_saveCancelMutex);
    g_pa_saveCancelFlags[opId] = cancelFlag;
  }

  // Resolve source
  NSString *srcErrCode = nil, *srcErrMsg = nil;
  FileIOReadHandle *rh = [FileIOResolver resolveSource:source error:&srcErrCode message:&srcErrMsg];
  if (!rh) {
    {
      std::lock_guard<std::mutex> lock(g_pa_saveCancelMutex);
      g_pa_saveCancelFlags.erase(opId);
    }
    reject(srcErrCode, srcErrMsg, nil);
    return;
  }
  NSString *inputPath = rh.filePath;

  // Resolve destination
  NSString *dstErrCode = nil, *dstErrMsg = nil;
  // Parent directories are created, as on Android, so an app-relative path in a new folder works.
  FileIOWriteHandle *wh = [FileIOResolver resolveDestination:destination overwrite:YES
                                     createParentDirectories:YES error:&dstErrCode message:&dstErrMsg];
  if (!wh) {
    [rh cleanup];
    {
      std::lock_guard<std::mutex> lock(g_pa_saveCancelMutex);
      g_pa_saveCancelFlags.erase(opId);
    }
    reject(dstErrCode, dstErrMsg, nil);
    return;
  }

  NSString *outputPath = wh.filePath;
  NSString *outputKind = @"fs";
  NSString *resultPath = wh.resultPath;

  std::string inputPathStr = [inputPath UTF8String];
  std::string outputPathStr = [outputPath UTF8String];

  __weak SherpaOnnx *weakSelf = self;
  NSString *opIdNs = [operationId copy];
  const int bitrateKbps = (int)bitrate;
  const int qualityLevel = (int)quality;

  // Decode + encode off the module thread (see saveAudioBufferToFile).
  dispatch_async(SherpaAudioSaveQueue(), ^{
    @autoreleasepool {
      PaSaveProgressThrottle progress(pa_makeSaveProgressEmitter(weakSelf, opIdNs));
      // What the destination names before the encoder opens it (see pa_cleanupOutputFile).
      const PaOutputSnapshot outputBefore = pa_snapshot_output(outputPathStr);
      PaSaveError err;
      try {
        err = pa_encodeViaDecodeFile(inputPathStr.c_str(), outputPathStr.c_str(), fmt.c_str(),
                                     rate, bitrateKbps, qualityLevel, *cancelFlag, rangesUs,
                                     &progress);
      } catch (const SoCodedError &e) {
        err = pa_saveFail("AUDIO_SAVE_ENCODE_FAILED", e.message());
        err.sourceCode = e.code();
      } catch (const std::exception &e) {
        err = pa_saveFail("AUDIO_SAVE_ENCODE_FAILED", e.what());
      }

      {
        std::lock_guard<std::mutex> lk(g_pa_saveCancelMutex);
        g_pa_saveCancelFlags.erase(opId);
      }

      [rh cleanup];

      if (!err.code.empty()) {
        // Delete first: cleanup may end the access to a security-scoped destination.
        pa_cleanupOutputFile(outputPath, outputBefore);
        [wh cleanup];
        NSString *nsErr = SoNSString(err.message.c_str(), @"");
        NSString *code = pa_publicSaveCode(err, true);
        dispatch_async(dispatch_get_main_queue(), ^{
          reject(code, nsErr, nil);
        });
        return;
      }

      [wh cleanup];
      // Final 100 % event; it is queued on the main queue before the resolve below.
      progress.complete();
      dispatch_async(dispatch_get_main_queue(), ^{
        resolve(@{ @"outputKind": outputKind, @"outputPath": resultPath });
      });
    }
  });
}

// ---- Cancel audio save ----
- (void)cancelAudioSave:(NSString *)operationId
                resolve:(RCTPromiseResolveBlock)resolve
                 reject:(RCTPromiseRejectBlock)reject
{
  std::string opId = [operationId UTF8String];
  {
    std::lock_guard<std::mutex> lock(g_pa_saveCancelMutex);
    auto it = g_pa_saveCancelFlags.find(opId);
    if (it != g_pa_saveCancelFlags.end()) {
      it->second->store(true);
    }
  }
  resolve(nil);
}

// ---- Info ----
- (void)getPipelineAudioBufferInfo:(NSString *)bufferId
                           resolve:(RCTPromiseResolveBlock)resolve
                            reject:(RCTPromiseRejectBlock)reject
{
  std::string bid = [bufferId UTF8String];
  std::lock_guard<std::mutex> lock(g_pa_mutex);
  auto offIt = g_pa_offline.find(bid);
  if (offIt != g_pa_offline.end()) {
    resolve(offIt->second->toDict());
    return;
  }
  auto liveIt = g_pa_live.find(bid);
  if (liveIt != g_pa_live.end()) {
    resolve(liveIt->second->toDict());
    return;
  }
  if (g_pa_invalidated_live_ids.find(bid) != g_pa_invalidated_live_ids.end()) {
    reject(kPAErrBufferInvalidated, [NSString stringWithFormat:@"Live audio buffer %@ was moved into an offline buffer and is no longer valid", bufferId], nil);
    return;
  }
  reject(kPAErrBufferNotFound, @"Buffer not found", nil);
}

// ---- Release ----
- (void)releasePipelineAudioBuffer:(NSString *)bufferId
                           resolve:(RCTPromiseResolveBlock)resolve
                            reject:(RCTPromiseRejectBlock)reject
{
  std::string bid = [bufferId UTF8String];
  // Same rule as Android: the id leaves the registry at once, the storage goes with
  // the last holder (a running encode, a sample view, an ingest worker). The invalidated
  // set is not touched: a moved live id keeps answering AUDIO_BUFFER_INVALIDATED after a
  // release (ids are never reused, the set only holds short id strings).
  pa_release_buffer(bid);
  resolve(nil); // idempotent
}

// ---- File Ingest to Live Buffer ----
- (void)startFileIngestToLiveBuffer:(NSString *)liveBufferId
                             source:(NSDictionary *)source
                   targetSampleRateHz:(double)targetSampleRateHz
                           forceMono:(BOOL)forceMono
                        autoFinalize:(BOOL)autoFinalize
                         backpressure:(NSString *)backpressure
                allowDemuxerAutoProbe:(BOOL)allowDemuxerAutoProbe
                         operationId:(NSString *)operationId
                             resolve:(RCTPromiseResolveBlock)resolve
                              reject:(RCTPromiseRejectBlock)reject
{
  std::string liveBufId = [liveBufferId UTF8String];
  std::string opId = [operationId UTF8String];
  std::string backpressureMode = backpressure ? [backpressure UTF8String] : "block";
  if (backpressureMode != "block" && backpressureMode != "none") {
    reject(kPAErrInvalidArgument, @"backpressure must be 'block' or 'none'", nil);
    return;
  }
  const bool useBackpressure = (backpressureMode == "block");
  // Live buffers are mono-only: interleaved multi-channel PCM would corrupt the ring.
  if (!forceMono) {
    reject(kPAErrInvalidArgument, @"forceMono must be true: live buffers are mono-only", nil);
    return;
  }

  // Validate live buffer
  auto liveEntry = pa_get_live_entry(liveBufId);
  if (!liveEntry) {
    if (pa_is_live_invalidated(liveBufId)) {
      reject(kPAErrBufferInvalidated, [NSString stringWithFormat:@"Live audio buffer %@ was moved into an offline buffer and is no longer valid", liveBufferId], nil);
    } else {
      reject(kPAErrBufferNotFound, @"Live buffer not found", nil);
    }
    return;
  }
  if (liveEntry->state != PaLiveEntry::RECORDING) {
    reject(kPAErrBufferNotRecording, @"Live buffer must be in RECORDING state for file ingest", nil);
    return;
  }

  // The ingest decodes straight to the live buffer's rate (0 = that rate): the samples are
  // appended as they come, so any other rate would play at the wrong speed.
  if (targetSampleRateHz != 0.0 && targetSampleRateHz != (double)liveEntry->sampleRate) {
    reject(kPAErrInvalidArgument,
           [NSString stringWithFormat:@"targetSampleRateHz must be omitted or equal the live buffer's sample rate (%d Hz), got %g",
            liveEntry->sampleRate, targetSampleRateHz],
           nil);
    return;
  }

  // Ensure spool is active — create a temporary one if the buffer was created without persistencePath
  if (!liveEntry->hasActiveSpool) {
    NSString *tmpSpoolPath = [NSTemporaryDirectory() stringByAppendingPathComponent:
      [NSString stringWithFormat:@"ingest_spool_%@.wav", [[NSUUID UUID] UUIDString]]];
    liveEntry->enableSpool([tmpSpoolPath UTF8String], true);
    if (!liveEntry->hasActiveSpool) {
      reject(@"AUDIO_SPOOL_CREATE_FAILED", @"Failed to create temporary spool for file ingest", nil);
      return;
    }
  }

  {
    std::lock_guard<std::mutex> lock(g_pa_fileIngestMutex);
    if (!g_pa_ingestingLiveBuffers.insert(liveBufId).second) {
      reject(kPAErrInvalidState,
             [NSString stringWithFormat:@"A file ingest is already running into live buffer %@", liveBufferId],
             nil);
      return;
    }
  }

  // Register cancel flag + ingest status
  auto cancelFlag = std::make_shared<std::atomic<bool>>(false);
  std::string ingestId = pa_generate_id("ingest");
  {
    std::lock_guard<std::mutex> lock(g_pa_decodeCancelMutex);
    g_pa_decodeCancelFlags[opId] = cancelFlag;
  }
  auto status = std::make_shared<PaFileIngestStatus>();
  {
    std::lock_guard<std::mutex> lock(g_pa_fileIngestMutex);
    pa_pruneFinishedIngestsLocked();
    g_pa_fileIngestStatuses[ingestId] = status;
  }

  // Resolve file source
  NSString *errCode = nil, *errMsg = nil;
  FileIOReadHandle *readHandle = [FileIOResolver resolveSource:source error:&errCode message:&errMsg];
  if (!readHandle) {
    {
      std::lock_guard<std::mutex> lock(g_pa_decodeCancelMutex);
      g_pa_decodeCancelFlags.erase(opId);
    }
    {
      std::lock_guard<std::mutex> lock(g_pa_fileIngestMutex);
      g_pa_fileIngestStatuses.erase(ingestId);
      g_pa_ingestingLiveBuffers.erase(liveBufId);
    }
    reject(errCode, errMsg, nil);
    return;
  }

  NSString *sourcePath = nil;
  NSString *tmpPath = nil;
  if (readHandle.isFilePath) {
    sourcePath = readHandle.filePath;
  } else {
    tmpPath = [NSTemporaryDirectory() stringByAppendingPathComponent:
               [NSString stringWithFormat:@"fileio_buf_%@", [[NSUUID UUID] UUIDString]]];
    NSOutputStream *out = [NSOutputStream outputStreamToFileAtPath:tmpPath append:NO];
    [out open];
    [readHandle.stream open];
    uint8_t buf[65536];
    NSInteger bytesRead;
    while ((bytesRead = [readHandle.stream read:buf maxLength:sizeof(buf)]) > 0) {
      [out write:buf maxLength:bytesRead];
    }
    [out close];
    sourcePath = tmpPath;
  }

  // Resolve immediately with ingestId
  resolve(@{@"ingestId": [NSString stringWithUTF8String:ingestId.c_str()]});

  __weak SherpaOnnx *weakSelf = self;
  std::string path = [sourcePath UTF8String];

  dispatch_async(SherpaAudioIngestQueue(), ^{
    int srcSampleRate = 0;
    int srcChannels = 0;
    // The completion event is queued after the ingest slot is free (below): a caller that starts
    // the next ingest into this buffer as soon as it sees the event must not meet the old one.
    void (^completion)(void) = nil;

    try {
      sherpa::AudioDecodeConfig config;
      config.targetSampleRate = liveEntry->sampleRate;  // decode straight to the live buffer's rate
      config.forceMono = forceMono;
      config.chunkSize = 8192;
      config.allowDemuxerAutoProbe = allowDemuxerAutoProbe;

      // The chunk count is frames; the PCM is interleaved (frames * channels floats).
      int outChannels = 1;
      auto onChunk = [&liveEntry, &status, useBackpressure, cancelFlag, &outChannels](const float *samples, int frameCount) {
        if (cancelFlag->load()) return;
        size_t written = 0;
        auto appendResult = liveEntry->tryAppendSamples(
          samples,
          frameCount * outChannels,
          liveEntry->sampleRate,
          PaLiveAppendOrigin::ingress(PaLiveIngressSource::FileIngest),
          useBackpressure,
          // A cancel ends a wait behind a reader that stopped (a paused player).
          cancelFlag.get(),
          &written
        );
        // What went in before an abort, a finalize or a release counts too.
        status->framesIngested += (int64_t)written;
        if (appendResult == PaLiveEntry::AppendResult::APPENDED) return;
        // Finalized, or released / moved while the ingest held it, or cancelled while it
        // waited for room: stop decoding into it.
        cancelFlag->store(true);
      };

      auto onStreamInfo = [&srcSampleRate, &srcChannels, &outChannels, forceMono](int sr, int ch) {
        srcSampleRate = sr;
        srcChannels = ch;
        outChannels = forceMono ? 1 : std::max(ch, 1);
      };

      auto onProgress = [weakSelf, operationId, &srcSampleRate, &srcChannels, &status](
          int64_t framesDecoded, int64_t totalEstimate, int percent) {
        status->totalFramesEstimate = totalEstimate;
        status->percent = percent;
        SherpaOnnx *strongSelf = weakSelf;
        if (!strongSelf) return;
        // Copy now: srcSampleRate/srcChannels live on the decode block's stack
        // (captured by reference), which is gone when the main queue runs this.
        const int sampleRate = srcSampleRate;
        const int channels = srcChannels;
        dispatch_async(dispatch_get_main_queue(), ^{
          [strongSelf sendEventWithName:@"decodeProgress" body:@{
            @"operationId": operationId,
            @"framesDecoded": @((double)framesDecoded),
            @"totalFramesEstimate": @((double)totalEstimate),
            @"percent": @(percent),
            @"sourceSampleRate": @(sampleRate),
            @"sourceChannels": @(channels),
          }];
        });
      };

      auto result = sherpa::decodeFile(path.c_str(), config, onChunk, onProgress, onStreamInfo, *cancelFlag);
      srcSampleRate = result.sourceSampleRate;
      srcChannels = result.sourceChannels;

      if (autoFinalize) {
        liveEntry->finalize_();
      }

      status->isRunning = false;
      status->percent = 100;

      const double doneFrames = (double)status->framesIngested;
      const int doneRate = srcSampleRate;
      const int doneChannels = srcChannels;
      completion = ^{
        SherpaOnnx *strongSelf = weakSelf;
        if (!strongSelf) return;
        dispatch_async(dispatch_get_main_queue(), ^{
          [strongSelf sendEventWithName:@"decodeComplete" body:@{
            @"operationId": operationId,
            @"success": @YES,
            @"totalFramesIngested": @(doneFrames),
            @"sourceSampleRate": @(doneRate),
            @"sourceChannels": @(doneChannels),
            @"autoFinalized": @(autoFinalize),
          }];
        });
      };
    } catch (const SoCodedError &e) {
      std::string msg = e.message();
      status->isRunning = false;
      status->error = msg;

      NSString *nsMsg = [NSString stringWithUTF8String:msg.c_str()];
      NSString *nsCode = e.code().compare(0, 7, "DECODE_") == 0
        ? SoNSString(e.code().c_str(), @"DECODE_INTERNAL_ERROR")
        : @"DECODE_INTERNAL_ERROR";

      completion = ^{
        SherpaOnnx *strongSelf = weakSelf;
        if (!strongSelf) return;
        dispatch_async(dispatch_get_main_queue(), ^{
          [strongSelf sendEventWithName:@"decodeComplete" body:@{
            @"operationId": operationId,
            @"success": @NO,
            @"error": nsMsg,
            @"errorCode": nsCode,
          }];
        });
      };
    } catch (const std::runtime_error &e) {
      std::string msg = e.what();
      status->isRunning = false;
      status->error = msg;

      NSString *nsMsg = [NSString stringWithUTF8String:msg.c_str()];
      NSString *nsCode = @"DECODE_INTERNAL_ERROR";

      completion = ^{
        SherpaOnnx *strongSelf = weakSelf;
        if (!strongSelf) return;
        dispatch_async(dispatch_get_main_queue(), ^{
          [strongSelf sendEventWithName:@"decodeComplete" body:@{
            @"operationId": operationId,
            @"success": @NO,
            @"error": nsMsg,
            @"errorCode": nsCode,
          }];
        });
      };
    } catch (...) {
      status->isRunning = false;
      status->error = "Unknown error";

      completion = ^{
        SherpaOnnx *strongSelf = weakSelf;
        if (!strongSelf) return;
        dispatch_async(dispatch_get_main_queue(), ^{
          [strongSelf sendEventWithName:@"decodeComplete" body:@{
            @"operationId": operationId,
            @"success": @NO,
            @"error": @"Unknown error during streaming decode",
            @"errorCode": @"DECODE_INTERNAL_ERROR",
          }];
        });
      };
    }

    // Cleanup
    {
      std::lock_guard<std::mutex> lock(g_pa_decodeCancelMutex);
      g_pa_decodeCancelFlags.erase(opId);
    }
    {
      std::lock_guard<std::mutex> lock(g_pa_fileIngestMutex);
      g_pa_ingestingLiveBuffers.erase(liveBufId);
    }
    [readHandle cleanup];
    if (tmpPath) [[NSFileManager defaultManager] removeItemAtPath:tmpPath error:nil];
    if (completion) completion();
  });
}

// ---- File Ingest Status ----
- (void)getFileIngestStatus:(NSString *)ingestId
                    resolve:(RCTPromiseResolveBlock)resolve
                     reject:(RCTPromiseRejectBlock)reject
{
  std::string iId = [ingestId UTF8String];
  std::shared_ptr<PaFileIngestStatus> status;
  {
    std::lock_guard<std::mutex> lock(g_pa_fileIngestMutex);
    pa_pruneFinishedIngestsLocked();
    auto it = g_pa_fileIngestStatuses.find(iId);
    if (it != g_pa_fileIngestStatuses.end()) {
      status = it->second;
    }
  }

  if (!status) {
    resolve(@{
      @"isRunning": @NO,
      @"framesIngested": @(0.0),
      @"totalFramesEstimate": @(0.0),
      @"percent": @(0),
      @"error": [NSString stringWithFormat:@"Ingest not found: %@", ingestId],
    });
    return;
  }

  NSMutableDictionary *dict = [NSMutableDictionary dictionaryWithDictionary:@{
    @"isRunning": @(status->isRunning),
    @"framesIngested": @((double)status->framesIngested),
    @"totalFramesEstimate": @((double)status->totalFramesEstimate),
    @"percent": @(status->percent),
  }];
  if (!status->error.empty()) {
    dict[@"error"] = [NSString stringWithUTF8String:status->error.c_str()];
  }
  resolve(dict);
}

// ---- Cancel Decode ----
- (void)cancelDecode:(NSString *)operationId
             resolve:(RCTPromiseResolveBlock)resolve
              reject:(RCTPromiseRejectBlock)reject
{
  std::string opId = [operationId UTF8String];
  {
    std::lock_guard<std::mutex> lock(g_pa_decodeCancelMutex);
    auto it = g_pa_decodeCancelFlags.find(opId);
    if (it != g_pa_decodeCancelFlags.end()) {
      it->second->store(true);
    }
  }
  resolve(nil);
}

#endif

@end
