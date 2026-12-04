#import "SampleBufferAudioRenderer.h"

#import <AVFoundation/AVFoundation.h>
#import <CoreMedia/CoreMedia.h>
#import <objc/runtime.h>

#include "VideoLog.h"

#include <algorithm>
#include <cstring>
#include <cstdlib>
#include <mutex>

namespace sherpa_onnx {
namespace video {
namespace preview {

// What the automatic-flush observer calls: the owner's onOutputReset, until the
// renderer it watched is replaced or closed (the notification can arrive on any
// thread, also while that happens).
struct SampleBufferAudioRenderer::ResetHook {
  std::mutex mu;
  IAudioRenderer* owner = nullptr;
};

SampleBufferAudioRenderer::SampleBufferAudioRenderer() = default;
SampleBufferAudioRenderer::~SampleBufferAudioRenderer() { Close(); }

void SampleBufferAudioRenderer::StopWatching() {
  if (hook_) {
    std::lock_guard<std::mutex> lock(hook_->mu);
    hook_->owner = nullptr;
  }
  hook_.reset();
  if (flushObserver_) {
    id obs = (__bridge_transfer id)flushObserver_;
    [[NSNotificationCenter defaultCenter] removeObserver:obs];
    flushObserver_ = nullptr;
  }
}

// Open() runs again on every seek (AudioFeeder::Configure). It only swaps the
// audio renderer and its format. The synchronizer lives for the renderer's
// whole lifetime: the player's SynchronizerClock (which attaches the video
// layer to it) references it, and a fresh synchronizer per seek left the
// video layer on a dead timebase (picture frozen while the clock ran).
Status SampleBufferAudioRenderer::Open(int sampleRate, int channels) {
  if (synchronizer_ == nullptr) {
    AVSampleBufferRenderSynchronizer* created =
        [[AVSampleBufferRenderSynchronizer alloc] init];
    synchronizer_ = (__bridge_retained void*)created;
  }
  auto* sync = (__bridge AVSampleBufferRenderSynchronizer*)synchronizer_;
  StopWatching();
  if (renderer_) {
    auto* old = (__bridge AVSampleBufferAudioRenderer*)renderer_;
    [sync removeRenderer:old atTime:sync.currentTime completionHandler:nil];
    CFRelease(renderer_);
    renderer_ = nullptr;
  }
  if (formatDesc_) {
    CFRelease((CMFormatDescriptionRef)formatDesc_);
    formatDesc_ = nullptr;
  }
  sampleRate_ = sampleRate;
  channels_ = channels;
  AudioStreamBasicDescription asbd{};
  asbd.mSampleRate = sampleRate;
  asbd.mFormatID = kAudioFormatLinearPCM;
  asbd.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
  asbd.mBytesPerPacket = static_cast<UInt32>(channels * 4);
  asbd.mFramesPerPacket = 1;
  asbd.mBytesPerFrame = asbd.mBytesPerPacket;
  asbd.mChannelsPerFrame = static_cast<UInt32>(channels);
  asbd.mBitsPerChannel = 32;
  CMAudioFormatDescriptionRef fmt = nullptr;
  OSStatus os = CMAudioFormatDescriptionCreate(kCFAllocatorDefault, &asbd, 0,
                                               nullptr, 0, nullptr, nullptr, &fmt);
  if (os != noErr || fmt == nullptr) {
    return Status::Fail(kErrPreviewAudioOutputFailed, "audio format");
  }
  formatDesc_ = fmt;
  AVSampleBufferAudioRenderer* ar = [[AVSampleBufferAudioRenderer alloc] init];
  [sync addRenderer:ar];
  renderer_ = (__bridge_retained void*)ar;
  // The renderer can flush itself (an output or route change, media services
  // reset): what it held is gone, and it plays nothing until it is fed again.
  // The owner restarts the output where it is.
  auto hook = std::make_shared<ResetHook>();
  hook->owner = this;
  hook_ = hook;
  id obs = [[NSNotificationCenter defaultCenter]
      addObserverForName:AVSampleBufferAudioRendererWasFlushedAutomaticallyNotification
                  object:ar
                   queue:nil
              usingBlock:^(NSNotification* note) {
                NSValue* at = note.userInfo[AVSampleBufferAudioRendererFlushTimeKey];
                VIDEO_LOGI("video.preview.audio ios renderer flushed itself at %.3f s",
                           at ? CMTimeGetSeconds(at.CMTimeValue) : -1.0);
                std::lock_guard<std::mutex> lock(hook->mu);
                if (hook->owner != nullptr && hook->owner->onOutputReset) {
                  hook->owner->onOutputReset();
                }
              }];
  flushObserver_ = (__bridge_retained void*)obs;
  queued_ = 0;
  written_ = 0;
  writtenEndUs_ = 0;
  VIDEO_LOGI("video.preview.audio ios open sr=%d ch=%d", sampleRate, channels);
  return Status::Ok();
}

// The renderer of `layer` the synchronizer drives: its `sampleBufferRenderer`
// (iOS 17+), or the layer itself before that (it is an
// AVQueuedSampleBufferRendering since iOS 11). Without one the layer has no
// timebase and shows every frame as soon as it is enqueued: a paused preview
// on iOS 16 ran its picture to the end of what was fed.
static id<AVQueuedSampleBufferRendering> LayerRenderer(AVSampleBufferDisplayLayer* display) {
  if (@available(iOS 17.0, macOS 14.0, *)) {
    return display.sampleBufferRenderer;
  }
  return display;
}

// Adds the layer's renderer to `synchronizer` (replacing the one attached
// before); `attached` holds the retained renderer.
static bool AttachLayerToSynchronizer(void* synchronizer, void* layer,
                                      void** attached) {
  auto* sync = (__bridge AVSampleBufferRenderSynchronizer*)synchronizer;
  auto* display = (__bridge AVSampleBufferDisplayLayer*)layer;
  if (sync == nil || display == nil) return false;
  id<AVQueuedSampleBufferRendering> next = LayerRenderer(display);
  if (next == nil) return false;
  id<AVQueuedSampleBufferRendering> prev = (__bridge id<AVQueuedSampleBufferRendering>)*attached;
  if (prev == next) return true;
  if (prev != nil) {
    [sync removeRenderer:prev atTime:sync.currentTime completionHandler:nil];
    CFRelease(*attached);
    *attached = nullptr;
  }
  [sync addRenderer:next];
  *attached = (__bridge_retained void*)next;
  return true;
}

// The rate last asked of a synchronizer, by its clock or by the audio
// renderer's Start / Pause. The synchronizer's own `rate` is no record of it:
// it applies a change asynchronously, and right after a second change it can
// still read the first one's rate.
static const void* const kRequestedRateKey = &kRequestedRateKey;

static void RequestRate(AVSampleBufferRenderSynchronizer* sync, float rate, CMTime time) {
  objc_setAssociatedObject(sync, kRequestedRateKey, @(rate), OBJC_ASSOCIATION_RETAIN);
  [sync setRate:rate time:time];
}

static bool RateRequested(AVSampleBufferRenderSynchronizer* sync, float rate) {
  NSNumber* last = objc_getAssociatedObject(sync, kRequestedRateKey);
  return last != nil && last.floatValue == rate;
}

// The synchronizer's rate is also the player's clock: the preview and the mixer
// set it with SynchronizerClock::SetRate right before they start or pause the
// sound. Start and Pause change it only when the clock has not, and keep the
// synchronizer's time. A second `setRate:time:` straight after the clock's,
// which set the time again while the first change was still being applied,
// now and then left the synchronizer at rate 1 with its timebase stopped: after
// a live hold the position froze until the resync seek.
void SampleBufferAudioRenderer::Start() {
  auto* sync = (__bridge AVSampleBufferRenderSynchronizer*)synchronizer_;
  if (sync && !RateRequested(sync, 1.0f)) RequestRate(sync, 1.0f, kCMTimeInvalid);
}

void SampleBufferAudioRenderer::Pause() {
  auto* sync = (__bridge AVSampleBufferRenderSynchronizer*)synchronizer_;
  if (sync && !RateRequested(sync, 0.0f)) RequestRate(sync, 0.0f, kCMTimeInvalid);
}

void SampleBufferAudioRenderer::Flush(uint64_t) {
  auto* ar = (__bridge AVSampleBufferAudioRenderer*)renderer_;
  [ar flush];
  queued_ = 0;
  writtenEndUs_ = 0;
}

void SampleBufferAudioRenderer::SetVolume(float v) {
  auto* ar = (__bridge AVSampleBufferAudioRenderer*)renderer_;
  ar.volume = v;
}

int SampleBufferAudioRenderer::Write(const float* data, int frames, int64_t ptsUs) {
  auto* ar = (__bridge AVSampleBufferAudioRenderer*)renderer_;
  CMAudioFormatDescriptionRef fmt = (CMAudioFormatDescriptionRef)formatDesc_;
  if (ar == nil || fmt == nullptr || frames <= 0) return 0;
  // A renderer that failed (its output went away, media services were reset)
  // takes nothing more: the player goes on without sound (outputFailed).
  if (ar.status == AVQueuedSampleBufferRenderingStatusFailed) {
    if (!failed_) {
      failed_ = true;
      NSString* why = ar.error.localizedDescription ?: @"AVSampleBufferAudioRenderer failed";
      VIDEO_LOGW("video.preview.audio ios renderer failed: %s", why.UTF8String);
      if (onFailed) {
        onFailed(Status::Fail(kErrPreviewAudioOutputFailed, why.UTF8String));
      }
    }
    return -1;
  }
  // Backpressure: the feeder retries a refused chunk. Accepting everything
  // queued the whole decoded track up front (memory grows with the duration).
  if (!ar.isReadyForMoreMediaData) return 0;
  const size_t bytes = static_cast<size_t>(frames * channels_) * sizeof(float);
  void* copy = malloc(bytes);
  if (!copy) return 0;
  memcpy(copy, data, bytes);
  CMBlockBufferRef block = nullptr;
  OSStatus os = CMBlockBufferCreateWithMemoryBlock(
      kCFAllocatorDefault, copy, bytes, kCFAllocatorMalloc, nullptr, 0, bytes, 0,
      &block);
  if (os != noErr || block == nullptr) {
    free(copy);
    return 0;
  }
  CMSampleBufferRef sample = nullptr;
  const size_t one = bytes;
  CMSampleTimingInfo timing;
  timing.duration = CMTimeMake(frames, sampleRate_);
  timing.presentationTimeStamp = CMTimeMake(ptsUs, 1000000);
  timing.decodeTimeStamp = kCMTimeInvalid;
  os = CMSampleBufferCreateReady(kCFAllocatorDefault, block, fmt, frames, 1,
                                 &timing, 1, &one, &sample);
  CFRelease(block);
  if (os != noErr || sample == nullptr) return 0;
  [ar enqueueSampleBuffer:sample];
  CFRelease(sample);
  written_ += frames;
  queued_ = frames;
  writtenEndUs_ = ptsUs + static_cast<int64_t>(frames) * 1000000LL / std::max(sampleRate_, 1);
  return frames;
}

// The synchronizer's time is the media time being heard: everything written is out
// once it passed the end of the last frame. A paused synchronizer holds, so this is
// asked while playing.
bool SampleBufferAudioRenderer::PlayedOut() {
  if (written_ == 0) return true;
  auto* sync = (__bridge AVSampleBufferRenderSynchronizer*)synchronizer_;
  if (sync == nil) return true;
  const double now = CMTimeGetSeconds(sync.currentTime);
  return now * 1e6 >= static_cast<double>(writtenEndUs_);
}

void SampleBufferAudioRenderer::Close() {
  auto* sync = (__bridge AVSampleBufferRenderSynchronizer*)synchronizer_;
  StopWatching();
  if (renderer_) {
    // Out of the synchronizer: a failed renderer left in it must not hold its
    // time, and the synchronizer goes on as the clock without sound.
    auto* ar = (__bridge AVSampleBufferAudioRenderer*)renderer_;
    if (sync != nil) {
      [sync removeRenderer:ar atTime:sync.currentTime completionHandler:nil];
    }
    CFRelease(renderer_);
    renderer_ = nullptr;
  }
  if (synchronizer_) {
    CFRelease(synchronizer_);
    synchronizer_ = nullptr;
  }
  if (formatDesc_) {
    CFRelease((CMFormatDescriptionRef)formatDesc_);
    formatDesc_ = nullptr;
  }
}

// The clock keeps its own reference: the pump thread may still read it after
// SampleBufferAudioRenderer::Close() released the renderer's reference (e.g. a
// preview view detaching while playback runs) — a borrowed pointer crashed in
// objc_retain from NowMediaUs().
SynchronizerClock::SynchronizerClock(void* synchronizer, bool audioMastered)
    : synchronizer_(synchronizer), audioMastered_(audioMastered) {
  if (synchronizer_) CFRetain(synchronizer_);
}

std::unique_ptr<SynchronizerClock> SynchronizerClock::CreateStandalone() {
  AVSampleBufferRenderSynchronizer* sync =
      [[AVSampleBufferRenderSynchronizer alloc] init];
  if (sync == nil) return nullptr;
  return std::make_unique<SynchronizerClock>((__bridge void*)sync, false);
}

bool SynchronizerClock::AttachVideoLayer(void* layer) {
  return AttachLayerToSynchronizer(synchronizer_, layer,
                                   &attachedVideoRenderer_);
}

void SynchronizerClock::DetachVideoLayer() {
  if (attachedVideoRenderer_ && synchronizer_) {
    auto* sync = (__bridge AVSampleBufferRenderSynchronizer*)synchronizer_;
    [sync removeRenderer:(__bridge id<AVQueuedSampleBufferRendering>)attachedVideoRenderer_
                  atTime:sync.currentTime
       completionHandler:nil];
  }
  if (attachedVideoRenderer_) {
    CFRelease(attachedVideoRenderer_);
    attachedVideoRenderer_ = nullptr;
  }
}

SynchronizerClock::~SynchronizerClock() {
  DetachVideoLayer();
  if (synchronizer_) {
    CFRelease(synchronizer_);
    synchronizer_ = nullptr;
  }
}

int64_t SynchronizerClock::NowMediaUs() {
  auto* sync = (__bridge AVSampleBufferRenderSynchronizer*)synchronizer_;
  if (sync == nil) return 0;
  CMTime t = sync.currentTime;
  if (!CMTIME_IS_VALID(t) || t.timescale == 0) return 0;
  return static_cast<int64_t>(CMTimeGetSeconds(t) * 1e6);
}

bool SynchronizerClock::Stalled() {
  auto* sync = (__bridge AVSampleBufferRenderSynchronizer*)synchronizer_;
  if (sync == nil) return false;
  NSNumber* asked = objc_getAssociatedObject(sync, kRequestedRateKey);
  return asked != nil && asked.floatValue > 0 && CMTimebaseGetRate(sync.timebase) == 0;
}

bool SynchronizerClock::ContinueWithoutAudio(double rate, int64_t atMediaUs) {
  if (synchronizer_ == nullptr) return false;
  audioMastered_ = false;
  SetRate(rate, atMediaUs);
  return true;
}

void SynchronizerClock::SetRate(double rate, int64_t atMediaUs) {
  auto* sync = (__bridge AVSampleBufferRenderSynchronizer*)synchronizer_;
  if (sync == nil) return;
  CMTime t = CMTimeMake(atMediaUs, 1000000);
  RequestRate(sync, static_cast<float>(rate), t);
}

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx
