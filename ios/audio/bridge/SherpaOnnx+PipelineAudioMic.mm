/**
 * SherpaOnnx+PipelineAudioMic.mm
 *
 * Focused mic capture bridge for pipeline live audio buffers.
 */

#import "../../SherpaOnnx.h"
#import "../../lifecycle/SherpaOnnxInferenceQueue.h"
#import <React/RCTLog.h>
#import <AVFoundation/AVFoundation.h>
#import <AudioToolbox/AudioToolbox.h>
#import <Accelerate/Accelerate.h>

#include "PaLiveEntry.h"
#include "AudioRegistry.h"
#import "../session/PaAudioSessionCoordinator.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <memory>
#include <mutex>
#include <vector>

static NSString *const kPAMicErrBufferNotFound = @"AUDIO_BUFFER_NOT_FOUND";
static NSString *const kPAMicErrBufferInvalidated = @"AUDIO_BUFFER_INVALIDATED";
static NSString *const kPAMicErrInvalidState = @"AUDIO_INVALID_STATE";
static NSString *const kPAMicErrCaptureError = @"AUDIO_CAPTURE_FAILED";

static NSString *pa_input_kind_for_port(AVAudioSessionPort portType) {
  if ([portType isEqualToString:AVAudioSessionPortBuiltInMic]) return @"built_in_mic";
  if ([portType isEqualToString:AVAudioSessionPortHeadsetMic]) return @"wired_headset";
  if ([portType isEqualToString:AVAudioSessionPortBluetoothHFP] ||
      [portType isEqualToString:AVAudioSessionPortBluetoothLE]) return @"bluetooth";
  if ([portType isEqualToString:AVAudioSessionPortUSBAudio]) return @"usb";
  if ([portType isEqualToString:AVAudioSessionPortLineIn]) return @"line";
  return @"unknown";
}

// "560557684" (OSType) -> "'!rec'" when printable, so logs and messages show both forms.
static NSString *pa_mic_status_text(OSStatus status) {
  char code[5] = {
    (char)((status >> 24) & 0xFF), (char)((status >> 16) & 0xFF),
    (char)((status >> 8) & 0xFF), (char)(status & 0xFF), 0
  };
  BOOL printable = YES;
  for (int i = 0; i < 4; i++) {
    if (code[i] < 0x20 || code[i] > 0x7E) printable = NO;
  }
  if (printable) {
    return [NSString stringWithFormat:@"OSStatus %d '%s'", (int)status, code];
  }
  return [NSString stringWithFormat:@"OSStatus %d", (int)status];
}

static NSString *pa_mic_error_text(NSError *error) {
  if (error == nil) return @"unknown error";
  return [NSString stringWithFormat:@"%@ (%@)", error.localizedDescription,
          pa_mic_status_text((OSStatus)error.code)];
}

// Statuses for which re-activating the audio session and starting again is the
// documented remedy (transient session state, not a permanent failure).
static BOOL pa_mic_start_status_is_retryable(OSStatus status) {
  switch (status) {
    case kAudioQueueErr_CannotStart:                  // -66681
    case 0x21696E74:  // '!int' cannot interrupt others
    case 0x21707269:  // '!pri' insufficient priority
    case 0x21726563:  // '!rec' cannot start recording
    case 0x21616374:  // '!act' session not active
    case 0x21636174:  // '!cat' incompatible category
    case 0x21726573:  // '!res' resource not available
      return YES;
    default:
      return NO;
  }
}

static std::vector<int16_t> pa_mic_resample_int16(
  const int16_t *input,
  size_t inputSize,
  int fromRate,
  int toRate
) {
  if (fromRate == toRate) return std::vector<int16_t>(input, input + inputSize);
  double ratio = (double)fromRate / (double)toRate;
  size_t outLen = (size_t)round((double)inputSize / ratio);
  std::vector<int16_t> result(outLen);
  for (size_t i = 0; i < outLen; i++) {
    double srcIdx = i * ratio;
    size_t idx0 = std::min((size_t)srcIdx, inputSize - 1);
    size_t idx1 = std::min(idx0 + 1, inputSize - 1);
    float frac = (float)(srcIdx - idx0);
    int v = (int)((int)input[idx0] + ((int)input[idx1] - (int)input[idx0]) * frac);
    if (v < -32768) v = -32768;
    if (v > 32767) v = 32767;
    result[i] = (int16_t)v;
  }
  return result;
}

// Prefer 16 kHz first so capture often matches live SR (skip resample).
// Perf keep: docs/internal/audiobuffer/performance/audiobuffer-perf-plan.md (C #6).
static const int kPaMicCaptureRates[] = {16000, 44100, 48000};
static const size_t kPaMicCaptureRatesCount = 3;
static const UInt32 kPaMicAQNumberBuffers = 3;

static std::shared_ptr<PaLiveEntry> g_pa_mic_live_entry = nullptr;
static AudioQueueRef g_pa_mic_audio_queue = NULL;
static AudioQueueBufferRef g_pa_mic_aq_buffers[kPaMicAQNumberBuffers];
static volatile BOOL g_pa_mic_aq_running = NO;
static NSInteger g_pa_mic_capture_rate = 16000;

// Exposed for module teardown (see SherpaOnnx.mm invalidate).
void paMicStopQueue(void) {
  if (g_pa_mic_audio_queue == NULL) return;
  g_pa_mic_aq_running = NO;
  AudioQueueStop(g_pa_mic_audio_queue, true);
  for (UInt32 i = 0; i < kPaMicAQNumberBuffers; i++) {
    if (g_pa_mic_aq_buffers[i] != NULL) {
      AudioQueueFreeBuffer(g_pa_mic_audio_queue, g_pa_mic_aq_buffers[i]);
      g_pa_mic_aq_buffers[i] = NULL;
    }
  }
  AudioQueueDispose(g_pa_mic_audio_queue, true);
  g_pa_mic_audio_queue = NULL;
  if (g_pa_mic_live_entry) {
    g_pa_mic_live_entry->flushPendingFramesAppended();
  }
  g_pa_mic_live_entry = nullptr;
}

static void paMicAQInputCallback(
  void *inUserData,
  AudioQueueRef inAQ,
  AudioQueueBufferRef inBuffer,
  const AudioTimeStamp *inStartTime,
  UInt32 inNumPackets,
  const AudioStreamPacketDescription *inPacketDesc
) {
  (void)inUserData;
  (void)inStartTime;
  (void)inNumPackets;
  (void)inPacketDesc;
  if (!g_pa_mic_aq_running) return;

  auto liveEntry = g_pa_mic_live_entry;
  if (!liveEntry || liveEntry->state != PaLiveEntry::RECORDING) return;

  UInt32 byteSize = inBuffer->mAudioDataByteSize;
  if (byteSize == 0) {
    AudioQueueEnqueueBuffer(inAQ, inBuffer, 0, NULL);
    return;
  }

  const int16_t *rawSamples = (const int16_t *)inBuffer->mAudioData;
  NSUInteger rawCount = byteSize / sizeof(int16_t);
  int targetRate = liveEntry->sampleRate;

  std::vector<int16_t> resampledBuf;
  const int16_t *samples16 = rawSamples;
  size_t count16 = rawCount;
  if ((int)g_pa_mic_capture_rate != targetRate) {
    resampledBuf = pa_mic_resample_int16(rawSamples, rawCount, (int)g_pa_mic_capture_rate, targetRate);
    samples16 = resampledBuf.data();
    count16 = resampledBuf.size();
  }

  // Chunked Accelerate int16→f32 convert (keep Mic ingress origin).
  // Perf keep: docs/internal/audiobuffer/performance/audiobuffer-perf-plan.md (D-I1).
  constexpr size_t kChunk = 4096;
  std::array<float, kChunk> converted{};
  const float scale = 1.0f / 32768.0f;
  size_t offset = 0;
  while (offset < count16) {
    const size_t n = std::min(kChunk, count16 - offset);
    vDSP_vflt16(samples16 + offset, 1, converted.data(), 1, n);
    vDSP_vsmul(converted.data(), 1, &scale, converted.data(), 1, n);
    auto appendResult = liveEntry->tryAppendSamples(
      converted.data(),
      n,
      targetRate,
      PaLiveAppendOrigin::ingress(PaLiveIngressSource::Mic)
    );
    if (appendResult == PaLiveEntry::AppendResult::BUFFER_FINALIZED) {
      g_pa_mic_aq_running = false;
      return;
    }
    offset += n;
  }

  AudioQueueEnqueueBuffer(inAQ, inBuffer, 0, NULL);
}

@implementation SherpaOnnx (PipelineAudioMic)

#if __has_include(<SherpaOnnxSpec/SherpaOnnxSpec.h>)

- (void)startMicToLiveAudioBuffer:(NSString *)liveBufferId
                          resolve:(RCTPromiseResolveBlock)resolve
                           reject:(RCTPromiseRejectBlock)reject
{
  dispatch_async(SherpaOnnxInstanceQueue(@"liveAudioCapture", @""), ^{
  @try {
    paMicStopQueue();

    std::string liveId = [liveBufferId UTF8String];
    std::shared_ptr<PaLiveEntry> live;
    {
      std::lock_guard<std::mutex> lock(g_pa_mutex);
      auto it = g_pa_live.find(liveId);
      if (it == g_pa_live.end()) {
        if (g_pa_invalidated_live_ids.find(liveId) != g_pa_invalidated_live_ids.end()) {
          reject(kPAMicErrBufferInvalidated, @"Live buffer is invalidated after transfer", nil);
        } else {
          reject(kPAMicErrBufferNotFound, @"Live buffer not found", nil);
        }
        return;
      }
      live = it->second;
    }
    if (live->state != PaLiveEntry::RECORDING) {
      reject(kPAMicErrInvalidState, @"Live buffer is finalized", nil);
      return;
    }

    // Microphone permission: a denied permission can never start a capture queue.
    {
      BOOL denied = NO;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
      denied = [AVAudioSession sharedInstance].recordPermission == AVAudioSessionRecordPermissionDenied;
#pragma clang diagnostic pop
      if (denied) {
        reject(kPAMicErrCaptureError, @"Microphone permission is denied", nil);
        return;
      }
    }

    g_pa_mic_live_entry = live;

    auto failStart = ^(NSString *message) {
      NSLog(@"[PipelineAudioMic] %@", message);
      paMicStopQueue();
      g_pa_mic_live_entry = nullptr;
      [[PaAudioSessionCoordinator shared] releaseIntent:@"mic"];
      reject(kPAMicErrCaptureError, message, nil);
    };

    // Register mic intent with coordinator (handles AVAudioSession category/activation)
    PaAudioSessionIntent *micIntent = [PaAudioSessionIntent intentWithOwnerId:@"mic"
                                                                   needsInput:YES
                                                                  needsOutput:NO];
    NSError *sessionError = nil;
    if (![[PaAudioSessionCoordinator shared] acquireIntent:micIntent error:&sessionError]) {
      failStart([NSString stringWithFormat:@"Audio session activation failed: %@",
                 pa_mic_error_text(sessionError)]);
      return;
    }
    if (![AVAudioSession sharedInstance].isInputAvailable) {
      failStart(@"No audio input is available");
      return;
    }

    AudioStreamBasicDescription fmt;
    memset(&fmt, 0, sizeof(fmt));
    fmt.mFormatID = kAudioFormatLinearPCM;
    fmt.mFormatFlags = kLinearPCMFormatFlagIsSignedInteger | kLinearPCMFormatFlagIsPacked;
    fmt.mChannelsPerFrame = 1;
    fmt.mBitsPerChannel = 16;
    fmt.mBytesPerPacket = 2;
    fmt.mBytesPerFrame = 2;
    fmt.mFramesPerPacket = 1;

    // Creates the queue, buffers and starts it. At most two attempts: after a transient
    // session status the session is re-activated and the whole queue is built again.
    NSString *failure = nil;
    for (int attempt = 0; attempt < 2; attempt++) {
      failure = nil;
      OSStatus status = noErr;
      int chosenRate = 16000;
      NSMutableString *newInputLog = [NSMutableString string];
      for (size_t r = 0; r < kPaMicCaptureRatesCount; r++) {
        chosenRate = kPaMicCaptureRates[r];
        fmt.mSampleRate = (Float64)chosenRate;
        g_pa_mic_audio_queue = NULL;
        status = AudioQueueNewInput(&fmt, paMicAQInputCallback, NULL, NULL, NULL, 0, &g_pa_mic_audio_queue);
        if (status == noErr) break;
        [newInputLog appendFormat:@" %dHz: %@;", chosenRate, pa_mic_status_text(status)];
        g_pa_mic_audio_queue = NULL;
      }
      if (status != noErr || g_pa_mic_audio_queue == NULL) {
        failure = [NSString stringWithFormat:@"AudioQueueNewInput failed (%@)", newInputLog];
        break;  // format/hardware problem: re-activating the session does not help
      }
      g_pa_mic_capture_rate = chosenRate;

      UInt32 bufferByteSize = 2048;
      for (UInt32 i = 0; i < kPaMicAQNumberBuffers && failure == nil; i++) {
        status = AudioQueueAllocateBuffer(g_pa_mic_audio_queue, bufferByteSize, &g_pa_mic_aq_buffers[i]);
        if (status != noErr) {
          failure = [NSString stringWithFormat:@"AudioQueueAllocateBuffer failed (%@)",
                     pa_mic_status_text(status)];
          break;
        }
        status = AudioQueueEnqueueBuffer(g_pa_mic_audio_queue, g_pa_mic_aq_buffers[i], 0, NULL);
        if (status != noErr) {
          failure = [NSString stringWithFormat:@"AudioQueueEnqueueBuffer failed (%@)",
                     pa_mic_status_text(status)];
        }
      }
      if (failure != nil) {
        paMicStopQueue();
        g_pa_mic_live_entry = live;
        break;
      }

      g_pa_mic_aq_running = YES;
      status = AudioQueueStart(g_pa_mic_audio_queue, NULL);
      if (status == noErr) {
        break;
      }
      failure = [NSString stringWithFormat:@"AudioQueueStart failed (%@, %d Hz, attempt %d)",
                 pa_mic_status_text(status), chosenRate, attempt + 1];
      RCTLogWarn(@"[PipelineAudioMic] %@", failure);
      paMicStopQueue();
      g_pa_mic_live_entry = live;
      if (attempt == 0 && pa_mic_start_status_is_retryable(status)) {
        NSError *reactivateError = nil;
        if (![[PaAudioSessionCoordinator shared] reactivateWithError:&reactivateError]) {
          failure = [NSString stringWithFormat:@"%@; session re-activation failed: %@",
                     failure, pa_mic_error_text(reactivateError)];
          break;
        }
        continue;
      }
      break;
    }
    if (failure != nil) {
      failStart(failure);
      return;
    }

    resolve(nil);
  } @catch (NSException *e) {
    reject(kPAMicErrCaptureError, e.reason, nil);
  }
  });
}

- (void)stopMicToLiveAudioBuffer:(RCTPromiseResolveBlock)resolve
                          reject:(RCTPromiseRejectBlock)reject
{
  dispatch_async(SherpaOnnxInstanceQueue(@"liveAudioCapture", @""), ^{
  paMicStopQueue();
  [[PaAudioSessionCoordinator shared] releaseIntent:@"mic"];
  resolve(nil);
  });
}

- (void)listAvailableInputDevices:(RCTPromiseResolveBlock)resolve
                           reject:(RCTPromiseRejectBlock)reject
{
  @try {
    AVAudioSession *session = [AVAudioSession sharedInstance];
    AVAudioSessionRouteDescription *route = session.currentRoute;
    NSString *selectedInputId = route.inputs.firstObject.UID;

    NSArray<AVAudioSessionPortDescription *> *availableInputs = session.availableInputs ?: @[];
    NSMutableArray<NSMutableDictionary *> *out = [NSMutableArray arrayWithCapacity:availableInputs.count];

    for (AVAudioSessionPortDescription *input in availableInputs) {
      BOOL isDefault = [input.portType isEqualToString:AVAudioSessionPortBuiltInMic];
      BOOL isSelected = selectedInputId != nil && [input.UID isEqualToString:selectedInputId];
      NSMutableDictionary *entry = [@{
        @"id": input.UID ?: @"",
        @"name": input.portName ?: @"Input",
        @"kind": pa_input_kind_for_port(input.portType),
        @"selected": @(isSelected),
        @"default": @(isDefault),
        @"canSelect": @YES,
      } mutableCopy];
      [out addObject:entry];
    }

    if (out.count > 0) {
      BOOL hasSelected = NO;
      for (NSDictionary *entry in out) {
        if ([entry[@"selected"] boolValue]) {
          hasSelected = YES;
          break;
        }
      }
      if (!hasSelected) {
        NSUInteger fallbackIndex = NSNotFound;
        for (NSUInteger i = 0; i < out.count; i++) {
          if ([out[i][@"default"] boolValue]) {
            fallbackIndex = i;
            break;
          }
        }
        if (fallbackIndex == NSNotFound) fallbackIndex = 0;
        out[fallbackIndex][@"selected"] = @YES;
      }
    }

    resolve(out);
  } @catch (NSException *e) {
    reject(kPAMicErrCaptureError, e.reason, nil);
  }
}

#endif

@end
