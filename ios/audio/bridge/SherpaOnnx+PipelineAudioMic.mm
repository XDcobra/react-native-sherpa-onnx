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
#import <UIKit/UIKit.h>
#include <time.h>

#include "PaLiveEntry.h"
#include "AudioRegistry.h"
#import "../session/PaAudioSessionCoordinator.h"

#include <algorithm>
#include <atomic>
#include <array>
#include <cmath>
#include <cstring>
#include <memory>
#include <mutex>
#include <vector>

static NSString *const kPAMicErrBufferNotFound = @"AUDIO_BUFFER_NOT_FOUND";
static NSString *const kPAMicErrBufferInvalidated = @"AUDIO_BUFFER_INVALIDATED";
static NSString *const kPAMicErrInvalidState = @"AUDIO_INVALID_STATE";
static NSString *const kPAMicErrBufferNotRecording = @"AUDIO_BUFFER_NOT_RECORDING";
static NSString *const kPAMicErrCaptureError = @"AUDIO_CAPTURE_FAILED";
static NSString *const kPAMicErrInputLost = @"AUDIO_MIC_INPUT_LOST";
static NSString *const kPAMicErrSessionResetFailed = @"AUDIO_MIC_SESSION_RESET_FAILED";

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

// ── Capture state ───────────────────────────────────────────────────────────
//
// Everything below except the audio-queue callback runs on the "liveAudioCapture" serial
// queue (start, stop, resume, session events, watchdog). The callback only reads
// g_pa_mic_aq_running / g_pa_mic_live_entry and writes the heartbeat.

enum PaMicState { PaMicIdle = 0, PaMicRunning, PaMicPaused };
static NSString *g_pa_mic_pause_reason = nil;  // "user" | "interruption" | "input_lost" while paused

static std::shared_ptr<PaLiveEntry> g_pa_mic_live_entry = nullptr;
static AudioQueueRef g_pa_mic_audio_queue = NULL;
static AudioQueueBufferRef g_pa_mic_aq_buffers[kPaMicAQNumberBuffers];
static volatile BOOL g_pa_mic_aq_running = NO;
static NSInteger g_pa_mic_capture_rate = 16000;

static PaMicState g_pa_mic_state = PaMicIdle;
static NSString *g_pa_mic_live_id = nil;
static NSString *g_pa_mic_last_input_id = nil;
static uint64_t g_pa_mic_queue_generation = 0;
static __weak SherpaOnnx *g_pa_mic_module = nil;
static dispatch_source_t g_pa_mic_watchdog = nil;
static int g_pa_mic_watchdog_strikes = 0;
static std::atomic<int64_t> g_pa_mic_last_callback_ns{0};
static std::atomic<bool> g_pa_mic_received_since_rebuild{false};
static std::atomic<bool> g_pa_mic_app_inactive{false};
static id g_pa_mic_lifecycle_observers[3] = {nil, nil, nil};

static const int64_t kPaMicWatchdogStallNs = 1000LL * 1000 * 1000;       // no data for ~1 s
static const int64_t kPaMicWatchdogTickNs = 250LL * 1000 * 1000;
static const int64_t kPaMicUnexpectedStopDelayNs = 300LL * 1000 * 1000;

static int64_t pa_mic_now_ns(void) {
  return (int64_t)clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW);
}

static dispatch_queue_t pa_mic_queue(void) {
  static dispatch_queue_t queue;
  static dispatch_once_t once;
  dispatch_once(&once, ^{
    queue = SherpaOnnxInstanceQueue(@"liveAudioCapture", @"");
  });
  return queue;
}

static void pa_mic_emit(NSString *eventName, NSDictionary *body) {
  SherpaOnnx *module = g_pa_mic_module;
  if (!module) return;
  dispatch_async(dispatch_get_main_queue(), ^{
    [module sendEventWithName:eventName body:body];
  });
}

static NSDictionary *pa_mic_input_dict(AVAudioSessionPortDescription *port) {
  return @{
    @"id": port.UID ?: @"",
    @"name": port.portName ?: @"Input",
    @"kind": pa_input_kind_for_port(port.portType),
  };
}

static void pa_mic_emit_error(NSString *code, NSString *message) {
  NSLog(@"[PipelineAudioMic] error %@: %@", code, message);
  pa_mic_emit(@"pipelineLiveAudioError", @{
    @"liveBufferId": g_pa_mic_live_id ?: @"",
    @"code": code,
    @"message": message,
  });
}

// Disposes the audio queue only; the capture target (live entry, state, intent) stays.
static void pa_mic_dispose_queue(void) {
  g_pa_mic_aq_running = NO;
  AudioQueueRef queue = g_pa_mic_audio_queue;
  g_pa_mic_queue_generation++;
  if (queue == NULL) return;
  AudioQueueStop(queue, true);
  for (UInt32 i = 0; i < kPaMicAQNumberBuffers; i++) {
    if (g_pa_mic_aq_buffers[i] != NULL) {
      AudioQueueFreeBuffer(queue, g_pa_mic_aq_buffers[i]);
      g_pa_mic_aq_buffers[i] = NULL;
    }
  }
  AudioQueueDispose(queue, true);
  g_pa_mic_audio_queue = NULL;
  if (g_pa_mic_live_entry) {
    g_pa_mic_live_entry->flushPendingFramesAppended();
  }
}

static void pa_mic_stop_watchdog(void) {
  if (g_pa_mic_watchdog != nil) {
    dispatch_source_cancel(g_pa_mic_watchdog);
    g_pa_mic_watchdog = nil;
  }
}

// Exposed for module teardown (see SherpaOnnx.mm invalidate).
void paMicStopQueue(void) {
  pa_mic_stop_watchdog();
  pa_mic_dispose_queue();
  g_pa_mic_live_entry = nullptr;
  g_pa_mic_state = PaMicIdle;
  g_pa_mic_live_id = nil;
  g_pa_mic_last_input_id = nil;
  g_pa_mic_pause_reason = nil;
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

  g_pa_mic_last_callback_ns.store(pa_mic_now_ns(), std::memory_order_relaxed);
  g_pa_mic_received_since_rebuild.store(true, std::memory_order_relaxed);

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
    // Finalized, or released / moved while the mic held it (the entry takes no more samples
    // then, as on Android): the capture stops feeding it.
    if (appendResult == PaLiveEntry::AppendResult::BUFFER_FINALIZED) {
      g_pa_mic_aq_running = false;
      return;
    }
    offset += n;
  }

  AudioQueueEnqueueBuffer(inAQ, inBuffer, 0, NULL);
}

static void pa_mic_handle_unexpected_stop(uint64_t generation);

// kAudioQueueProperty_IsRunning listener: the queue stopped without this file asking for it
// (interruption, route/format change the queue could not follow, media services reset).
static void paMicIsRunningListener(void *inUserData, AudioQueueRef inAQ, AudioQueuePropertyID inID) {
  (void)inUserData;
  UInt32 isRunning = 1;
  UInt32 size = sizeof(isRunning);
  if (AudioQueueGetProperty(inAQ, inID, &isRunning, &size) != noErr || isRunning != 0) return;
  uint64_t generation = (uint64_t)(uintptr_t)inUserData;
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, kPaMicUnexpectedStopDelayNs), pa_mic_queue(), ^{
    pa_mic_handle_unexpected_stop(generation);
  });
}

// Creates the queue and buffers for the live entry and starts it. At most two attempts: after
// a transient session status the session is re-activated and the whole queue is built again.
// The queue always delivers 16-bit mono at the capture rate; the callback resamples to the
// live buffer's rate with no state kept between callbacks, so a rebuild needs no resampler reset.
// Returns nil on success, else a failure text (the queue is disposed again).
static NSString *pa_mic_build_and_start_queue(void) {
  AudioStreamBasicDescription fmt;
  memset(&fmt, 0, sizeof(fmt));
  fmt.mFormatID = kAudioFormatLinearPCM;
  fmt.mFormatFlags = kLinearPCMFormatFlagIsSignedInteger | kLinearPCMFormatFlagIsPacked;
  fmt.mChannelsPerFrame = 1;
  fmt.mBitsPerChannel = 16;
  fmt.mBytesPerPacket = 2;
  fmt.mBytesPerFrame = 2;
  fmt.mFramesPerPacket = 1;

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
      return [NSString stringWithFormat:@"AudioQueueNewInput failed (%@)", newInputLog];
      // format/hardware problem: re-activating the session does not help
    }
    g_pa_mic_capture_rate = chosenRate;
    g_pa_mic_queue_generation++;
    AudioQueueAddPropertyListener(g_pa_mic_audio_queue, kAudioQueueProperty_IsRunning,
                                  paMicIsRunningListener, (void *)(uintptr_t)g_pa_mic_queue_generation);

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
      pa_mic_dispose_queue();
      return failure;
    }

    g_pa_mic_last_callback_ns.store(pa_mic_now_ns());
    g_pa_mic_received_since_rebuild.store(false);
    g_pa_mic_aq_running = YES;
    status = AudioQueueStart(g_pa_mic_audio_queue, NULL);
    if (status == noErr) {
      return nil;
    }
    failure = [NSString stringWithFormat:@"AudioQueueStart failed (%@, %d Hz, attempt %d)",
               pa_mic_status_text(status), chosenRate, attempt + 1];
    RCTLogWarn(@"[PipelineAudioMic] %@", failure);
    pa_mic_dispose_queue();
    if (attempt == 0 && pa_mic_start_status_is_retryable(status)) {
      NSError *reactivateError = nil;
      if (![[PaAudioSessionCoordinator shared] reactivateWithError:&reactivateError]) {
        return [NSString stringWithFormat:@"%@; session re-activation failed: %@",
                failure, pa_mic_error_text(reactivateError)];
      }
      continue;
    }
    return failure;
  }
  return failure;
}

// Pauses the capture and tells JS why (one `paused` event with the reason).
static void pa_mic_enter_pause(NSString *reason) {
  pa_mic_stop_watchdog();
  pa_mic_dispose_queue();
  g_pa_mic_state = PaMicPaused;
  g_pa_mic_pause_reason = reason;
  pa_mic_emit(@"pipelineLiveMicEvent", @{
    @"type": @"paused",
    @"liveBufferId": g_pa_mic_live_id ?: @"",
    @"reason": reason,
  });
}

// An unrecoverable problem: the capture pauses with reason "input_lost" and an error event says
// why. The audio recorded so far stays in the live buffer; the app resumes, or stops and
// finalizes as usual. The mic intent stays so that resume can take the session back.
//
// A preferred input that ends here is dropped, so a failed choice does not stick to later
// recordings: resume and the next start use the system default, and the message names it.
static void pa_mic_fail(NSString *code, NSString *message) {
  NSString *dropped = [[PaAudioSessionCoordinator shared] clearPreferredInput];
  if (dropped != nil) {
    message = [NSString stringWithFormat:@"%@ (preferred input %@ was cleared)", message, dropped];
  }
  pa_mic_emit_error(code, message);
  pa_mic_enter_pause(@"input_lost");
}

// Rebuilds the queue in place for the same live entry. YES when capture runs again.
static BOOL pa_mic_rebuild(NSString *reason) {
  NSLog(@"[PipelineAudioMic] rebuilding capture (%@)", reason);
  pa_mic_dispose_queue();
  NSString *failure = pa_mic_build_and_start_queue();
  if (failure != nil) {
    NSLog(@"[PipelineAudioMic] rebuild failed: %@", failure);
    return NO;
  }
  return YES;
}

// Reports the current input when it differs from the last one reported.
static void pa_mic_report_input_if_changed(NSString *reason) {
  AVAudioSessionPortDescription *port = [AVAudioSession sharedInstance].currentRoute.inputs.firstObject;
  NSString *inputId = port.UID ?: @"";
  if ([inputId isEqualToString:g_pa_mic_last_input_id ?: @""]) return;
  g_pa_mic_last_input_id = inputId;
  NSMutableDictionary *body = [@{
    @"type": @"inputChanged",
    @"liveBufferId": g_pa_mic_live_id ?: @"",
    @"reason": reason,
  } mutableCopy];
  if (port) body[@"input"] = pa_mic_input_dict(port);
  pa_mic_emit(@"pipelineLiveMicEvent", body);
}

// The queue stopped on its own. During an interruption that is expected (the pause is handled
// by the interruption event); otherwise rebuild once, else the input is lost.
static void pa_mic_handle_unexpected_stop(uint64_t generation) {
  if (g_pa_mic_state != PaMicRunning || generation != g_pa_mic_queue_generation) return;
  if ([PaAudioSessionCoordinator shared].interrupted) return;
  if (g_pa_mic_audio_queue == NULL) return;
  UInt32 isRunning = 1;
  UInt32 size = sizeof(isRunning);
  if (AudioQueueGetProperty(g_pa_mic_audio_queue, kAudioQueueProperty_IsRunning, &isRunning, &size) == noErr &&
      isRunning != 0) {
    return;
  }
  if (!pa_mic_rebuild(@"queue stopped")) {
    pa_mic_fail(kPAMicErrInputLost, @"The microphone input stopped and could not be restarted");
    return;
  }
  pa_mic_report_input_if_changed(@"rebuild");
}

// YES while no audio can be expected although the queue runs: the microphone permission prompt
// is up (permission still undetermined) or the app is inactive (system dialog over the app).
static BOOL pa_mic_audio_not_expected(void) {
  if (g_pa_mic_app_inactive.load()) return YES;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
  return [AVAudioSession sharedInstance].recordPermission != AVAudioSessionRecordPermissionGranted;
#pragma clang diagnostic pop
}

static void pa_mic_watchdog_tick(void) {
  if (g_pa_mic_state != PaMicRunning || g_pa_mic_audio_queue == NULL) return;
  if ([PaAudioSessionCoordinator shared].interrupted) return;
  if (pa_mic_audio_not_expected()) {
    g_pa_mic_last_callback_ns.store(pa_mic_now_ns());
    return;
  }
  int64_t idle = pa_mic_now_ns() - g_pa_mic_last_callback_ns.load(std::memory_order_relaxed);
  if (idle < kPaMicWatchdogStallNs) {
    if (g_pa_mic_received_since_rebuild.load(std::memory_order_relaxed)) g_pa_mic_watchdog_strikes = 0;
    return;
  }
  if (g_pa_mic_watchdog_strikes >= 1) {
    pa_mic_fail(kPAMicErrInputLost, @"The microphone delivered no audio and a rebuild did not help");
    return;
  }
  g_pa_mic_watchdog_strikes++;
  NSLog(@"[PipelineAudioMic] watchdog: no audio for %lld ms", idle / 1000000);
  if (!pa_mic_rebuild(@"watchdog")) {
    pa_mic_fail(kPAMicErrInputLost, @"The microphone delivered no audio and could not be restarted");
    return;
  }
  pa_mic_report_input_if_changed(@"rebuild");
}

static void pa_mic_start_watchdog(void) {
  pa_mic_stop_watchdog();
  g_pa_mic_watchdog_strikes = 0;
  dispatch_source_t timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, pa_mic_queue());
  dispatch_source_set_timer(timer, dispatch_time(DISPATCH_TIME_NOW, kPaMicWatchdogTickNs),
                            (uint64_t)kPaMicWatchdogTickNs, 50 * NSEC_PER_MSEC);
  dispatch_source_set_event_handler(timer, ^{
    pa_mic_watchdog_tick();
  });
  g_pa_mic_watchdog = timer;
  dispatch_resume(timer);
}

// Session events from the coordinator, delivered on the capture queue.
static void pa_mic_handle_session_event(PaSessionEventKind kind, NSDictionary *info) {
  switch (kind) {
    case PaSessionEventAvailableInputsChanged:
      // Not tied to a capture: the module forwards it to JS (see paMicInstallSessionHandler).
      break;

    case PaSessionEventRouteSettled: {
      if (g_pa_mic_state != PaMicRunning) break;
      AVAudioSession *session = [AVAudioSession sharedInstance];
      if (session.currentRoute.inputs.count == 0 && !session.isInputAvailable) {
        pa_mic_fail(kPAMicErrInputLost, @"No audio input is available any more");
        break;
      }
      // The queue converts to the requested format, so most route changes need no rebuild.
      // Verify it still runs and only rebuild when it does not.
      BOOL running = NO;
      if (g_pa_mic_audio_queue != NULL) {
        UInt32 isRunning = 0;
        UInt32 size = sizeof(isRunning);
        running = AudioQueueGetProperty(g_pa_mic_audio_queue, kAudioQueueProperty_IsRunning, &isRunning, &size) == noErr &&
                  isRunning != 0;
      }
      if (!running && ![PaAudioSessionCoordinator shared].interrupted) {
        if (!pa_mic_rebuild(@"route change")) {
          pa_mic_fail(kPAMicErrInputLost, @"The microphone input changed and capture could not be restarted");
          break;
        }
      }
      pa_mic_report_input_if_changed(@"routeChange");
      break;
    }

    case PaSessionEventInterruptionBegan: {
      if (g_pa_mic_state != PaMicRunning) break;
      // Pause: keep everything recorded so far, free the queue, wait for the app's decision.
      pa_mic_enter_pause(@"interruption");
      break;
    }

    case PaSessionEventInterruptionEnded: {
      if (g_pa_mic_state == PaMicIdle) break;
      pa_mic_emit(@"pipelineLiveMicEvent", @{
        @"type": @"interruptionEnded",
        @"liveBufferId": g_pa_mic_live_id ?: @"",
        @"shouldResume": info[@"shouldResume"] ?: @NO,
      });
      break;
    }

    case PaSessionEventMediaServicesReset: {
      if (g_pa_mic_state == PaMicIdle) break;
      if (![info[@"sessionOk"] boolValue]) {
        if (g_pa_mic_state == PaMicPaused) break;
        pa_mic_fail(kPAMicErrSessionResetFailed,
                    @"The audio session could not be rebuilt after the media services were reset");
        break;
      }
      if (g_pa_mic_state == PaMicPaused) break;  // resume rebuilds the queue anyway
      // Every queue created before the reset is invalid.
      if (!pa_mic_rebuild(@"media services reset")) {
        pa_mic_fail(kPAMicErrSessionResetFailed,
                    @"The microphone capture could not be rebuilt after the media services were reset");
        break;
      }
      pa_mic_report_input_if_changed(@"rebuild");
      break;
    }
  }
}

// Installed once by the module: forwards coordinator events to the capture and to JS.
void paMicInstallSessionHandler(SherpaOnnx *module) {
  PaAudioSessionCoordinator *coordinator = [PaAudioSessionCoordinator shared];
  NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
  for (int i = 0; i < 3; i++) {
    if (g_pa_mic_lifecycle_observers[i] != nil) [nc removeObserver:g_pa_mic_lifecycle_observers[i]];
    g_pa_mic_lifecycle_observers[i] = nil;
  }
  if (module == nil) {
    [coordinator setSessionEventHandler:nil];
    return;
  }
  // The watchdog must not count time while a system dialog covers the app (inactive) or the
  // app is only becoming active again; background (inactive flag cleared) still counts.
  g_pa_mic_lifecycle_observers[0] = [nc addObserverForName:UIApplicationWillResignActiveNotification object:nil queue:nil usingBlock:^(NSNotification *n) {
    g_pa_mic_app_inactive.store(true);
  }];
  void (^activeAgain)(NSNotification *) = ^(NSNotification *n) {
    g_pa_mic_app_inactive.store(false);
    g_pa_mic_last_callback_ns.store(pa_mic_now_ns());
  };
  g_pa_mic_lifecycle_observers[1] = [nc addObserverForName:UIApplicationDidBecomeActiveNotification object:nil queue:nil usingBlock:activeAgain];
  g_pa_mic_lifecycle_observers[2] = [nc addObserverForName:UIApplicationDidEnterBackgroundNotification object:nil queue:nil usingBlock:activeAgain];
  __weak SherpaOnnx *weakModule = module;
  [coordinator setSessionEventHandler:^(PaSessionEventKind kind, NSDictionary *info) {
    dispatch_async(pa_mic_queue(), ^{
      pa_mic_handle_session_event(kind, info);
      if (kind == PaSessionEventAvailableInputsChanged) {
        SherpaOnnx *m = weakModule;
        if (!m) return;
        dispatch_async(dispatch_get_main_queue(), ^{
          [m sendEventWithName:@"pipelineAudioInputsChanged" body:@{}];
        });
      }
    });
  }];
}

@implementation SherpaOnnx (PipelineAudioMic)

#if __has_include(<SherpaOnnxSpec/SherpaOnnxSpec.h>)

- (void)startMicToLiveAudioBuffer:(NSString *)liveBufferId
                          resolve:(RCTPromiseResolveBlock)resolve
                           reject:(RCTPromiseRejectBlock)reject
{
  dispatch_async(pa_mic_queue(), ^{
  @try {
    paMicStopQueue();

    std::string liveId = [liveBufferId UTF8String];
    std::shared_ptr<PaLiveEntry> live;
    {
      std::lock_guard<std::mutex> lock(g_pa_mutex);
      auto it = g_pa_live.find(liveId);
      if (it == g_pa_live.end()) {
        if (g_pa_invalidated_live_ids.find(liveId) != g_pa_invalidated_live_ids.end()) {
          reject(kPAMicErrBufferInvalidated, [NSString stringWithFormat:@"Live audio buffer %@ was moved into an offline buffer and is no longer valid", liveBufferId], nil);
        } else {
          reject(kPAMicErrBufferNotFound, @"Live buffer not found", nil);
        }
        return;
      }
      live = it->second;
    }
    if (live->state != PaLiveEntry::RECORDING) {
      reject(kPAMicErrBufferNotRecording, @"Live buffer is finalized", nil);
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
    g_pa_mic_live_id = liveBufferId;
    g_pa_mic_module = self;

    auto failStart = ^(NSString *message) {
      NSLog(@"[PipelineAudioMic] %@", message);
      paMicStopQueue();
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

    NSString *failure = pa_mic_build_and_start_queue();
    if (failure != nil) {
      failStart(failure);
      return;
    }

    g_pa_mic_state = PaMicRunning;
    g_pa_mic_last_input_id = [AVAudioSession sharedInstance].currentRoute.inputs.firstObject.UID ?: @"";
    pa_mic_start_watchdog();
    resolve(nil);
  } @catch (NSException *e) {
    reject(kPAMicErrCaptureError, e.reason, nil);
  }
  });
}

- (void)pauseMicToLiveAudioBuffer:(RCTPromiseResolveBlock)resolve
                           reject:(RCTPromiseRejectBlock)reject
{
  dispatch_async(pa_mic_queue(), ^{
    if (g_pa_mic_state == PaMicPaused) {
      resolve(nil);
      return;
    }
    if (g_pa_mic_state != PaMicRunning) {
      reject(kPAMicErrInvalidState, @"No microphone capture to pause", nil);
      return;
    }
    pa_mic_enter_pause(@"user");
    resolve(nil);
  });
}

- (void)getMicCaptureState:(RCTPromiseResolveBlock)resolve
                    reject:(RCTPromiseRejectBlock)reject
{
  dispatch_async(pa_mic_queue(), ^{
    NSString *state = g_pa_mic_state == PaMicRunning ? @"recording" : (g_pa_mic_state == PaMicPaused ? @"paused" : @"idle");
    resolve(@{
      @"state": state,
      @"pauseReason": g_pa_mic_state == PaMicPaused ? (g_pa_mic_pause_reason ?: [NSNull null]) : [NSNull null],
      @"liveBufferId": g_pa_mic_state == PaMicIdle ? [NSNull null] : (g_pa_mic_live_id ?: [NSNull null]),
    });
  });
}

- (void)resumeMicToLiveAudioBuffer:(RCTPromiseResolveBlock)resolve
                            reject:(RCTPromiseRejectBlock)reject
{
  dispatch_async(pa_mic_queue(), ^{
  @try {
    if (g_pa_mic_state == PaMicRunning) {
      resolve(nil);
      return;
    }
    if (g_pa_mic_state != PaMicPaused || !g_pa_mic_live_entry) {
      reject(kPAMicErrInvalidState, @"No paused microphone capture to resume", nil);
      return;
    }
    if (g_pa_mic_live_entry->state != PaLiveEntry::RECORDING) {
      reject(kPAMicErrBufferNotRecording, @"Live buffer is finalized", nil);
      return;
    }
    NSError *sessionError = nil;
    // The coordinator re-activated the session when the interruption ended; this re-applies the
    // mic intent only where the live session differs.
    PaAudioSessionIntent *micIntent = [PaAudioSessionIntent intentWithOwnerId:@"mic"
                                                                   needsInput:YES
                                                                  needsOutput:NO];
    if (![[PaAudioSessionCoordinator shared] acquireIntent:micIntent error:&sessionError]) {
      reject(kPAMicErrCaptureError,
             [NSString stringWithFormat:@"Audio session activation failed: %@", pa_mic_error_text(sessionError)], nil);
      return;
    }
    NSString *failure = pa_mic_build_and_start_queue();
    if (failure != nil) {
      // The capture stays paused; the app can try again or stop.
      reject(kPAMicErrCaptureError, failure, nil);
      return;
    }
    g_pa_mic_state = PaMicRunning;
    g_pa_mic_pause_reason = nil;
    pa_mic_start_watchdog();
    pa_mic_emit(@"pipelineLiveMicEvent", @{@"type": @"resumed", @"liveBufferId": g_pa_mic_live_id ?: @""});
    pa_mic_report_input_if_changed(@"resume");
    resolve(nil);
  } @catch (NSException *e) {
    reject(kPAMicErrCaptureError, e.reason, nil);
  }
  });
}

- (void)stopMicToLiveAudioBuffer:(RCTPromiseResolveBlock)resolve
                          reject:(RCTPromiseRejectBlock)reject
{
  dispatch_async(pa_mic_queue(), ^{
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
