#import "DecodedSampleBufferRenderer.h"

#import "VideoLog.h"

#import <AVFoundation/AVFoundation.h>
#import <CoreVideo/CoreVideo.h>

#include <cstring>

#include <mach/mach_time.h>

#include "FirstFrameBound.h"

namespace {
int64_t MachNowNs() {
  static mach_timebase_info_data_t tb;
  static bool once = false;
  if (!once) {
    mach_timebase_info(&tb);
    once = true;
  }
  return static_cast<int64_t>(mach_absolute_time() * tb.numer / tb.denom);
}
}  // namespace

namespace sherpa_onnx {
namespace video {
namespace preview {

DecodedSampleBufferRenderer::DecodedSampleBufferRenderer() = default;
DecodedSampleBufferRenderer::~DecodedSampleBufferRenderer() { Close(); }

// The renderer holds its own reference: the view that owns the layer can go
// away (main thread) while a release posts a flush from another thread, and a
// bare pointer then retained freed memory in Flush.
void DecodedSampleBufferRenderer::SetLayer(void* layer) {
  void* next = layer ? (void*)CFRetain((CFTypeRef)layer) : nullptr;
  void* prev = layer_;
  layer_ = next;
  if (prev) CFRelease((CFTypeRef)prev);
}

void DecodedSampleBufferRenderer::SetDecoder(
    std::shared_ptr<DecoderBackend> decoder) {
  decoder_ = std::move(decoder);
}

Status DecodedSampleBufferRenderer::Configure(const VideoTrackInfo& track) {
  track_ = track;
  frameUs_ = LateFrameCounter::FrameUs(track);
  if (pool_) {
    CVPixelBufferPoolRelease((CVPixelBufferPoolRef)pool_);
    pool_ = nullptr;
  }
  NSDictionary* attrs = @{
    (id)kCVPixelBufferPixelFormatTypeKey :
        @(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange),
    (id)kCVPixelBufferWidthKey : @(track.codedWidth),
    (id)kCVPixelBufferHeightKey : @(track.codedHeight),
    (id)kCVPixelBufferIOSurfacePropertiesKey : @{},
  };
  CVPixelBufferPoolRef pool = nullptr;
  const CVReturn rc = CVPixelBufferPoolCreate(
      kCFAllocatorDefault, nullptr, (__bridge CFDictionaryRef)attrs, &pool);
  if (rc != kCVReturnSuccess || pool == nullptr) {
    return Status::Fail(kErrPreviewRenderFailed, "pixel pool");
  }
  pool_ = pool;
  if (decoder_) {
    auto st = decoder_->Configure(track);
    if (!st.ok) return st;
  }
  VIDEO_LOGI("video.preview decoded-sbuf %dx%d", track.codedWidth,
             track.codedHeight);
  return Status::Ok();
}

Status DecodedSampleBufferRenderer::EnqueueFrame(const DecodedRawFrame& fr) {
  if (layer_ == nullptr || pool_ == nullptr) {
    return Status::Fail(kErrPreviewRenderFailed, "layer");
  }
  CVPixelBufferRef pix = nullptr;
  const CVReturn rc = CVPixelBufferPoolCreatePixelBuffer(
      kCFAllocatorDefault, (CVPixelBufferPoolRef)pool_, &pix);
  if (rc != kCVReturnSuccess || pix == nullptr) {
    return Status::Fail(kErrPreviewRenderFailed, "pixel");
  }
  CVPixelBufferLockBaseAddress(pix, 0);
  uint8_t* y = (uint8_t*)CVPixelBufferGetBaseAddressOfPlane(pix, 0);
  uint8_t* uv = (uint8_t*)CVPixelBufferGetBaseAddressOfPlane(pix, 1);
  const int ys = (int)CVPixelBufferGetBytesPerRowOfPlane(pix, 0);
  const int uvs = (int)CVPixelBufferGetBytesPerRowOfPlane(pix, 1);
  const int w = fr.view.width;
  const int h = fr.view.height;
  for (int r = 0; r < h; ++r) {
    memcpy(y + (size_t)r * ys, fr.view.y.data + (size_t)r * fr.view.y.stride,
           (size_t)w);
  }
  const int ch = (h + 1) / 2;
  for (int r = 0; r < ch; ++r) {
    memcpy(uv + (size_t)r * uvs,
           fr.view.uv.data + (size_t)r * fr.view.uv.stride, (size_t)w);
  }
  CVPixelBufferUnlockBaseAddress(pix, 0);

  CMVideoFormatDescriptionRef fmt = nullptr;
  OSStatus err = CMVideoFormatDescriptionCreateForImageBuffer(
      kCFAllocatorDefault, pix, &fmt);
  if (err != noErr || fmt == nullptr) {
    CVPixelBufferRelease(pix);
    return Status::Fail(kErrPreviewRenderFailed, "format");
  }
  CMSampleTimingInfo timing;
  timing.duration = kCMTimeInvalid;
  timing.presentationTimeStamp = CMTimeMake(fr.ptsUs, 1000000);
  timing.decodeTimeStamp = kCMTimeInvalid;
  CMSampleBufferRef sample = nullptr;
  err = CMSampleBufferCreateReadyWithImageBuffer(
      kCFAllocatorDefault, pix, fmt, &timing, &sample);
  CFRelease(fmt);
  CVPixelBufferRelease(pix);
  if (err != noErr || sample == nullptr) {
    return Status::Fail(kErrPreviewRenderFailed, "sample");
  }
  AVSampleBufferDisplayLayer* layer =
      (__bridge AVSampleBufferDisplayLayer*)layer_;
  [layer enqueueSampleBuffer:sample];
  CFRelease(sample);
  if (fr.ptsUs > lastQueuedPtsUs_) lastQueuedPtsUs_ = fr.ptsUs;
  (void)late_.OnFrame(fr.ptsUs, frameUs_, MachNowNs(), &stats_);
  if (!firstShown_) {
    if (!queuedForDisplay_ || fr.ptsUs < lowestQueuedUs_) lowestQueuedUs_ = fr.ptsUs;
    queuedForDisplay_ = true;
    // The layer shows frames in presentation order, but a decoder may hand
    // them out in decode order (VideoToolbox does): the first frame shown is
    // the lowest pts queued, known once the frame the seek lands on is in.
    // Without a target (a keyframe seek) the first frame is that frame.
    if (expectFirst_ && fr.ptsUs > expectFirstUs_) {
      if (pastTargetQueued_++ == 0) pastTargetSinceNs_ = MachNowNs();
    }
    if (!expectFirst_ || fr.ptsUs <= expectFirstUs_ ||
        pastTargetQueued_ >= kFirstFrameMaxFramesPastTarget) {
      ReportFirstFrame();
    }
  }
  if (onFrameShown) onFrameShown(gen_, fr.ptsUs);
  return Status::Ok();
}

void DecodedSampleBufferRenderer::ExpectFirstFrame(int64_t ptsUs) {
  expectFirst_ = true;
  expectFirstUs_ = ptsUs;
}

void DecodedSampleBufferRenderer::ReportFirstFrame() {
  firstShown_ = true;
  late_.OnFirstShown(lowestQueuedUs_, &stats_);
  if (onFirstFrameShown) onFirstFrameShown(gen_, lowestQueuedUs_);
}

Status DecodedSampleBufferRenderer::Submit(const EncodedPacket& pkt,
                                           bool displayFlag, uint64_t gen) {
  gen_ = gen;
  if (!decoder_) {
    return Status::Fail(kErrPreviewRenderFailed, "no decoder");
  }
  if (reopenFailed_) {
    return NoteFailure(Status::Fail(
        kErrDecodeFailed,
        "the decoder session was lost and the decoder could not be opened again"));
  }
  auto st = decoder_->Submit(pkt);
  if (!st.ok && IsDecoderSessionLost(st)) {
    // VideoToolbox invalidated the session (the background). The stream is fine: open
    // the decoder again; the player is told (TakeFailure) and seeks, which feeds it from
    // a keyframe. A session that is lost again right away, or a decoder that cannot be
    // opened, fails the player (two renderer failures in a row are an error event).
    VIDEO_LOGW("video.preview decoder session lost, opening it again");
    decoder_->Close();
    auto reopened = decoder_->Configure(track_);
    if (!reopened.ok) {
      reopenFailed_ = true;
      return NoteFailure(Status::Fail(
          kErrDecodeFailed,
          "the decoder session was lost and could not be opened again: " +
              reopened.errorMessage));
    }
    return NoteFailure(Status::Fail(
        kErrDecodeFailed, "the decoder session was lost and was opened again"));
  }
  if (!st.ok && st.errorCode != kErrTryAgain) return st;
  // Shown or hidden by the frame's own packet: the frames that come out now
  // are not this packet's (the decoder's output lags its input by the B-frame
  // reorder and its frame threads).
  if (st.ok) displayByPts_[pkt.ptsUs] = displayFlag;
  const Status shown = EnqueueDecoded();
  if (!shown.ok) return shown;
  return st;
}

Status DecodedSampleBufferRenderer::EnqueueDecoded(bool waitForAll) {
  DecodedRawFrame fr;
  // ReceiveWait: an asynchronous decoder (VideoToolbox) first finishes the
  // frames still in flight.
  while (waitForAll ? decoder_->ReceiveWait(&fr, 0) : decoder_->Receive(&fr)) {
    bool display = true;
    auto it = displayByPts_.find(fr.ptsUs);
    if (it != displayByPts_.end()) {
      display = it->second;
      displayByPts_.erase(it);
    } else if (prerollUntilUs_ > 0 && fr.ptsUs < prerollUntilUs_) {
      display = false;
    }
    if (display) {
      auto st = EnqueueFrame(fr);
      if (!st.ok) return st;
    }
    fr = DecodedRawFrame();
  }
  return Status::Ok();
}

void DecodedSampleBufferRenderer::SetPrerollUntil(int64_t tUs) {
  prerollUntilUs_ = tUs;
}

Status DecodedSampleBufferRenderer::NoteFailure(Status st) {
  std::lock_guard<std::mutex> lock(failureMu_);
  failure_ = st;
  return st;
}

bool DecodedSampleBufferRenderer::TakeFailure(Status* out) {
  std::lock_guard<std::mutex> lock(failureMu_);
  if (!failure_) return false;
  if (out) *out = *failure_;
  failure_.reset();
  return true;
}

// Backpressure from the layer: it presents by its (audio) timebase, so feeding
// everything at once raced ahead of playback.
bool DecodedSampleBufferRenderer::ReadyForMore() const {
  auto* layer = (__bridge AVSampleBufferDisplayLayer*)layer_;
  if (layer == nil) return false;
  if (@available(iOS 17.0, macOS 14.0, *)) {
    return layer.sampleBufferRenderer.isReadyForMoreMediaData;
  }
  return layer.readyForMoreMediaData;
}

void DecodedSampleBufferRenderer::Flush(uint64_t gen) {
  gen_ = gen;
  firstShown_ = false;
  expectFirst_ = false;
  expectFirstUs_ = 0;
  queuedForDisplay_ = false;
  lowestQueuedUs_ = 0;
  pastTargetQueued_ = 0;
  pastTargetSinceNs_ = 0;
  displayByPts_.clear();
  prerollUntilUs_ = 0;
  endSignaled_ = false;
  late_.Reset();
  lastQueuedPtsUs_ = 0;
  eosPending_ = false;
  // The decoder drops the frames of the old position (DecoderBackend::Flush).
  if (decoder_) decoder_->Flush();
  AVSampleBufferDisplayLayer* layer =
      (__bridge AVSampleBufferDisplayLayer*)layer_;
  [layer flush];
}

void DecodedSampleBufferRenderer::SignalEos(uint64_t gen) {
  // The decoder holds the last frames back (reorder, frame threads) until it
  // is told the stream ended: without that, a seek to them never showed a
  // frame and never settled.
  if (decoder_ && !endSignaled_) {
    endSignaled_ = true;
    (void)decoder_->SignalEnd();
    auto st = EnqueueDecoded(/*waitForAll=*/true);
    if (!st.ok) {
      VIDEO_LOGW("video.preview decoded-sbuf end: %s", st.errorMessage.c_str());
    }
  }
  // Every frame is out and the one the seek lands on was not among them (the
  // buffer has no such frame): the lowest frame queued is shown first, and the
  // seek settles on it.
  if (!firstShown_ && queuedForDisplay_) ReportFirstFrame();
  eosPending_ = true;
  eosGen_ = gen;
}

void DecodedSampleBufferRenderer::Drain(int64_t clockUs, int64_t nowNs, int64_t vsyncNs) {
  (void)vsyncNs;
  // Frames an asynchronous decoder finished since the last packet: to the
  // layer now, not only with the next packet (the feeder may have none to
  // give while the layer is full, and the seek's frame would wait).
  if (decoder_ && !reopenFailed_) {
    auto st = EnqueueDecoded();
    if (!st.ok) {
      VIDEO_LOGW("video.preview decoded-sbuf drain: %s", st.errorMessage.c_str());
    }
  }
  const int64_t now = nowNs > 0 ? nowNs : MachNowNs();
  // The frame the seek lands on did not come, the ones after it did.
  if (!firstShown_ && pastTargetQueued_ > 0 && now - pastTargetSinceNs_ >= kFirstFrameMaxWaitNs) {
    ReportFirstFrame();
  }
  late_.OnClock(clockUs, now, &stats_);
  // The layer shows frames by its timebase; "ended" waits until the clock
  // reaches the last queued frame instead of firing when feeding stops.
  if (eosPending_ && clockUs >= lastQueuedPtsUs_) {
    eosPending_ = false;
    if (onEos) onEos(eosGen_);
  }
}

void DecodedSampleBufferRenderer::Close() {
  if (pool_) {
    CVPixelBufferPoolRelease((CVPixelBufferPoolRef)pool_);
    pool_ = nullptr;
  }
  if (decoder_) decoder_->Close();
  SetLayer(nullptr);
}

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx
