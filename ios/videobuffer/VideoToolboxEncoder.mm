#import "VideoToolboxEncoder.h"

#import "VideoLog.h"

#import <Foundation/Foundation.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <VideoToolbox/VideoToolbox.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <functional>
#include <mutex>
#include <vector>

namespace sherpa_onnx {
namespace video {

namespace {

int FpsFromTrack(const VideoTrackInfo& track) {
  if (track.nominalFps.num > 0 && track.nominalFps.den > 0) {
    const int fps =
        (track.nominalFps.num + track.nominalFps.den / 2) / track.nominalFps.den;
    return std::max(1, fps);
  }
  return 30;
}

/** CoreVideo constants for an H.273 description. nullptr: nothing fits, leave
 *  that field unset rather than claim something else. */
CFStringRef CvPrimaries(int v) {
  switch (v) {
    case 1: return kCVImageBufferColorPrimaries_ITU_R_709_2;
    case 5: return kCVImageBufferColorPrimaries_EBU_3213;
    case 6: return kCVImageBufferColorPrimaries_SMPTE_C;
    case 9: return kCVImageBufferColorPrimaries_ITU_R_2020;
    case 12: return kCVImageBufferColorPrimaries_P3_D65;
    default: return nullptr;
  }
}

CFStringRef CvTransfer(int v) {
  switch (v) {
    case 1:
    case 6:
    case 14:
    case 15: return kCVImageBufferTransferFunction_ITU_R_709_2;
    case 7: return kCVImageBufferTransferFunction_SMPTE_240M_1995;
    case 8: return kCVImageBufferTransferFunction_Linear;
    case 13: return kCVImageBufferTransferFunction_sRGB;
    case 16: return kCVImageBufferTransferFunction_SMPTE_ST_2084_PQ;
    case 18: return kCVImageBufferTransferFunction_ITU_R_2100_HLG;
    default: return nullptr;
  }
}

CFStringRef CvMatrix(int v) {
  switch (v) {
    case 1: return kCVImageBufferYCbCrMatrix_ITU_R_709_2;
    case 5:
    case 6: return kCVImageBufferYCbCrMatrix_ITU_R_601_4;
    case 7: return kCVImageBufferYCbCrMatrix_SMPTE_240M_1995;
    case 9:
    case 10: return kCVImageBufferYCbCrMatrix_ITU_R_2020;
    default: return nullptr;
  }
}

void PutBe16(std::vector<uint8_t>* b, uint32_t v) {
  b->push_back(static_cast<uint8_t>(v >> 8));
  b->push_back(static_cast<uint8_t>(v));
}

void PutBe32(std::vector<uint8_t>* b, uint32_t v) {
  PutBe16(b, v >> 16);
  PutBe16(b, v & 0xffff);
}

uint32_t Units(double v, double unit) {
  const double u = v / unit + 0.5;
  return u <= 0 ? 0u : u >= 4294967295.0 ? 4294967295u : static_cast<uint32_t>(u);
}

/** kCMFormatDescriptionExtension_MasteringDisplayColorVolume: 24 bytes, big-endian, G B R order. */
CFDataRef MasteringDisplayData(const HdrStaticInfo& h) {
  std::vector<uint8_t> b;
  const int order[3] = {1, 2, 0};  // G, B, R of R, G, B
  for (int i : order) {
    PutBe16(&b, Units(h.primaries[i * 2], 0.00002));
    PutBe16(&b, Units(h.primaries[i * 2 + 1], 0.00002));
  }
  PutBe16(&b, Units(h.primaries[6], 0.00002));
  PutBe16(&b, Units(h.primaries[7], 0.00002));
  PutBe32(&b, Units(h.maxLuminance, 0.0001));
  PutBe32(&b, Units(h.minLuminance, 0.0001));
  return CFDataCreate(kCFAllocatorDefault, b.data(), static_cast<CFIndex>(b.size()));
}

/** kCMFormatDescriptionExtension_ContentLightLevelInfo: MaxCLL, MaxFALL, big-endian. */
CFDataRef ContentLightData(const HdrStaticInfo& h) {
  std::vector<uint8_t> b;
  PutBe16(&b, static_cast<uint32_t>(std::max(0, std::min(h.maxCll, 65535))));
  PutBe16(&b, static_cast<uint32_t>(std::max(0, std::min(h.maxFall, 65535))));
  return CFDataCreate(kCFAllocatorDefault, b.data(), static_cast<CFIndex>(b.size()));
}

std::vector<uint8_t> CopyBlockBuffer(CMSampleBufferRef sample) {
  std::vector<uint8_t> out;
  CMBlockBufferRef bb = CMSampleBufferGetDataBuffer(sample);
  if (!bb) {
    return out;
  }
  size_t total = CMBlockBufferGetDataLength(bb);
  if (total == 0) {
    return out;
  }
  out.resize(total);
  size_t copied = 0;
  OSStatus st =
      CMBlockBufferCopyDataBytes(bb, 0, total, out.data());
  if (st != noErr) {
    out.clear();
    (void)copied;
  }
  return out;
}

std::vector<uint8_t> ExtractAvcc(CMSampleBufferRef sample, VideoCodec codec) {
  CMFormatDescriptionRef desc = CMSampleBufferGetFormatDescription(sample);
  if (!desc) {
    return {};
  }
  CFStringRef key = codec == VideoCodec::Hevc ? CFSTR("hvcC") : CFSTR("avcC");
  CFDictionaryRef atoms = static_cast<CFDictionaryRef>(
      CMFormatDescriptionGetExtension(
          desc, kCMFormatDescriptionExtension_SampleDescriptionExtensionAtoms));
  if (!atoms) {
    return {};
  }
  CFDataRef data = static_cast<CFDataRef>(CFDictionaryGetValue(atoms, key));
  if (!data) {
    return {};
  }
  const UInt8* ptr = CFDataGetBytePtr(data);
  const CFIndex len = CFDataGetLength(data);
  if (!ptr || len <= 0) {
    return {};
  }
  return std::vector<uint8_t>(ptr, ptr + len);
}

bool SampleIsKey(CMSampleBufferRef sample) {
  CFArrayRef atts = CMSampleBufferGetSampleAttachmentsArray(sample, false);
  if (!atts || CFArrayGetCount(atts) == 0) {
    return true;
  }
  CFDictionaryRef d =
      static_cast<CFDictionaryRef>(CFArrayGetValueAtIndex(atts, 0));
  if (!d) {
    return true;
  }
  CFBooleanRef notSync = static_cast<CFBooleanRef>(
      CFDictionaryGetValue(d, kCMSampleAttachmentKey_NotSync));
  if (notSync == kCFBooleanTrue) {
    return false;
  }
  CFBooleanRef depends = static_cast<CFBooleanRef>(
      CFDictionaryGetValue(d, kCMSampleAttachmentKey_DependsOnOthers));
  if (depends == kCFBooleanTrue) {
    return false;
  }
  return true;
}

}  // namespace

struct VideoToolboxEncoder::Impl {
  VTCompressionSessionRef session = nullptr;
  std::mutex mu;
  std::condition_variable cv;
  std::vector<EncodedPacket> queue;
  std::vector<uint8_t> codecConfig;
  int inFlight = 0;
  bool failed = false;
  /**
   * The session's generation, every frame's `sourceFrameRefcon`: frames of a
   * session that was given up (VideoToolbox invalidated it in the background)
   * come back failed while it is torn down; they are not the new session's.
   */
  uintptr_t generation = 0;
  void* FrameRef() {
    std::lock_guard<std::mutex> lock(mu);
    return reinterpret_cast<void*>(generation);
  }
  int width = 0;
  int height = 0;
  int fps = 30;
  VideoCodec codec = VideoCodec::H264;
  ColorDescription color;
  /** Makes `session` (again after VideoToolbox invalidated it, kVTInvalidSessionErr). */
  std::function<OSStatus()> createSession;
  CFDictionaryRef spec = nullptr;
  CFDictionaryRef source = nullptr;
  /**
   * The session was recreated: the next frame is a forced keyframe, and the
   * stream continues only when the new parameter sets equal the old ones
   * (the muxer has the old ones in its header); else the export starts over.
   */
  bool recreated = false;
  std::vector<uint8_t> configBefore;
  bool restart = false;
  /**
   * E25 `dolbyVision: 'regenerate'` (iOS 18 / macOS 15): Dolby Vision
   * per-frame metadata analysed from each rendered pool buffer and attached to
   * it; VideoToolbox writes it as RPU NAL units (8.4 on an HLG stream).
   */
  CFTypeRef dvGen = nullptr;

  ~Impl() {
    if (spec) CFRelease(spec);
    if (source) CFRelease(source);
    if (dvGen) CFRelease(dvGen);
  }

  static void Callback(void* outputCallbackRefCon, void* sourceFrameRefCon,
                       OSStatus status, VTEncodeInfoFlags /*infoFlags*/,
                       CMSampleBufferRef sampleBuffer) {
    auto* impl = static_cast<Impl*>(outputCallbackRefCon);
    std::lock_guard<std::mutex> lock(impl->mu);
    // A frame of a session given up: neither in flight nor a failure of this one.
    if (reinterpret_cast<uintptr_t>(sourceFrameRefCon) != impl->generation) return;
    impl->inFlight = std::max(0, impl->inFlight - 1);
    if (status != noErr || sampleBuffer == nullptr) {
      impl->failed = true;
      impl->cv.notify_all();
      return;
    }
    if (impl->codecConfig.empty()) {
      impl->codecConfig = ExtractAvcc(sampleBuffer, impl->codec);
      if (impl->recreated && !impl->codecConfig.empty()) {
        impl->restart = impl->codecConfig != impl->configBefore;
        impl->recreated = false;
      }
    }
    EncodedPacket pkt;
    pkt.payload = CopyBlockBuffer(sampleBuffer);
    const CMTime pts = CMSampleBufferGetPresentationTimeStamp(sampleBuffer);
    if (CMTIME_IS_VALID(pts) && pts.timescale > 0) {
      pkt.ptsUs = pts.value * 1000000LL / pts.timescale;
    }
    pkt.dtsUs = pkt.ptsUs;
    if (SampleIsKey(sampleBuffer)) {
      pkt.flags = kSampleKey;
    }
    if (!pkt.payload.empty()) {
      impl->queue.push_back(std::move(pkt));
    }
    impl->cv.notify_all();
  }

  void DrainLocked(std::vector<EncodedPacket>* out) {
    if (out) {
      out->insert(out->end(), queue.begin(), queue.end());
    }
    queue.clear();
  }
};

VideoToolboxEncoder::VideoToolboxEncoder()
    : VideoToolboxEncoder(Mode::Hardware) {}
VideoToolboxEncoder::VideoToolboxEncoder(Mode mode) : mode_(mode) {}
VideoToolboxEncoder::~VideoToolboxEncoder() { Close(); }

Status VideoToolboxEncoder::Configure(const VideoTrackInfo& track, int bitrate) {
  Close();
  if (track.codec == VideoCodec::Vp9) {
    return Status::Fail(kErrEncoderUnavailable, "no VT VP9");
  }
  if (track.codedWidth <= 0 || track.codedHeight <= 0) {
    return Status::Fail(kErrInvalidArgument, "encoder size");
  }
  if (mode_ == Mode::Software) {
    // Below iOS 17.4 VideoToolbox cannot be asked for its software encoder: a
    // session would pick the hardware one.
    bool osAtLeast174 = false;
    if (@available(iOS 17.4, *)) {
      osAtLeast174 = true;
    }
    const Status gate = VtSoftwareEncodeOsGate(osAtLeast174, VideoCodecName(track.codec));
    if (!gate.ok) return gate;
  }
  impl_ = std::make_unique<Impl>();
  impl_->width = track.codedWidth;
  impl_->height = track.codedHeight;
  impl_->codec = track.codec;
  impl_->fps = FpsFromTrack(track);
  impl_->color = track.color;

  CMVideoCodecType codecType = track.codec == VideoCodec::Hevc
                                   ? kCMVideoCodecType_HEVC
                                   : kCMVideoCodecType_H264;
  CFMutableDictionaryRef spec = CFDictionaryCreateMutable(
      kCFAllocatorDefault, 1, &kCFTypeDictionaryKeyCallBacks,
      &kCFTypeDictionaryValueCallBacks);
#if defined(__IPHONE_17_4)
  if (@available(iOS 17.4, *)) {
    if (mode_ == Mode::Hardware) {
      CFDictionarySetValue(
          spec,
          kVTVideoEncoderSpecification_RequireHardwareAcceleratedVideoEncoder,
          kCFBooleanTrue);
    } else {
      CFDictionarySetValue(
          spec,
          kVTVideoEncoderSpecification_EnableHardwareAcceleratedVideoEncoder,
          kCFBooleanFalse);
    }
  }
#endif
  const bool pool = input_ == EncoderInput::PixelBufferPool;
  // Buffer input keeps today's rule (8-bit NV12 whatever the track says);
  // only the pool takes 10-bit (x420, HEVC Main10).
  const bool tenBit = pool && track.bitDepth > 8;
  if (tenBit && track.codec != VideoCodec::Hevc) {
    CFRelease(spec);
    impl_.reset();
    return Status::Fail(kErrCodecUnsupported, "10-bit VT output needs HEVC Main10");
  }
  // Pool input: the buffers the compositor renders into. Both planes are
  // ours (our matrix), so the format is YUV in the output's range.
  // Buffer input takes its pixel buffers from the session's pool as well (no
  // CVPixelBufferCreate per frame); it is NV12 in the track's range.
  NSDictionary* source = nil;
  {
    const bool full = track.color.range == 2;
    const OSType fmt = tenBit ? (full ? kCVPixelFormatType_420YpCbCr10BiPlanarFullRange
                                      : kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange)
                              : (full ? kCVPixelFormatType_420YpCbCr8BiPlanarFullRange
                                      : kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange);
    source = @{
      (id)kCVPixelBufferPixelFormatTypeKey : @(fmt),
      (id)kCVPixelBufferWidthKey : @(track.codedWidth),
      (id)kCVPixelBufferHeightKey : @(track.codedHeight),
      (id)kCVPixelBufferIOSurfacePropertiesKey : @{},
      (id)kCVPixelBufferMetalCompatibilityKey : @YES,
    };
  }
  // The session is made here and again after VideoToolbox invalidated it
  // (iOS: the app was in the background, kVTInvalidSessionErr).
  // The impl owns both dictionaries for as long as it may recreate the session.
  impl_->spec = spec;
  impl_->source = source ? static_cast<CFDictionaryRef>(CFBridgingRetain(source)) : nullptr;
  Impl* impl = impl_.get();
  CFDictionaryRef sourceRef = impl_->source;
  impl_->createSession = [impl, track, bitrate, codecType, spec, sourceRef,
                          tenBit]() -> OSStatus {
    VTCompressionSessionRef session = nullptr;
    OSStatus st = VTCompressionSessionCreate(
        kCFAllocatorDefault, track.codedWidth, track.codedHeight, codecType,
        spec, sourceRef, nullptr, &Impl::Callback, impl, &session);
    if (st != noErr || session == nullptr) {
      return st != noErr ? st : kVTParameterErr;
    }
    {
      std::lock_guard<std::mutex> lock(impl->mu);
      impl->session = session;
    }

    const int br = bitrate > 0 ? bitrate : 2'000'000;
    CFNumberRef brNum =
        CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &br);
    VTSessionSetProperty(session, kVTCompressionPropertyKey_AverageBitRate, brNum);
    CFRelease(brNum);

    const int fps = impl->fps;
    CFNumberRef fpsNum =
        CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &fps);
    VTSessionSetProperty(session, kVTCompressionPropertyKey_ExpectedFrameRate,
                         fpsNum);
    CFRelease(fpsNum);

    VTSessionSetProperty(session, kVTCompressionPropertyKey_AllowFrameReordering,
                         kCFBooleanFalse);
    VTSessionSetProperty(session, kVTCompressionPropertyKey_RealTime,
                         kCFBooleanFalse);
    if (track.codec == VideoCodec::Hevc) {
      VTSessionSetProperty(session, kVTCompressionPropertyKey_ProfileLevel,
                           tenBit ? kVTProfileLevel_HEVC_Main10_AutoLevel
                                  : kVTProfileLevel_HEVC_Main_AutoLevel);
    } else {
      VTSessionSetProperty(session, kVTCompressionPropertyKey_ProfileLevel,
                           kVTProfileLevel_H264_Baseline_AutoLevel);
    }
    const int gop = fps;
    CFNumberRef gopNum =
        CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &gop);
    VTSessionSetProperty(session, kVTCompressionPropertyKey_MaxKeyFrameInterval,
                         gopNum);
    CFRelease(gopNum);
    // Colour description: the session properties make VideoToolbox write it into
    // the bitstream VUI and the format description (colr atom); the same values
    // are attached to every pixel buffer in Encode(). Range follows the pixel
    // format of those buffers.
    if (CFStringRef v = CvPrimaries(track.color.primaries)) {
      VTSessionSetProperty(session, kVTCompressionPropertyKey_ColorPrimaries, v);
    }
    if (CFStringRef v = CvTransfer(track.color.transfer)) {
      VTSessionSetProperty(session, kVTCompressionPropertyKey_TransferFunction, v);
    }
    if (CFStringRef v = CvMatrix(track.color.matrix)) {
      VTSessionSetProperty(session, kVTCompressionPropertyKey_YCbCrMatrix, v);
    }
    // E25 keep-HDR: SMPTE ST 2086 mastering display and CTA-861.3 content
    // light level (SEI in the bitstream, mdcv / clli in the format description).
    if (tenBit && track.hdr.hasMastering) {
      CFDataRef mdcv = MasteringDisplayData(track.hdr);
      VTSessionSetProperty(session, kVTCompressionPropertyKey_MasteringDisplayColorVolume, mdcv);
      CFRelease(mdcv);
    }
    if (tenBit && track.hdr.hasContentLight) {
      CFDataRef clli = ContentLightData(track.hdr);
      VTSessionSetProperty(session, kVTCompressionPropertyKey_ContentLightLevelInfo, clli);
      CFRelease(clli);
    }
    if (tenBit && impl->dvGen != nullptr) {
      VTSessionSetProperty(session, kVTCompressionPropertyKey_HDRMetadataInsertionMode,
                           kVTHDRMetadataInsertionMode_Auto);
    }
    VTCompressionSessionPrepareToEncodeFrames(session);
    return noErr;
  };
  if (tenBit && track.dolbyVision.profile == 8 && track.color.transfer == 18) {
    if (@available(iOS 18.0, macOS 15.0, *)) {
      VTHDRPerFrameMetadataGenerationSessionRef gen = nullptr;
      NSDictionary* opts = @{
        (id)kVTHDRPerFrameMetadataGenerationOptionsKey_HDRFormats :
            @[ (id)kVTHDRPerFrameMetadataGenerationHDRFormatType_DolbyVision ]
      };
      const float fps = static_cast<float>(impl_->fps);
      if (VTHDRPerFrameMetadataGenerationSessionCreate(kCFAllocatorDefault, fps,
                                                       (__bridge CFDictionaryRef)opts,
                                                       &gen) == noErr &&
          gen != nullptr) {
        impl_->dvGen = gen;
      }
    }
  }
  const OSStatus created = impl_->createSession();
  if (created != noErr) {
    impl_.reset();
    return Status::Fail(kErrEncoderUnavailable, "VTCompressionSessionCreate");
  }
  VTCompressionSessionRef session = impl_->session;
  const int br = bitrate > 0 ? bitrate : 2'000'000;
  const int fps = impl_->fps;
  VIDEO_LOGI("video.encode vt %dx%d fps=%d bitrate=%d", track.codedWidth,
             track.codedHeight, fps, br);
#if defined(__IPHONE_17_4)
  if (@available(iOS 17.4, *)) {
    CFTypeRef used = nullptr;
    const OSStatus pst = VTSessionCopyProperty(
        session, kVTCompressionPropertyKey_UsingHardwareAcceleratedVideoEncoder,
        kCFAllocatorDefault, &used);
    int hw = -1;
    if (pst == noErr && used != nullptr) {
      hw = (used == kCFBooleanTrue) ? 1 : 0;
      CFRelease(used);
    }
    VIDEO_LOGI("codec.vt encode hw=%d", hw);
  }
#endif
  return Status::Ok();
}

bool VideoToolboxEncoder::SetInputMode(EncoderInput mode) {
  if (impl_ != nullptr || mode == EncoderInput::Surface) {
    return false;
  }
  input_ = mode;
  return true;
}

void* VideoToolboxEncoder::pixelBufferPool() const {
  if (!impl_ || input_ != EncoderInput::PixelBufferPool) {
    return nullptr;
  }
  // Not cached: VideoToolbox may replace its pool (a stale ref crashed in G0),
  // and the session itself is replaced after an invalidation. Unretained:
  // only for a look; buffers come from `CreatePoolPixelBuffer`.
  std::lock_guard<std::mutex> lock(impl_->mu);
  return impl_->session ? VTCompressionSessionGetPixelBufferPool(impl_->session) : nullptr;
}

void* VideoToolboxEncoder::CreatePoolPixelBuffer() {
  if (!impl_ || input_ != EncoderInput::PixelBufferPool) {
    return nullptr;
  }
  // Under the lock RecreateSession takes before it invalidates the session: the
  // pool (owned by the session, not retained by us) cannot go away meanwhile.
  std::lock_guard<std::mutex> lock(impl_->mu);
  if (!impl_->session) return nullptr;
  CVPixelBufferPoolRef pool = VTCompressionSessionGetPixelBufferPool(impl_->session);
  if (pool == nullptr) return nullptr;
  CVPixelBufferRef buffer = nullptr;
  if (CVPixelBufferPoolCreatePixelBuffer(kCFAllocatorDefault, pool, &buffer) != kCVReturnSuccess) {
    return nullptr;
  }
  return buffer;
}

Status VideoToolboxEncoder::EncodePixelBuffer(void* pixelBuffer, int64_t ptsUs,
                                              std::vector<EncodedPacket>* out) {
  // `out` may be null: the caller collects the packets with DrainAvailable
  // (the compositor hands buffers over on another thread than it drains on).
  if (!impl_ || !impl_->session || input_ != EncoderInput::PixelBufferPool) {
    return Status::Fail(kErrComposeInternal, "vt encoder has no pool input");
  }
  auto* pb = static_cast<CVPixelBufferRef>(pixelBuffer);
  if (pb == nullptr || static_cast<int>(CVPixelBufferGetWidth(pb)) != impl_->width ||
      static_cast<int>(CVPixelBufferGetHeight(pb)) != impl_->height) {
    return Status::Fail(kErrInvalidArgument, "vt pixel buffer size");
  }
  if (CFStringRef v = CvPrimaries(impl_->color.primaries)) {
    CVBufferSetAttachment(pb, kCVImageBufferColorPrimariesKey, v, kCVAttachmentMode_ShouldPropagate);
  }
  if (CFStringRef v = CvTransfer(impl_->color.transfer)) {
    CVBufferSetAttachment(pb, kCVImageBufferTransferFunctionKey, v,
                          kCVAttachmentMode_ShouldPropagate);
  }
  if (CFStringRef v = CvMatrix(impl_->color.matrix)) {
    CVBufferSetAttachment(pb, kCVImageBufferYCbCrMatrixKey, v, kCVAttachmentMode_ShouldPropagate);
  }
  if (impl_->dvGen != nullptr) {
    if (@available(iOS 18.0, macOS 15.0, *)) {
      VTHDRPerFrameMetadataGenerationSessionAttachMetadata(
          (VTHDRPerFrameMetadataGenerationSessionRef)impl_->dvGen, pb, false);
    }
  }
  {
    // Bounded in flight: VideoToolbox keeps every frame it was given.
    std::unique_lock<std::mutex> lock(impl_->mu);
    impl_->cv.wait_for(lock, std::chrono::milliseconds(4000), [&] {
      return impl_->inFlight < kMaxPoolFramesInFlight || impl_->failed;
    });
    if (impl_->failed) {
      return Status::Fail(kErrEncodeFailed, "vt callback");
    }
    if (impl_->inFlight >= kMaxPoolFramesInFlight) {
      return Status::Fail(kErrEncodeFailed, "vt encoder stalled");
    }
    impl_->inFlight++;
    if (out != nullptr) impl_->DrainLocked(out);
  }
  OSStatus st = VTCompressionSessionEncodeFrame(impl_->session, pb, CMTimeMake(ptsUs, 1000000),
                                                kCMTimeInvalid, nullptr, impl_->FrameRef(), nullptr);
  if (st == kVTInvalidSessionErr && RecreateSession()) {
    // A fresh session starts with a keyframe and its own parameter sets.
    NSDictionary* key = @{(id)kVTEncodeFrameOptionKey_ForceKeyFrame : @YES};
    st = VTCompressionSessionEncodeFrame(impl_->session, pb, CMTimeMake(ptsUs, 1000000),
                                         kCMTimeInvalid, (__bridge CFDictionaryRef)key,
                                         impl_->FrameRef(), nullptr);
  }
  if (st != noErr) {
    std::lock_guard<std::mutex> lock(impl_->mu);
    impl_->inFlight = std::max(0, impl_->inFlight - 1);
    return Status::Fail(kErrEncodeFailed, "VTCompressionSessionEncodeFrame");
  }
  return Status::Ok();
}

bool VideoToolboxEncoder::RecreateSession() {
  if (!impl_ || !impl_->createSession) return false;
  VIDEO_LOGW("video.encode vt session invalidated (background); recreating it");
  VTCompressionSessionRef dead = nullptr;
  {
    std::lock_guard<std::mutex> lock(impl_->mu);
    dead = impl_->session;
    impl_->session = nullptr;
    // From here the dead session's frames are ignored (they come back while it is torn down).
    ++impl_->generation;
  }
  if (dead) {
    VTCompressionSessionInvalidate(dead);
    CFRelease(dead);
  }
  {
    std::lock_guard<std::mutex> lock(impl_->mu);
    // Frames inside the dead session will not come back as the new one's, and
    // a failure it reported is not the new session's.
    impl_->failed = false;
    impl_->inFlight = 1;  // the frame about to be encoded again
    impl_->configBefore = impl_->codecConfig;
    impl_->codecConfig.clear();
    impl_->recreated = true;
    ++recreations_;
  }
  return impl_->createSession() == noErr;
}

void VideoToolboxEncoder::InvalidateSessionForTest() {
  if (!impl_) return;
  VTCompressionSessionRef s = nullptr;
  {
    std::lock_guard<std::mutex> lock(impl_->mu);
    s = impl_->session;
  }
  // Outside the lock: frames still inside come back through the callback now.
  if (s) VTCompressionSessionInvalidate(s);
}

Status VideoToolboxEncoder::DrainAvailable(std::vector<EncodedPacket>* out) {
  if (input_ != EncoderInput::PixelBufferPool) {
    return Status::Ok();  // buffer input drains inside Encode
  }
  if (!impl_ || out == nullptr) {
    return Status::Fail(kErrEncoderUnavailable, "vt encoder");
  }
  std::lock_guard<std::mutex> lock(impl_->mu);
  if (impl_->failed) {
    return Status::Fail(kErrEncodeFailed, "vt callback");
  }
  if (impl_->restart) {
    return Status::Fail(kErrExportRestart,
                        "the recreated VideoToolbox session has other parameter sets");
  }
  impl_->DrainLocked(out);
  return Status::Ok();
}

Status VideoToolboxEncoder::Encode(const RawFrame& frame,
                                   std::vector<EncodedPacket>* out) {
  if (!impl_ || !impl_->session || out == nullptr) {
    return Status::Fail(kErrEncoderUnavailable, "vt encoder");
  }
  if (input_ != EncoderInput::Buffers) {
    return Status::Fail(kErrComposeInternal, "Encode needs buffer input");
  }
  if (frame.nv12.width != impl_->width || frame.nv12.height != impl_->height ||
      frame.nv12.y.data == nullptr || frame.nv12.uv.data == nullptr) {
    return Status::Fail(kErrInvalidArgument, "vt nv12 size");
  }

  // A buffer of the session's own pool (asked for every frame: VideoToolbox
  // may replace it), not a new CVPixelBuffer per frame.
  CVPixelBufferPoolRef pool = VTCompressionSessionGetPixelBufferPool(impl_->session);
  CVPixelBufferRef pb = nullptr;
  if (pool == nullptr ||
      CVPixelBufferPoolCreatePixelBuffer(kCFAllocatorDefault, pool, &pb) != kCVReturnSuccess ||
      pb == nullptr) {
    return Status::Fail(kErrEncodeFailed, "CVPixelBufferPoolCreatePixelBuffer");
  }
  if (CFStringRef v = CvPrimaries(impl_->color.primaries)) {
    CVBufferSetAttachment(pb, kCVImageBufferColorPrimariesKey, v,
                          kCVAttachmentMode_ShouldPropagate);
  }
  if (CFStringRef v = CvTransfer(impl_->color.transfer)) {
    CVBufferSetAttachment(pb, kCVImageBufferTransferFunctionKey, v,
                          kCVAttachmentMode_ShouldPropagate);
  }
  if (CFStringRef v = CvMatrix(impl_->color.matrix)) {
    CVBufferSetAttachment(pb, kCVImageBufferYCbCrMatrixKey, v,
                          kCVAttachmentMode_ShouldPropagate);
  }
  CVPixelBufferLockBaseAddress(pb, 0);
  uint8_t* yDst = static_cast<uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(pb, 0));
  uint8_t* uvDst =
      static_cast<uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(pb, 1));
  const size_t yStride = CVPixelBufferGetBytesPerRowOfPlane(pb, 0);
  const size_t uvStride = CVPixelBufferGetBytesPerRowOfPlane(pb, 1);
  for (int row = 0; row < impl_->height; ++row) {
    std::memcpy(yDst + static_cast<size_t>(row) * yStride,
                frame.nv12.y.data +
                    static_cast<size_t>(row) *
                        static_cast<size_t>(frame.nv12.y.stride),
                static_cast<size_t>(impl_->width));
  }
  const int uvH = (impl_->height + 1) / 2;
  for (int row = 0; row < uvH; ++row) {
    std::memcpy(uvDst + static_cast<size_t>(row) * uvStride,
                frame.nv12.uv.data +
                    static_cast<size_t>(row) *
                        static_cast<size_t>(frame.nv12.uv.stride),
                static_cast<size_t>(impl_->width));
  }
  CVPixelBufferUnlockBaseAddress(pb, 0);

  CMTime pts = CMTimeMake(frame.ptsUs, 1000000);
  {
    std::lock_guard<std::mutex> lock(impl_->mu);
    impl_->inFlight++;
  }
  OSStatus st = VTCompressionSessionEncodeFrame(impl_->session, pb, pts,
                                                kCMTimeInvalid, nullptr,
                                                impl_->FrameRef(), nullptr);
  CVPixelBufferRelease(pb);
  if (st != noErr) {
    std::lock_guard<std::mutex> lock(impl_->mu);
    impl_->inFlight = std::max(0, impl_->inFlight - 1);
    return Status::Fail(kErrEncodeFailed, "VTCompressionSessionEncodeFrame");
  }

  std::unique_lock<std::mutex> lock(impl_->mu);
  impl_->cv.wait_for(lock, std::chrono::milliseconds(2000), [&] {
    return impl_->inFlight == 0 || impl_->failed;
  });
  if (impl_->failed) {
    return Status::Fail(kErrEncodeFailed, "vt callback");
  }
  impl_->DrainLocked(out);
  return Status::Ok();
}

Status VideoToolboxEncoder::Flush(std::vector<EncodedPacket>* out) {
  if (!impl_ || !impl_->session || out == nullptr) {
    return Status::Fail(kErrEncoderUnavailable, "vt flush");
  }
  OSStatus st =
      VTCompressionSessionCompleteFrames(impl_->session, kCMTimeInvalid);
  if (st != noErr) {
    return Status::Fail(kErrEncodeFailed, "VTCompressionSessionCompleteFrames");
  }
  std::unique_lock<std::mutex> lock(impl_->mu);
  impl_->cv.wait_for(lock, std::chrono::milliseconds(4000), [&] {
    return impl_->inFlight == 0 || impl_->failed;
  });
  if (impl_->failed) {
    return Status::Fail(kErrEncodeFailed, "vt flush callback");
  }
  if (impl_->inFlight != 0) {
    // CompleteFrames returned but frames are still outstanding: returning Ok
    // would drop them silently.
    return Status::Fail(kErrEncodeFailed, "vt flush timed out");
  }
  impl_->DrainLocked(out);
  return Status::Ok();
}

void VideoToolboxEncoder::Close() {
  if (!impl_) {
    return;
  }
  if (impl_->session) {
    VTCompressionSessionInvalidate(impl_->session);
    CFRelease(impl_->session);
    impl_->session = nullptr;
  }
  impl_.reset();
}

std::vector<uint8_t> VideoToolboxEncoder::CodecConfig() const {
  if (!impl_) {
    return {};
  }
  std::lock_guard<std::mutex> lock(impl_->mu);
  return impl_->codecConfig.empty() ? impl_->configBefore : impl_->codecConfig;
}

namespace {

/** A 64x64 HEVC Main10 session with x420 sources; `hlg` tags it HLG BT.2020. */
VTCompressionSessionRef CreateMain10Probe(bool hlg, VTCompressionOutputCallback cb, void* ctx) {
  NSDictionary* source = @{
    (id)kCVPixelBufferPixelFormatTypeKey : @(kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange),
    (id)kCVPixelBufferWidthKey : @64,
    (id)kCVPixelBufferHeightKey : @64,
    (id)kCVPixelBufferIOSurfacePropertiesKey : @{},
  };
  VTCompressionSessionRef s = nullptr;
  if (VTCompressionSessionCreate(kCFAllocatorDefault, 64, 64, kCMVideoCodecType_HEVC, nullptr,
                                 (__bridge CFDictionaryRef)source, nullptr, cb, ctx, &s) != noErr ||
      s == nullptr) {
    return nullptr;
  }
  if (VTSessionSetProperty(s, kVTCompressionPropertyKey_ProfileLevel,
                           kVTProfileLevel_HEVC_Main10_AutoLevel) != noErr) {
    VTCompressionSessionInvalidate(s);
    CFRelease(s);
    return nullptr;
  }
  if (hlg) {
    VTSessionSetProperty(s, kVTCompressionPropertyKey_ColorPrimaries,
                         kCVImageBufferColorPrimaries_ITU_R_2020);
    VTSessionSetProperty(s, kVTCompressionPropertyKey_TransferFunction,
                         kCVImageBufferTransferFunction_ITU_R_2100_HLG);
    VTSessionSetProperty(s, kVTCompressionPropertyKey_YCbCrMatrix,
                         kCVImageBufferYCbCrMatrix_ITU_R_2020);
  }
  return s;
}

struct DvProbe {
  bool rpu = false;
  int frames = 0;
};

void DvProbeCallback(void* ctx, void*, OSStatus st, VTEncodeInfoFlags, CMSampleBufferRef sb) {
  auto* p = static_cast<DvProbe*>(ctx);
  if (st != noErr || sb == nullptr) return;
  ++p->frames;
  const std::vector<uint8_t> data = CopyBlockBuffer(sb);
  // Length-prefixed (4) NAL units; HEVC NAL type 62 is the Dolby Vision RPU.
  size_t i = 0;
  while (i + 4 < data.size()) {
    const uint32_t len = (uint32_t(data[i]) << 24) | (uint32_t(data[i + 1]) << 16) |
                         (uint32_t(data[i + 2]) << 8) | data[i + 3];
    i += 4;
    if (len == 0 || len > data.size() - i) break;
    if (((data[i] >> 1) & 0x3f) == 62) p->rpu = true;
    i += len;
  }
}

}  // namespace

bool VideoToolboxHevcMain10Available() {
  static const bool available = [] {
    VTCompressionSessionRef s = CreateMain10Probe(false, nullptr, nullptr);
    if (s == nullptr) return false;
    VTCompressionSessionInvalidate(s);
    CFRelease(s);
    return true;
  }();
  return available;
}

bool VideoToolboxDolbyVisionAvailable() {
  static const bool available = [] {
    if (@available(iOS 18.0, macOS 15.0, *)) {
      VTHDRPerFrameMetadataGenerationSessionRef gen = nullptr;
      NSDictionary* opts = @{
        (id)kVTHDRPerFrameMetadataGenerationOptionsKey_HDRFormats :
            @[ (id)kVTHDRPerFrameMetadataGenerationHDRFormatType_DolbyVision ]
      };
      if (VTHDRPerFrameMetadataGenerationSessionCreate(kCFAllocatorDefault, 30.0f,
                                                       (__bridge CFDictionaryRef)opts,
                                                       &gen) != noErr ||
          gen == nullptr) {
        return false;
      }
      DvProbe probe;
      VTCompressionSessionRef s = CreateMain10Probe(true, &DvProbeCallback, &probe);
      if (s == nullptr) {
        CFRelease(gen);
        return false;
      }
      VTSessionSetProperty(s, kVTCompressionPropertyKey_HDRMetadataInsertionMode,
                           kVTHDRMetadataInsertionMode_Auto);
      for (int f = 0; f < 2; ++f) {
        CVPixelBufferRef pb = nullptr;
        CVPixelBufferPoolRef pool = VTCompressionSessionGetPixelBufferPool(s);
        if (pool == nullptr || CVPixelBufferPoolCreatePixelBuffer(nullptr, pool, &pb) != kCVReturnSuccess) {
          break;
        }
        CVPixelBufferLockBaseAddress(pb, 0);
        for (size_t p = 0; p < CVPixelBufferGetPlaneCount(pb); ++p) {
          std::memset(CVPixelBufferGetBaseAddressOfPlane(pb, p), p == 0 ? 0x60 : 0x80,
                      CVPixelBufferGetBytesPerRowOfPlane(pb, p) * CVPixelBufferGetHeightOfPlane(pb, p));
        }
        CVPixelBufferUnlockBaseAddress(pb, 0);
        CVBufferSetAttachment(pb, kCVImageBufferColorPrimariesKey, kCVImageBufferColorPrimaries_ITU_R_2020,
                              kCVAttachmentMode_ShouldPropagate);
        CVBufferSetAttachment(pb, kCVImageBufferTransferFunctionKey,
                              kCVImageBufferTransferFunction_ITU_R_2100_HLG,
                              kCVAttachmentMode_ShouldPropagate);
        CVBufferSetAttachment(pb, kCVImageBufferYCbCrMatrixKey, kCVImageBufferYCbCrMatrix_ITU_R_2020,
                              kCVAttachmentMode_ShouldPropagate);
        VTHDRPerFrameMetadataGenerationSessionAttachMetadata(gen, pb, f == 0);
        VTCompressionSessionEncodeFrame(s, pb, CMTimeMake(f, 30), CMTimeMake(1, 30), nullptr,
                                        nullptr, nullptr);
        CVPixelBufferRelease(pb);
      }
      VTCompressionSessionCompleteFrames(s, kCMTimeInvalid);
      VTCompressionSessionInvalidate(s);
      CFRelease(s);
      CFRelease(gen);
      return probe.rpu;
    }
    return false;
  }();
  return available;
}

}  // namespace video
}  // namespace sherpa_onnx
