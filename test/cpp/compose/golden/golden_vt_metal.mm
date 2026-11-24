// G3 on Apple: VideoToolbox (GPU output mode) -> CVMetalTextureCache ->
// renderer -> readback, for the bundled fixtures. Two references:
//  - the same pixel buffer read on the CPU: the import (planes, x420 layout,
//    range, orientation) must be exact, 1 code;
//  - an independent decode (the ffmpeg command line, where there is one, i.e.
//    the macOS host): VideoToolbox is bit-exact, so the whole picture must
//    match within 1 code too. The iOS simulator's H.264 decoder returns wrong
//    chroma (G0), so this tier is only judged on the Mac.
// Packets come from AVAssetReader passthrough, as a demuxer would hand them.

#import <AVFoundation/AVFoundation.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#include <TargetConditionals.h>

#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "PixelBufferFrames.h"
#include "VideoToolboxDecoder.h"
#include "compose/FrameLifetime.h"
#include "compose/GpuDecodeSession.h"
#include "decode/MemoryPacketSource.h"
#include "golden_common.h"

using namespace sherpa_onnx::video;
using namespace sherpa_onnx::video::compose;
using namespace sherpa_onnx::video::compose::golden;

namespace {

constexpr int kMaxFrames = 10;

std::string FixtureDir() {
  if (const char* d = std::getenv("GOLDEN_FIXTURES")) return d;
  return "test/fixtures/videobuffer";
}

struct AppleFixture {
  MemoryPacketSource source;
  VideoTrackInfo track;
};

ColorMatrix MatrixOf(CFStringRef m, int height, int* code) {
  if (m != nullptr && CFEqual(m, kCVImageBufferYCbCrMatrix_ITU_R_709_2)) {
    *code = 1;
    return ColorMatrix::Bt709;
  }
  if (m != nullptr && CFEqual(m, kCVImageBufferYCbCrMatrix_ITU_R_2020)) {
    *code = 9;
    return ColorMatrix::Bt2020;
  }
  if (m != nullptr && CFEqual(m, kCVImageBufferYCbCrMatrix_ITU_R_601_4)) {
    *code = 6;
    return ColorMatrix::Bt601;
  }
  *code = 2;
  return InferColorMatrix(height, ColorMatrix::Bt601, false);
}

/** Reads every video sample (decode order) of `path` with AVAssetReader passthrough. */
bool LoadApple(const std::string& path, AppleFixture* fx, std::string* err) {
  NSURL* url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:path.c_str()]];
  AVURLAsset* asset = [AVURLAsset URLAssetWithURL:url options:nil];
  NSError* e = nil;
  AVAssetReader* reader = [AVAssetReader assetReaderWithAsset:asset error:&e];
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
  NSArray<AVAssetTrack*>* tracks = [asset tracksWithMediaType:AVMediaTypeVideo];
#pragma clang diagnostic pop
  if (reader == nil || tracks.count == 0) {
    *err = "no video track";
    return false;
  }
  AVAssetReaderTrackOutput* out = [AVAssetReaderTrackOutput assetReaderTrackOutputWithTrack:tracks[0]
                                                                            outputSettings:nil];
  [reader addOutput:out];
  if (![reader startReading]) {
    *err = "startReading";
    return false;
  }
  std::vector<EncodedPacket> packets;
  std::vector<SampleEntry> samples;
  VideoTrackInfo& t = fx->track;
  bool haveFormat = false;
  int64_t i = 0;
  while (CMSampleBufferRef sb = [out copyNextSampleBuffer]) {
    CMFormatDescriptionRef fd = CMSampleBufferGetFormatDescription(sb);
    if (!haveFormat && fd != nullptr) {
      haveFormat = true;
      const FourCharCode sub = CMFormatDescriptionGetMediaSubType(fd);
      t.codec = (sub == kCMVideoCodecType_HEVC || sub == 'hev1') ? VideoCodec::Hevc : VideoCodec::H264;
      const CMVideoDimensions dim = CMVideoFormatDescriptionGetDimensions(fd);
      t.codedWidth = t.displayWidth = dim.width;
      t.codedHeight = t.displayHeight = dim.height;
      auto atoms = static_cast<CFDictionaryRef>(CMFormatDescriptionGetExtension(
          fd, kCMFormatDescriptionExtension_SampleDescriptionExtensionAtoms));
      if (atoms != nullptr) {
        auto cfg = static_cast<CFDataRef>(
            CFDictionaryGetValue(atoms, t.codec == VideoCodec::Hevc ? CFSTR("hvcC") : CFSTR("avcC")));
        if (cfg != nullptr) {
          const uint8_t* b = CFDataGetBytePtr(cfg);
          t.codecConfig.assign(b, b + CFDataGetLength(cfg));
        }
      }
      auto matrix = static_cast<CFStringRef>(
          CMFormatDescriptionGetExtension(fd, kCMFormatDescriptionExtension_YCbCrMatrix));
      int code = 2;
      t.matrix = MatrixOf(matrix, t.codedHeight, &code);
      t.color.matrix = code;
      auto full = static_cast<CFBooleanRef>(
          CMFormatDescriptionGetExtension(fd, kCMFormatDescriptionExtension_FullRangeVideo));
      t.range = full != nullptr && CFBooleanGetValue(full) ? ColorRange::Full : ColorRange::Limited;
      auto bits = static_cast<CFNumberRef>(
          CMFormatDescriptionGetExtension(fd, kCMFormatDescriptionExtension_BitsPerComponent));
      int depth = 8;
      if (bits != nullptr) CFNumberGetValue(bits, kCFNumberIntType, &depth);
      t.bitDepth = depth > 8 ? 10 : 8;
      t.nominalFps = {30, 1};
    }
    CMBlockBufferRef bb = CMSampleBufferGetDataBuffer(sb);
    if (bb != nullptr) {
      EncodedPacket p;
      p.payload.resize(CMBlockBufferGetDataLength(bb));
      CMBlockBufferCopyDataBytes(bb, 0, p.payload.size(), p.payload.data());
      p.ptsUs = MicrosFromCMTime(CMSampleBufferGetPresentationTimeStamp(sb));
      p.dtsUs = i;
      CFArrayRef att = CMSampleBufferGetSampleAttachmentsArray(sb, false);
      bool sync = true;
      if (att != nullptr && CFArrayGetCount(att) > 0) {
        auto d = static_cast<CFDictionaryRef>(CFArrayGetValueAtIndex(att, 0));
        sync = !CFDictionaryContainsKey(d, kCMSampleAttachmentKey_NotSync);
      }
      p.flags = sync ? kSampleKey : 0;
      SampleEntry s;
      s.ptsUs = p.ptsUs;
      s.dtsUs = p.dtsUs;
      s.flags = p.flags;
      s.size = static_cast<uint32_t>(p.payload.size());
      samples.push_back(s);
      packets.push_back(std::move(p));
      ++i;
    }
    CFRelease(sb);
  }
  if (packets.empty() || t.codecConfig.empty()) {
    *err = "no samples / no parameter sets";
    return false;
  }
  // The 10-bit fixtures: HEVC Main10 (the format may not carry the depth).
  std::sort(samples.begin(), samples.end(),
            [](const SampleEntry& a, const SampleEntry& b) { return a.ptsUs < b.ptsUs; });
  fx->source.SetTrack(t);
  fx->source.SetPackets(std::move(packets));
  fx->source.mutableTimeline()->AssignImmutable(std::move(samples));
  return true;
}

/** The pixel buffer's planes on the CPU, as normalised samples (8-bit / MSB 16-bit). */
reference::Planes CpuPlanes(CVPixelBufferRef pb, int bitDepth) {
  const int w = static_cast<int>(CVPixelBufferGetWidth(pb));
  const int h = static_cast<int>(CVPixelBufferGetHeight(pb));
  reference::Planes p(w, h);
  CVPixelBufferLockBaseAddress(pb, kCVPixelBufferLock_ReadOnly);
  for (int plane = 0; plane < 2; ++plane) {
    const auto* base = static_cast<const uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(pb, plane));
    const size_t stride = CVPixelBufferGetBytesPerRowOfPlane(pb, plane);
    const int pw = plane == 0 ? w : w / 2, ph = plane == 0 ? h : h / 2, n = plane == 0 ? 1 : 2;
    for (int y = 0; y < ph; ++y) {
      for (int x = 0; x < pw * n; ++x) {
        double v;
        if (bitDepth > 8) {
          uint16_t s;
          std::memcpy(&s, base + y * stride + x * 2, 2);
          v = s / 65535.0;
        } else {
          v = base[y * stride + x] / 255.0;
        }
        (plane == 0 ? p.y : p.uv)[static_cast<size_t>(y) * pw * n + x] = v;
      }
    }
  }
  CVPixelBufferUnlockBaseAddress(pb, kCVPixelBufferLock_ReadOnly);
  return p;
}

