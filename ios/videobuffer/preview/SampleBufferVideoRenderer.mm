#import "SampleBufferVideoRenderer.h"

#import <AVFoundation/AVFoundation.h>
#import <CoreMedia/CoreMedia.h>
#import <VideoToolbox/VideoToolbox.h>

#include "VideoLog.h"
#include "demux/BitstreamUtil.h"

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

SampleBufferVideoRenderer::SampleBufferVideoRenderer() = default;
SampleBufferVideoRenderer::~SampleBufferVideoRenderer() {
  Close();
  SetLayer(nullptr);
}

// The renderer holds its own reference: the view that owns the layer can go
// away (main thread) while a release posts a flush from another thread, and a
// bare pointer then retained freed memory. Configure() calls Close(), so the
// layer is let go in the destructor, not in Close().
void SampleBufferVideoRenderer::SetLayer(void* layer) {
  void* next = layer ? (void*)CFRetain((CFTypeRef)layer) : nullptr;
  void* prev = layer_;
  layer_ = next;
  if (prev) CFRelease((CFTypeRef)prev);
}

Status SampleBufferVideoRenderer::Configure(const VideoTrackInfo& track) {
  Close();
  track_ = track;
  frameUs_ = LateFrameCounter::FrameUs(track);
  if (track.codec == VideoCodec::Vp9) {
    return Status::Fail(kErrDecoderUnavailable, "no VT VP9");
  }
  const CMVideoCodecType codecType =
      track.codec == VideoCodec::Hevc ? kCMVideoCodecType_HEVC
                                      : kCMVideoCodecType_H264;
  if (!VTIsHardwareDecodeSupported(codecType)) {
    return Status::Fail(kErrDecoderUnavailable, "no HW video decode");
  }
  std::vector<std::vector<uint8_t>> sps, pps, vps;
  CMFormatDescriptionRef fmt = nullptr;
  OSStatus os = -1;
  if (track.codec == VideoCodec::Hevc) {
    BitstreamUtil::ExtractHevcParameterSets(track.codecConfig, &vps, &sps, &pps);
    if (vps.empty() || sps.empty() || pps.empty()) {
      return Status::Fail(kErrCodecUnsupported, "hevc params");
    }
    const uint8_t* pVps = vps[0].data();
    const uint8_t* pSps = sps[0].data();
    const uint8_t* pPps = pps[0].data();
    size_t nVps = vps[0].size(), nSps = sps[0].size(), nPps = pps[0].size();
    const uint8_t* params[3] = {pVps, pSps, pPps};
    size_t sizes[3] = {nVps, nSps, nPps};
    os = CMVideoFormatDescriptionCreateFromHEVCParameterSets(
        kCFAllocatorDefault, 3, params, sizes, 4, nullptr, &fmt);
  } else {
    BitstreamUtil::ExtractH264ParameterSets(track.codecConfig, &sps, &pps);
    if (sps.empty() || pps.empty()) {
      return Status::Fail(kErrCodecUnsupported, "avc params");
    }
    const uint8_t* pSps = sps[0].data();
    const uint8_t* pPps = pps[0].data();
    size_t nSps = sps[0].size(), nPps = pps[0].size();
    const uint8_t* params[2] = {pSps, pPps};
    size_t sizes[2] = {nSps, nPps};
    os = CMVideoFormatDescriptionCreateFromH264ParameterSets(
        kCFAllocatorDefault, 2, params, sizes, 4, &fmt);
  }
  if (os != noErr || fmt == nullptr) {
    return Status::Fail(kErrDecoderUnavailable, "format desc");
  }
  formatDesc_ = fmt;
  ResetFirstFrame();
  VIDEO_LOGI("video.preview ios format %dx%d", track.codedWidth, track.codedHeight);
  return Status::Ok();
}