/** Frames 0..n-1 of `path` decoded by the ffmpeg command line, native format; empty without ffmpeg. */
std::vector<reference::Planes> FfmpegPlanes(const std::string& path, int w, int h, int bitDepth, int n) {
  std::vector<reference::Planes> out;
#if !TARGET_OS_OSX
  // No subprocesses on iOS (the simulator run): the same-buffer tier only.
  (void)path;
  (void)w;
  (void)h;
  (void)bitDepth;
  (void)n;
  return out;
#else
  if (std::system("command -v ffmpeg >/dev/null 2>&1") != 0) return out;
  const std::string cmd = "ffmpeg -v error -i '" + path + "' -frames:v " + std::to_string(n) +
                          " -f rawvideo -";
  FILE* f = popen(cmd.c_str(), "r");
  if (f == nullptr) return out;
  const int cw = (w + 1) / 2, ch = (h + 1) / 2, bpp = bitDepth > 8 ? 2 : 1;
  const size_t frame = (static_cast<size_t>(w) * h + 2 * static_cast<size_t>(cw) * ch) * bpp;
  std::vector<uint8_t> buf(frame);
  while (static_cast<int>(out.size()) < n && fread(buf.data(), 1, frame, f) == frame) {
    reference::Planes p(w, h);
    auto at = [&](size_t idx) {
      // LSB 10-bit codes become MSB-aligned samples, as the pixel buffer holds them.
      return bpp == 1 ? buf[idx] / 255.0 : ((buf[2 * idx] | (buf[2 * idx + 1] << 8)) << 6) / 65535.0;
    };
    for (size_t k = 0; k < p.y.size(); ++k) p.y[k] = at(k);
    const size_t u0 = static_cast<size_t>(w) * h, v0 = u0 + static_cast<size_t>(cw) * ch;
    for (size_t k = 0; k < static_cast<size_t>(cw) * ch; ++k) {
      p.uv[2 * k] = at(u0 + k);
      p.uv[2 * k + 1] = at(v0 + k);
    }
    out.push_back(std::move(p));
  }
  pclose(f);
  return out;
#endif
}

reference::Image Expected(const Scene& s, const reference::Planes& planes, const VideoTrackInfo& t,
                          ColorRange range, int bitDepth, const GpuCaps& caps) {
  YuvPlaneFormat pf;
  pf.matrix = MatrixCode(t.matrix);
  pf.range = range;
  pf.bitDepth = bitDepth;
  pf.layout = bitDepth > 8 ? PlaneLayout::Msb16 : PlaneLayout::Unorm8;
  YuvToRgbParams params;
  MakeYuvToRgb(pf, &params);
  reference::Image inter = reference::YuvToRgb(planes, params);
  QuantizeTo(&inter, Renderer::IntermediateFormat(caps, TextureFormat::Rgba8, bitDepth));
  return ReferenceRender(s, {&inter}, TextureFormat::Rgba8);
}

Scene FillScene(const VideoTrackInfo& t, int bitDepth, ColorRange range) {
  Scene s;
  s.canvas.width = t.codedWidth;
  s.canvas.height = t.codedHeight;
  Draw d;
  d.source.kind = DrawKind::Video;
  d.source.frameIndex = 0;
  d.source.width = t.codedWidth;
  d.source.height = t.codedHeight;
  d.source.color.matrix = MatrixCode(t.matrix);
  d.source.color.range = range;
  d.source.color.bitDepth = bitDepth;
  d.srcRect = {0, 0, static_cast<double>(t.codedWidth), static_cast<double>(t.codedHeight)};
  d.dst = {t.codedWidth / 2.0, t.codedHeight / 2.0, static_cast<double>(t.codedWidth),
           static_cast<double>(t.codedHeight), 0, false};
  s.draws.push_back(d);
  return s;
}

}  // namespace

TEST(ComposeGoldenVt, FixturesThroughVideoToolbox) {
  GOLDEN_DEVICE_OR_SKIP();
  const char* files[] = {"gpu_colour_bt601.mp4", "gpu_colour_bt709.mp4", "gpu_colour_bt2020.mp4",
                         "gpu_colour_bt709_full.mp4", "gpu_hevc_bt709.mp4", "gpu_hevc10_bt2020.mp4",
                         "gpu_1080p.mp4", "range_full.mp4", "range_limited.mp4", "hevc_main10.mp4",
                         "colour_hevc10_hlg.mp4", "h264_720p_5s_b.mp4", "h264_16x32.mp4"};
  for (const char* file : files) {
    const std::string path = FixtureDir() + "/" + file;
    AppleFixture fx;
    std::string err;
    ASSERT_TRUE(LoadApple(path, &fx, &err)) << file << ": " << err;
    VideoTrackInfo& t = fx.track;
    // Main10 is announced by the parameter sets; AVFoundation may not say.
    if (t.codec == VideoCodec::Hevc && std::string(file).find("10") != std::string::npos) {
      t.bitDepth = 10;
      fx.source.SetTrack(t);
    }
    // Hardware first, software where the hardware decoder declines (tiny
    // pictures), as the codec selector does.
    auto dec = std::make_shared<VideoToolboxDecoder>(VideoToolboxDecoder::Mode::Hardware);
    dec->SetGpuOutput(true);
    if (!dec->Configure(t).ok) {
      dec = std::make_shared<VideoToolboxDecoder>(VideoToolboxDecoder::Mode::Software);
      dec->SetGpuOutput(true);
    }
    dec->Close();
    const ColorRange range = dec->OutputRange(t);
    reference::Planes cpu;
    int depth = 8;
    FrameBinder binder = MakePixelBufferBinder(&dev, t.matrix, range);
    GpuDecodeSession session(&fx.source, &fx.source.timeline(), dec, [&](DecodedRawFrame&& f) {
      depth = f.bitDepth;
      cpu = CpuPlanes(static_cast<CVPixelBufferRef>(f.gpuImage.get()), f.bitDepth);
      return binder(std::move(f));
    });
    const int frames = std::min<int>(kMaxFrames, static_cast<int>(fx.source.sampleCount()));
    const auto independent = FfmpegPlanes(path, t.codedWidth, t.codedHeight, t.bitDepth, frames);
    InFlightFrames inflight;
    Diff worstA, worstB;
    worstA.psnr = worstB.psnr = 200;
    for (int i = 0; i < frames; ++i) {
      auto b = session.Acquire(i);
      ASSERT_TRUE(b.ok()) << file << " frame " << i << ": " << b.status.errorMessage;
      const Scene s = FillScene(t, depth, range);
      auto canvas = renderer.CreateTarget(s.canvas.width, s.canvas.height, TextureFormat::Rgba8);
      ASSERT_TRUE(canvas.ok());
      ASSERT_TRUE(renderer.Render(s, [&](const Draw&) { return &b.value; }, canvas.value).ok);
      Readout gpu;
      ASSERT_TRUE(ReadTarget(dev, canvas.value, &gpu).ok);
      renderer.ReleaseTarget(&canvas.value);
      auto keep = [](Diff* w, const Diff& d) {
        w->maxCodes = std::max(w->maxCodes, d.maxCodes);
        w->psnr = std::min(w->psnr, d.psnr);
        w->overOne += d.overOne;
      };
      keep(&worstA, Compare(gpu, Expected(s, cpu, t, range, depth, dev.caps()).px, 255, true));
      if (static_cast<int>(independent.size()) > i) {
        keep(&worstB,
             Compare(gpu, Expected(s, independent[static_cast<size_t>(i)], t, range, depth, dev.caps()).px,
                     255, true));
      }
      // The lease goes once the readback's submission completed.
      auto fence = dev.Submit();
      inflight.Hold(fence.value, std::move(b.value.lease));
      ASSERT_TRUE(inflight.Drain(dev, 10'000'000).ok);
    }
    const std::string base = std::string("vt ") + file + (depth > 8 ? " x420" : " 420") +
                             (range == ColorRange::Full ? "f" : "v") +
                             (dec->mode() == VideoToolboxDecoder::Mode::Software ? " sw" : "");
    Expect(base + " vs its buffer", worstA, kMaxCodes8, kMinPsnr8);
    if (!independent.empty()) {
      Expect(base + " vs ffmpeg", worstB, kMaxCodes8, kMinPsnr8);
    } else {
      std::printf("GOLDEN %-44s skipped: no ffmpeg here\n", (base + " vs ffmpeg").c_str());
    }
  }
}