Status SampleBufferVideoRenderer::Submit(const EncodedPacket& pkt, bool displayFlag,
                                         uint64_t gen) {
  gen_ = gen;
  auto* layer = (__bridge AVSampleBufferDisplayLayer*)layer_;
  CMFormatDescriptionRef fmt = (CMFormatDescriptionRef)formatDesc_;
  if (layer == nil || fmt == nullptr) {
    return Status::Fail(kErrTryAgain, "layer not ready");
  }
  if (pkt.payload.empty()) {
    return Status::Fail(kErrPreviewRenderFailed, "empty packet");
  }
  CMBlockBufferRef block = nullptr;
  OSStatus os = CMBlockBufferCreateWithMemoryBlock(
      kCFAllocatorDefault, const_cast<uint8_t*>(pkt.payload.data()),
      pkt.payload.size(), kCFAllocatorNull, nullptr, 0, pkt.payload.size(), 0,
      &block);
  if (os != noErr || block == nullptr) {
    return Status::Fail(kErrPreviewRenderFailed, "block");
  }
  CMSampleBufferRef sample = nullptr;
  const size_t one = pkt.payload.size();
  CMSampleTimingInfo timing;
  timing.duration = CMTimeMake(frameUs_, 1000000);  // the clip's frame duration
  timing.presentationTimeStamp = CMTimeMake(pkt.ptsUs, 1000000);
  timing.decodeTimeStamp = kCMTimeInvalid;
  os = CMSampleBufferCreateReady(kCFAllocatorDefault, block, fmt, 1, 1, &timing,
                                 1, &one, &sample);
  CFRelease(block);
  if (os != noErr || sample == nullptr) {
    return Status::Fail(kErrPreviewRenderFailed, "sample");
  }
  if (!displayFlag) {
    CFArrayRef attachments = CMSampleBufferGetSampleAttachmentsArray(sample, true);
    if (attachments && CFArrayGetCount(attachments) > 0) {
      CFMutableDictionaryRef dict = (CFMutableDictionaryRef)CFArrayGetValueAtIndex(
          attachments, 0);
      CFDictionarySetValue(dict, kCMSampleAttachmentKey_DoNotDisplay,
                           kCFBooleanTrue);
    }
  }
  if (@available(iOS 17.0, macOS 14.0, *)) {
    [layer.sampleBufferRenderer enqueueSampleBuffer:sample];
  } else {
    [layer enqueueSampleBuffer:sample];
  }
  CFRelease(sample);
  if (displayFlag && pkt.ptsUs > lastQueuedPtsUs_) lastQueuedPtsUs_ = pkt.ptsUs;
  if (displayFlag) {
    (void)late_.OnFrame(pkt.ptsUs, frameUs_, MachNowNs(), &stats_);
    if (!firstShown_) {
      if (!queuedForDisplay_ || pkt.ptsUs < lowestQueuedUs_) lowestQueuedUs_ = pkt.ptsUs;
      queuedForDisplay_ = true;
      // The layer shows frames in presentation order: the first one it shows
      // is the lowest pts queued for display, known once the frame the seek
      // lands on is in (every packet shown after it is at or after it).
      // Without a target (a keyframe seek) the first packet is that frame.
      if (expectFirst_ && pkt.ptsUs > expectFirstUs_) {
        if (pastTargetQueued_++ == 0) pastTargetSinceNs_ = MachNowNs();
      }
      if (!expectFirst_ || pkt.ptsUs <= expectFirstUs_ ||
          pastTargetQueued_ >= kFirstFrameMaxFramesPastTarget) {
        ReportFirstFrame();
      }
    }
    if (onFrameShown) onFrameShown(gen_, pkt.ptsUs);
  }
  return Status::Ok();
}

void SampleBufferVideoRenderer::ExpectFirstFrame(int64_t ptsUs) {
  expectFirst_ = true;
  expectFirstUs_ = ptsUs;
}

void SampleBufferVideoRenderer::ReportFirstFrame() {
  firstShown_ = true;
  late_.OnFirstShown(lowestQueuedUs_, &stats_);
  if (onFirstFrameShown) onFirstFrameShown(gen_, lowestQueuedUs_);
}

void SampleBufferVideoRenderer::ResetFirstFrame() {
  firstShown_ = false;
  expectFirst_ = false;
  expectFirstUs_ = 0;
  queuedForDisplay_ = false;
  lowestQueuedUs_ = 0;
  pastTargetQueued_ = 0;
  pastTargetSinceNs_ = 0;
}

bool SampleBufferVideoRenderer::ReadyForMore() const {
  auto* layer = (__bridge AVSampleBufferDisplayLayer*)layer_;
  if (layer == nil) return false;
  if (@available(iOS 17.0, macOS 14.0, *)) {
    return layer.sampleBufferRenderer.isReadyForMoreMediaData;
  }
  return layer.readyForMoreMediaData;
}

void SampleBufferVideoRenderer::Flush(uint64_t gen) {
  gen_ = gen;
  ResetFirstFrame();
  late_.Reset();
  lastQueuedPtsUs_ = 0;
  eosPending_ = false;
  auto* layer = (__bridge AVSampleBufferDisplayLayer*)layer_;
  if (layer == nil) return;
  if (@available(iOS 17.0, macOS 14.0, *)) {
    [layer.sampleBufferRenderer flush];
  } else {
    [layer flush];
  }
}

void SampleBufferVideoRenderer::SignalEos(uint64_t gen) {
  gen_ = gen;
  // The feed ended before the frame the seek lands on was queued (the buffer
  // has no such packet): the lowest frame queued for display is shown first,
  // and the seek settles on it.
  if (!firstShown_ && queuedForDisplay_) ReportFirstFrame();
  eosPending_ = true;
  eosGen_ = gen;
}

void SampleBufferVideoRenderer::Drain(int64_t clockUs, int64_t nowNs, int64_t vsyncNs) {
  (void)vsyncNs;
  const int64_t now = nowNs > 0 ? nowNs : MachNowNs();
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

void SampleBufferVideoRenderer::Close() {
  if (formatDesc_) {
    CFRelease((CMFormatDescriptionRef)formatDesc_);
    formatDesc_ = nullptr;
  }
}

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx
