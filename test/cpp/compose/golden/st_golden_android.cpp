// G3 device goldens on Android: real decoders -> SurfaceTexture ->
// GL_TEXTURE_EXTERNAL_OES -> renderer -> readback, against the CPU reference of
// an independent decode (ffmpeg on the host, pushed with the fixtures). Also
// the colour probe on every decoder, and the upload path (the same decoder's
// CPU frames through FrameUploader).
//
// A shared library run by StGoldenMain in app_process
// (scripts/compose/run_st_goldens.sh): SurfaceTexture needs a JVM.
//
// Two tiers per frame:
//  - flat regions (the reference planes constant around the pixel): tight, they
//    prove matrix, range, undo and orientation;
//  - the whole frame: a PSNR bound, since chroma upsampling is the driver's.

#include <EGL/egl.h>
#include <fcntl.h>
#include <jni.h>
#include <media/NdkMediaExtractor.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "codec/CodecProfiles.h"
#include "compose/FrameLifetime.h"
#include "compose/FrameUpload.h"
#include "compose/GpuDecodeSession.h"
#include "compose/probe/ProbeClips.h"
#include "decode/MemoryPacketSource.h"
#include "golden_common.h"
#include "platform/android/AMediaCodecDecoder.h"
#include "platform/android/GlesGpuDevice.h"
#include "platform/android/SurfaceTextureInput.h"

namespace sherpa_onnx {
namespace video {
namespace compose {
namespace golden {

std::unique_ptr<GpuDevice> CreateGoldenDevice(std::string* error) {
  auto d = GlesGpuDevice::Create({});
  if (!d.ok()) {
    *error = d.status.errorCode + ": " + d.status.errorMessage;
    return nullptr;
  }
  const GpuCaps& c = d.value->caps();
  std::printf("GPU GLES: %s | %s\n", c.renderer.c_str(), c.version.c_str());
  std::printf("CAPS GL_EXT_YUV_target=%s GL_EXT_color_buffer_float=%s external_essl3=%s\n",
              c.yuvTarget ? "yes" : "no", c.colorBufferFloat ? "yes" : "no",
              c.externalEssl3 ? "yes" : "no");
  return std::unique_ptr<GpuDevice>(d.value.release());
}

namespace {

struct DecoderInfo {
  std::string name;
  std::string mime;
  int minW = 0, maxW = 0, minH = 0, maxH = 0;
  std::vector<int> profiles;
  bool Fits(int w, int h) const { return w >= minW && w <= maxW && h >= minH && h <= maxH; }
  std::string codec() const {
    return mime == "video/hevc" ? "hevc" : mime == "video/avc" ? "h264" : "vp9";
  }
  int maxBitDepth() const { return codec::MaxBitDepthForProfiles(codec(), profiles); }
};

std::string gDir;
std::vector<DecoderInfo> gDecoders;

const char* MimeOf(VideoCodec c) {
  return c == VideoCodec::Hevc ? "video/hevc" : c == VideoCodec::H264 ? "video/avc"
                                                                      : "video/x-vnd.on2.vp9";
}

/** A fixture as the SDK would see it, read with AMediaExtractor, plus its reference. */
struct Fixture {
  std::string file;
  VideoTrackInfo track;
  MemoryPacketSource source;
  /** Reference frames (planar 4:2:0, 8-bit or 16-bit LE), presentation order. */
  std::vector<std::vector<uint8_t>> ref;
};

std::map<std::string, std::string> ReadInfo(const std::string& path) {
  std::map<std::string, std::string> kv;
  std::ifstream f(path);
  std::string line;
  while (std::getline(f, line)) {
    const auto eq = line.find('=');
    if (eq != std::string::npos) kv[line.substr(0, eq)] = line.substr(eq + 1);
  }
  return kv;
}

bool LoadFixture(const std::string& file, Fixture* fx, std::string* err) {
  fx->file = file;
  auto info = ReadInfo(gDir + "/" + file + ".info");
  if (info.empty()) {
    *err = "no .info";
    return false;
  }
  const int fd = open((gDir + "/" + file).c_str(), O_RDONLY);
  if (fd < 0) {
    *err = "open";
    return false;
  }
  const off_t size = lseek(fd, 0, SEEK_END);
  AMediaExtractor* ex = AMediaExtractor_new();
  bool ok = AMediaExtractor_setDataSourceFd(ex, fd, 0, size) == AMEDIA_OK;
  VideoTrackInfo& t = fx->track;
  if (ok) {
    ok = false;
    for (size_t i = 0; i < AMediaExtractor_getTrackCount(ex); ++i) {
      AMediaFormat* f = AMediaExtractor_getTrackFormat(ex, i);
      const char* mime = nullptr;
      AMediaFormat_getString(f, AMEDIAFORMAT_KEY_MIME, &mime);
      if (mime != nullptr && std::string(mime).rfind("video/", 0) == 0) {
        AMediaExtractor_selectTrack(ex, i);
        const std::string m(mime);
        t.codec = m == "video/hevc" ? VideoCodec::Hevc
                                    : m == "video/avc" ? VideoCodec::H264 : VideoCodec::Vp9;
        int32_t w = 0, h = 0;
        AMediaFormat_getInt32(f, AMEDIAFORMAT_KEY_WIDTH, &w);
        AMediaFormat_getInt32(f, AMEDIAFORMAT_KEY_HEIGHT, &h);
        t.codedWidth = t.displayWidth = w;
        t.codedHeight = t.displayHeight = h;
        // Annex-B parameter sets: ApplyCsd passes them through as csd-0.
        for (const char* key : {"csd-0", "csd-1", "csd-2"}) {
          void* data = nullptr;
          size_t n = 0;
          if (AMediaFormat_getBuffer(f, key, &data, &n) && data != nullptr) {
            const auto* b = static_cast<const uint8_t*>(data);
            t.codecConfig.insert(t.codecConfig.end(), b, b + n);
          }
        }
        ok = true;
      }
      AMediaFormat_delete(f);
      if (ok) break;
    }
  }
  std::vector<EncodedPacket> packets;
  std::vector<SampleEntry> samples;
  if (ok) {
    std::vector<uint8_t> buf(4 << 20);
    for (int64_t i = 0;; ++i) {
      const ssize_t n = AMediaExtractor_readSampleData(ex, buf.data(), buf.size());
      if (n < 0) break;
      EncodedPacket p;
      p.ptsUs = AMediaExtractor_getSampleTime(ex);
      p.dtsUs = i;
      p.flags = (AMediaExtractor_getSampleFlags(ex) & AMEDIAEXTRACTOR_SAMPLE_FLAG_SYNC) ? kSampleKey : 0;
      p.payload.assign(buf.begin(), buf.begin() + n);
      SampleEntry s;
      s.ptsUs = p.ptsUs;
      s.dtsUs = p.dtsUs;
      s.size = static_cast<uint32_t>(n);
      s.flags = p.flags;
      samples.push_back(s);
      packets.push_back(std::move(p));
      AMediaExtractor_advance(ex);
    }
  }
  AMediaExtractor_delete(ex);
  close(fd);
  if (!ok || packets.empty()) {
    *err = "extractor";
    return false;
  }
  std::sort(samples.begin(), samples.end(),
            [](const SampleEntry& a, const SampleEntry& b) { return a.ptsUs < b.ptsUs; });
  t.bitDepth = std::stoi(info["bitdepth"]);
  t.color.primaries = std::stoi(info["primaries"]);
  t.color.transfer = std::stoi(info["transfer"]);
  t.color.matrix = std::stoi(info["matrix"]);
  t.color.range = std::stoi(info["range"]);
  t.matrix = info["sdkmatrix"] == "709"    ? ColorMatrix::Bt709
             : info["sdkmatrix"] == "2020" ? ColorMatrix::Bt2020
                                           : ColorMatrix::Bt601;
  t.range = info["sdkrange"] == "full" ? ColorRange::Full : ColorRange::Limited;
  t.nominalFps = {30, 1};
  fx->source.SetTrack(t);
  fx->source.SetPackets(std::move(packets));
  fx->source.mutableTimeline()->AssignImmutable(std::move(samples));
  // Reference frames.
  const int frames = std::stoi(info["frames"]);
  const size_t bpp = t.bitDepth > 8 ? 2 : 1;
  const size_t frameBytes =
      (static_cast<size_t>(t.codedWidth) * t.codedHeight +
       2 * static_cast<size_t>((t.codedWidth + 1) / 2) * ((t.codedHeight + 1) / 2)) * bpp;
  std::ifstream rf(gDir + "/" + file + ".ref.yuv", std::ios::binary);
  for (int i = 0; i < frames; ++i) {
    std::vector<uint8_t> fr(frameBytes);
    if (!rf.read(reinterpret_cast<char*>(fr.data()), static_cast<std::streamsize>(frameBytes))) break;
    fx->ref.push_back(std::move(fr));
  }
  if (fx->ref.empty()) {
    *err = "no reference frames";
    return false;
  }
  return true;
}

/** Reference planes (normalised samples, Lsb16 for 10-bit) of reference frame `i`. */
reference::Planes RefPlanes(const Fixture& fx, size_t i, int* bitDepth) {
  const int w = fx.track.codedWidth, h = fx.track.codedHeight;
  const int cw = (w + 1) / 2, ch = (h + 1) / 2;
  *bitDepth = fx.track.bitDepth;
  const bool ten = *bitDepth > 8;
  const auto& f = fx.ref[i];
  auto at = [&](size_t idx) -> double {
    if (!ten) return f[idx] / 255.0;
    return (f[2 * idx] | (f[2 * idx + 1] << 8)) / 65535.0;
  };
  reference::Planes p(w, h);
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x) p.y[static_cast<size_t>(y) * w + x] = at(static_cast<size_t>(y) * w + x);
  const size_t u0 = static_cast<size_t>(w) * h, v0 = u0 + static_cast<size_t>(cw) * ch;
  for (int y = 0; y < ch; ++y)
    for (int x = 0; x < cw; ++x) {
      p.uv[(static_cast<size_t>(y) * cw + x) * 2] = at(u0 + static_cast<size_t>(y) * cw + x);
      p.uv[(static_cast<size_t>(y) * cw + x) * 2 + 1] = at(v0 + static_cast<size_t>(y) * cw + x);
    }
  return p;
}

/**
 * True where the reference planes are flat around (x, y): 5x5 luma, 3x3 chroma,
 * within one code. `sampleMax`: what one code is in the planes' samples (255
 * for 8-bit, 65535 for the 10-bit LSB-aligned reference planes).
 */
std::vector<bool> FlatMask(const reference::Planes& p, double sampleMax) {
  std::vector<bool> m(static_cast<size_t>(p.width) * p.height, false);
  const int cw = p.width / 2, ch = p.height / 2;
  const double tol = 1.0 / sampleMax + 1e-9;
  constexpr int cr = 1;  // chroma radius in chroma texels
  for (int y = 2; y < p.height - 2; ++y) {
    for (int x = 2; x < p.width - 2; ++x) {
      bool flat = true;
      const double c = p.y[static_cast<size_t>(y) * p.width + x];
      for (int dy = -2; dy <= 2 && flat; ++dy)
        for (int dx = -2; dx <= 2 && flat; ++dx)
          flat = std::fabs(p.y[static_cast<size_t>(y + dy) * p.width + x + dx] - c) <= tol;
      const int cx = x / 2, cy = y / 2;
      for (int k = 0; k < 2 && flat; ++k) {
        const double cc = p.uv[(static_cast<size_t>(cy) * cw + cx) * 2 + k];
        for (int dy = -cr; dy <= cr && flat; ++dy)
          for (int dx = -cr; dx <= cr && flat; ++dx) {
            const int xx = std::clamp(cx + dx, 0, cw - 1), yy = std::clamp(cy + dy, 0, ch - 1);
            flat = std::fabs(p.uv[(static_cast<size_t>(yy) * cw + xx) * 2 + k] - cc) <= tol;
          }
      }
      m[static_cast<size_t>(y) * p.width + x] = flat;
    }
  }
  return m;
}

Scene FillScene(const VideoTrackInfo& t, int64_t frame, int rotation) {
  const bool quarter = rotation == 90 || rotation == 270;
  const int w = t.codedWidth, h = t.codedHeight;
  Scene s;
  s.canvas.width = quarter ? h : w;
  s.canvas.height = quarter ? w : h;
  Draw d;
  d.source.kind = DrawKind::Video;
  d.source.frameIndex = frame;
  d.source.width = w;
  d.source.height = h;
  d.source.color.matrix = MatrixCode(t.matrix);
  d.source.color.range = t.range;
  d.source.color.bitDepth = t.bitDepth;
  d.srcRect = {0, 0, static_cast<double>(w), static_cast<double>(h)};
  d.dst = {s.canvas.width / 2.0, s.canvas.height / 2.0, static_cast<double>(w),
           static_cast<double>(h), static_cast<double>(rotation), false};
  s.draws.push_back(d);
  return s;
}

struct FrameResult {
  double flatMax = 0;
  int flatPixels = 0;
  int flatX = -1, flatY = -1, flatC = -1;
  double flatGpu = 0, flatRef = 0;
  Diff whole;
  /** PSNR of Y' recomputed from the RGB with the stream's matrix: luma only. */
  double lumaPsnr = 200;
};

/** Renders `binding` in `scene` and compares with the reference of frame `i`. */
bool CheckFrame(GpuDevice& dev, Renderer& renderer, const Fixture& fx, size_t i,
                const Scene& scene, const FrameBinding& binding, InFlightFrames* inflight,
                FrameResult* out, std::string* err) {
  auto canvas = renderer.CreateTarget(scene.canvas.width, scene.canvas.height, TextureFormat::Rgba8);
  if (!canvas.ok()) {
    *err = canvas.status.errorMessage;
    return false;
  }
  Status st = renderer.Render(scene, [&](const Draw&) { return &binding; }, canvas.value);
  Readout gpu;
  if (st.ok) st = ReadTarget(dev, canvas.value, &gpu);  // submits and waits
  renderer.ReleaseTarget(&canvas.value);
  if (!st.ok) {
    *err = st.errorCode + " " + st.errorMessage;
    return false;
  }
  int bits = 8;
  const reference::Planes planes = RefPlanes(fx, i, &bits);
  YuvPlaneFormat pf;
  pf.matrix = MatrixCode(fx.track.matrix);
  pf.range = fx.track.range;
  pf.bitDepth = bits;
  pf.layout = bits > 8 ? PlaneLayout::Lsb16 : PlaneLayout::Unorm8;
  YuvToRgbParams params;
  MakeYuvToRgb(pf, &params);
  reference::Image inter = reference::YuvToRgb(planes, params);
  QuantizeTo(&inter, Renderer::IntermediateFormat(dev.caps(), TextureFormat::Rgba8, bits));
  const reference::Image ref = ReferenceRender(scene, {&inter}, TextureFormat::Rgba8);
  out->whole = Compare(gpu, ref.px, 255, true);
  // Flat pixels, mapped through the draw's rotation onto the canvas.
  const std::vector<bool> flat = FlatMask(planes, bits > 8 ? 65535.0 : 255.0);
  const Draw& d = scene.draws[0];
  for (int y = 0; y < scene.canvas.height; ++y) {
    for (int x = 0; x < scene.canvas.width; ++x) {
      const auto box = reference::CanvasToBox(d.dst, x + 0.5, y + 0.5);
      const int sx = static_cast<int>(std::floor(box[0] + d.dst.width / 2));
      const int sy = static_cast<int>(std::floor(box[1] + d.dst.height / 2));
      if (sx < 0 || sy < 0 || sx >= planes.width || sy >= planes.height) continue;
      if (!flat[static_cast<size_t>(sy) * planes.width + sx]) continue;
      ++out->flatPixels;
      for (int c = 0; c < 3; ++c) {
        const size_t k = (static_cast<size_t>(y) * scene.canvas.width + x) * 4 + c;
        const double r = std::lround(std::clamp(ref.px[k], 0.0, 1.0) * 255.0);
        const double e = std::fabs(gpu.v[k] * 255.0 - r);
        if (e > out->flatMax) {
          out->flatMax = e;
          out->flatX = x;
          out->flatY = y;
          out->flatC = c;
          out->flatGpu = gpu.v[k] * 255.0;
          out->flatRef = r;
        }
      }
    }
  }
  // Y' from R'G'B' with the stream's coefficients gives back the decoded Y'
  // whatever the chroma upsampling was (away from clipping): the luma check.
  const LumaCoeffs k = CoeffsFor(fx.track.matrix);
  double se = 0;
  size_t n = 0;
  for (size_t p = 0; p + 3 < gpu.v.size(); p += 4) {
    auto luma = [&](const double* v) { return k.kr * v[0] + k.kg() * v[1] + k.kb * v[2]; };
    const double a = luma(&gpu.v[p]);
    const double b = luma(&ref.px[p]);
    se += (a - b) * (a - b);
    ++n;
  }
  out->lumaPsnr = se > 0 ? 10.0 * std::log10(n / se) : 200.0;
  if (inflight) inflight->Collect(dev);
  return true;
}

std::vector<std::string> FixtureList() {
  std::vector<std::string> out;
  std::ifstream f(gDir + "/fixtures.txt");
  std::string line;
  while (std::getline(f, line)) {
    if (!line.empty()) out.push_back(line);
  }
  return out;
}

/**
 * Bounds: `flat` codes on flat regions (tier 1); `lumaPsnr` for Y' recomputed
 * from the RGB (tier 2, independent of chroma upsampling); `rgbPsnr` for the
 * whole RGB frame (tier 3, loose: the driver's chroma filter).
 */
void Report(const std::string& name, const FrameResult& worst, double flatBound, double lumaBound,
            double rgbBound, int frames) {
  std::printf("GOLDEN %-58s flat max %.2f codes (%d px)  luma %6.2f dB  rgb %6.2f dB  frames %d  "
              "(bounds %.1f / %.1f / %.1f)\n",
              name.c_str(), worst.flatMax, worst.flatPixels, worst.lumaPsnr, worst.whole.psnr,
              frames, flatBound, lumaBound, rgbBound);
  if (worst.flatMax > flatBound) {
    std::printf("  flat worst at (%d, %d) c%d: gpu %.2f reference %.2f\n", worst.flatX,
                worst.flatY, worst.flatC, worst.flatGpu, worst.flatRef);
  }
  std::fflush(stdout);
  EXPECT_LE(worst.flatMax, flatBound + 1e-6) << name;
  EXPECT_GE(worst.lumaPsnr, lumaBound) << name;
  EXPECT_GE(worst.whole.psnr, rgbBound) << name;
}

void Merge(FrameResult* worst, const FrameResult& r) {
  if (r.flatMax > worst->flatMax) {
    const int px = worst->flatPixels;
    *worst = FrameResult{r.flatMax, px, r.flatX, r.flatY, r.flatC, r.flatGpu, r.flatRef,
                         worst->whole, worst->lumaPsnr};
  }
  worst->flatPixels += r.flatPixels;
  worst->whole.psnr = std::min(worst->whole.psnr, r.whole.psnr);
  worst->lumaPsnr = std::min(worst->lumaPsnr, r.lumaPsnr);
}

}  // namespace

// The probe on every decoder and every bundled clip it can take.
TEST(StGolden, ProbeEveryDecoder) {
  GOLDEN_DEVICE_OR_SKIP();
  auto* gles = static_cast<GlesGpuDevice*>(&dev);
  int count = 0;
  const ProbeClip* clips = ProbeClips(&count);
  for (const DecoderInfo& d : gDecoders) {
    for (int i = 0; i < count; ++i) {
      const ProbeClip& c = clips[i];
      if (MimeOf(c.codec) != d.mime || !d.Fits(c.width, c.height) || c.bitDepth > d.maxBitDepth()) {
        continue;
      }
      const ExternalProbeReport rep = ProbeExternalColour(gles, d.name, c);
      std::printf("%s\n", rep.Line().c_str());
      std::fflush(stdout);
      EXPECT_TRUE(rep.decoded) << d.name << " " << c.name << ": " << rep.error;
      if (rep.decoded) {
        EXPECT_EQ(rep.timestampNs, rep.expectedTimestampNs) << d.name << " " << c.name;
      }
    }
  }
}

// Fixtures through the SurfaceTexture path (the probed plan) and through the
// upload path (the same decoder's CPU frames), every decoder that takes them.
TEST(StGolden, FixturesThroughEveryDecoder) {
  GOLDEN_DEVICE_OR_SKIP();
  auto* gles = static_cast<GlesGpuDevice*>(&dev);
  for (const std::string& file : FixtureList()) {
    Fixture fx;
    std::string err;
    ASSERT_TRUE(LoadFixture(file, &fx, &err)) << file << ": " << err;
    const VideoTrackInfo& t = fx.track;
    if (t.bitDepth > 8) {
      // The 10-bit upload path (FFmpeg's P010 output): the reference planes
      // themselves as MSB-aligned 16-bit samples through FrameUploader
      // (R16 / RG16, or R16Uint / Rg16Uint without norm16).
      FrameUploader uploader(&dev);
      YuvEncoding enc;
      enc.matrix = t.matrix;
      enc.range = t.range;
      FrameResult worst;
      worst.whole.psnr = 200;
      const int w = t.codedWidth, h = t.codedHeight, cw = (w + 1) / 2, ch = (h + 1) / 2;
      for (size_t i = 0; i < fx.ref.size(); ++i) {
        const auto& f = fx.ref[i];
        auto code = [&](size_t idx) { return static_cast<uint16_t>(f[2 * idx] | (f[2 * idx + 1] << 8)); };
        std::vector<uint16_t> y(static_cast<size_t>(w) * h), uv(static_cast<size_t>(cw) * ch * 2);
        for (size_t k = 0; k < y.size(); ++k) y[k] = static_cast<uint16_t>(code(k) << 6);
        const size_t u0 = static_cast<size_t>(w) * h, v0 = u0 + static_cast<size_t>(cw) * ch;
        for (size_t k = 0; k < static_cast<size_t>(cw) * ch; ++k) {
          uv[2 * k] = static_cast<uint16_t>(code(u0 + k) << 6);
          uv[2 * k + 1] = static_cast<uint16_t>(code(v0 + k) << 6);
        }
        DecodedRawFrame raw;
        raw.bitDepth = 10;
        raw.view.width = w;
        raw.view.height = h;
        raw.view.y = {reinterpret_cast<const uint8_t*>(y.data()), w * 2};
        raw.view.uv = {reinterpret_cast<const uint8_t*>(uv.data()), cw * 4};
        auto b = uploader.Upload(raw, enc);
        ASSERT_TRUE(b.ok()) << file << ": " << b.status.errorMessage;
        FrameResult r;
        ASSERT_TRUE(CheckFrame(dev, renderer, fx, i, FillScene(t, static_cast<int64_t>(i), 0),
                               b.value, nullptr, &r, &err))
            << file << ": " << err;
        Merge(&worst, r);
      }
      Report("upload-p010 " + file + (dev.caps().textureNorm16 ? " norm16" : " uint"), worst, 1.0,
             48.0, 48.0, static_cast<int>(fx.ref.size()));
    }
    for (const DecoderInfo& d : gDecoders) {
      if (d.mime != MimeOf(t.codec) || !d.Fits(t.codedWidth, t.codedHeight) ||
          t.bitDepth > d.maxBitDepth()) {
        continue;
      }
      // SurfaceTexture path.
      ExternalProbeReport probe = ExternalPlanFor(gles, d.name, t);
      // ST_FORCE_DRIVER=1: the driver-RGB plan even where YUV_target fits
      // (both samplers on the same buffers, for diagnosis).
      if (std::getenv("ST_FORCE_DRIVER") != nullptr && probe.driverRgb.mode != ExternalMode::Upload) {
        probe.chosen = probe.driverRgb;
      }
      std::printf("%s\n", probe.Line().c_str());
      const std::string base = file + " " + d.name;
      if (probe.chosen.mode == ExternalMode::Upload) {
        std::printf("GOLDEN %-58s skipped: probe plans upload (%s)\n", ("st " + base).c_str(),
                    probe.chosen.why.c_str());
      } else {
        // ST_FORCE_NDK=1: the NDK latch wherever it exists (API 28+).
        const LatchPath latch = std::getenv("ST_FORCE_NDK") ? LatchPath::Ndk : probe.latchPath;
        auto in = SurfaceTextureInput::Create(gles, d.name, probe.chosen, t, latch);
        ASSERT_TRUE(in.ok()) << base << ": " << in.status.errorMessage;
        GpuDecodeSession session(&fx.source, &fx.source.timeline(), in.value->decoder(),
                                 in.value->binder());
        InFlightFrames inflight;
        // SurfaceTexture bounds: flat regions within 3 codes (8-bit), luma
        // within 40 dB; the whole RGB frame only loosely, since the driver
        // upsamples chroma its own way (nearest or another siting).
        constexpr double kFlat = 3.0, kLuma = 40.0, kRgb = 24.0;
        FrameResult worst;
        worst.whole.psnr = 200;
        size_t frames = 0;
        for (size_t i = 0; i < fx.ref.size(); ++i) {
          auto b = session.Acquire(static_cast<int64_t>(i));
          ASSERT_TRUE(b.ok()) << base << " frame " << i << ": " << b.status.errorMessage;
          if (i == 0 && fx.ref.size() > 1) {
            // One image per SurfaceTexture: while frame 0's lease is held the
            // next frame waits, and stays in the session.
            EXPECT_EQ(session.Acquire(1).status.errorCode, kErrTryAgain) << base;
          }
          for (int rot : {0, 90}) {
            if (rot == 90 && i != 0) continue;
            FrameResult r;
            ASSERT_TRUE(CheckFrame(dev, renderer, fx, i, FillScene(t, static_cast<int64_t>(i), rot),
                                   b.value, &inflight, &r, &err))
                << base << ": " << err;
            if (rot == 90) {
              Report("st " + base + " rot90 " + ExternalModeName(probe.chosen.mode), r, kFlat,
                     kLuma, kRgb, 1);
              continue;
            }
            Merge(&worst, r);
          }
          ++frames;
          // ReadTarget waited for the GPU: the lease can go.
        }
        Report("st " + base + " " + ExternalModeName(probe.chosen.mode), worst, kFlat, kLuma, kRgb,
               static_cast<int>(frames));
        const auto& s = in.value->stats();
        std::printf("STATS %s latch=%s latched=%lld tsMismatch=%lld shrinkRemoved=%lld latchMs=%.3f "
                    "T=[%.5f %.5f %.5f %.5f] visible=%dx%d seeks=%d\n",
                    base.c_str(), LatchPathName(in.value->sink()->latchPath()),
                    static_cast<long long>(s.latched),
                    static_cast<long long>(s.timestampMismatches),
                    static_cast<long long>(s.shrinkRemoved),
                    s.latched ? s.latchMsTotal / s.latched : 0.0, s.lastTransform[0],
                    s.lastTransform[5], s.lastTransform[12], s.lastTransform[13],
                    in.value->decoder()->visibleWidth(), in.value->decoder()->visibleHeight(),
                    session.seeks());
        EXPECT_EQ(s.timestampMismatches, 0) << base;
      }
      // Upload path: the same decoder's CPU output (8-bit NV12 today).
      if (t.bitDepth == 8) {
        auto cpu = std::make_shared<AMediaCodecDecoder>();
        cpu->SetAllowedCodecName(d.name);
        FrameUploader uploader(&dev);
        YuvEncoding enc;
        enc.matrix = t.matrix;
        enc.range = cpu->OutputRange(t);
        GpuDecodeSession session(&fx.source, &fx.source.timeline(), cpu,
                                 [&](DecodedRawFrame&& f) {
                                   enc.range = cpu->OutputRange(t);
                                   return uploader.Upload(f, enc);
                                 });
        FrameResult worst;
        worst.whole.psnr = 200;
        size_t frames = 0;
        bool ran = true;
        for (size_t i = 0; i < fx.ref.size(); ++i) {
          auto b = session.Acquire(static_cast<int64_t>(i));
          if (!b.ok()) {
            std::printf("GOLDEN %-58s not run: %s\n", ("upload " + base).c_str(),
                        b.status.errorMessage.c_str());
            ran = false;
            break;
          }
          FrameResult r;
          ASSERT_TRUE(CheckFrame(dev, renderer, fx, i, FillScene(t, static_cast<int64_t>(i), 0),
                                 b.value, nullptr, &r, &err))
              << base << ": " << err;
          Merge(&worst, r);
          ++frames;
        }
        // The CPU path of a conformant decoder is bit-exact: upload must
        // match within the 8-bit golden bounds (1 code), except where the
        // decoder rescaled the range (goldfish), which the reference does not.
        if (ran) {
          const bool rescaled = enc.range != t.range;
          Report("upload " + base + (rescaled ? " (range rescaled by the decoder)" : ""), worst,
                 rescaled ? 3.0 : 1.0, rescaled ? 30.0 : 48.0, rescaled ? 30.0 : 48.0,
                 static_cast<int>(frames));
        }
      }
    }
  }
}

// The undo on chromatic content the driver cannot clip: the nine mid-gamut
// fit patches of the probe clips (Cb / Cr +-0.18), through the real external
// stage. Where the driver's matrix or range differs from the stream's, the
// patches must come back within 2 codes with the undo, and the same patches
// read without it must be off by more (so the check discriminates).
TEST(StGolden, DriverUndoOnProbePatches) {
  GOLDEN_DEVICE_OR_SKIP();
  auto* gles = static_cast<GlesGpuDevice*>(&dev);
  int count = 0;
  const ProbeClip* clips = ProbeClips(&count);
  int ran = 0;
  for (const DecoderInfo& d : gDecoders) {
    for (int ci = 0; ci < count; ++ci) {
      const ProbeClip& clip = clips[ci];
      if (clip.bitDepth != 8 || MimeOf(clip.codec) != d.mime || !d.Fits(clip.width, clip.height) ||
          clip.tags.matrix == 2) {
        continue;
      }
      const ExternalProbeReport rep = ProbeExternalColour(gles, d.name, clip);
      const DriverMatch& m = rep.driverRgb.driver;
      if (!rep.decoded || m.error > ProbeTolerance().match) continue;
      const VideoTrackInfo t = ProbeTrack(clip);
      LumaCoeffs a, b;
      CoeffsForMatrix(m.matrix, &a);
      CoeffsForMatrix(MatrixCode(t.matrix), &b);
      if (a.kr == b.kr && a.kb == b.kb && m.range == t.range) continue;  // nothing to undo
      AffineMap stream, driver;
      StandardDecode(MatrixCode(t.matrix), t.range, 8, &stream);
      StandardDecode(m.matrix, m.range, 8, &driver);
      const AffineMap undo = Compose(stream, Inverse(driver));
      ExternalPlan plan;
      plan.mode = ExternalMode::DriverUndo;
      plan.undo = undo.m;
      plan.undoBias = undo.bias;
      if (std::getenv("ST_UNDO_IDENTITY") != nullptr) {  // red run: no undo
        plan.undo = Identity3();
        plan.undoBias = {0, 0, 0};
      }
      MemoryPacketSource source;
      source.SetTrack(t);
      EncodedPacket pkt;
      pkt.flags = kSampleKey;
      pkt.payload.assign(clip.sample, clip.sample + clip.sampleSize);
      std::vector<EncodedPacket> packets{pkt};
      SampleEntry se;
      se.flags = kSampleKey;
      se.size = static_cast<uint32_t>(clip.sampleSize);
      source.SetPackets(std::move(packets));
      source.mutableTimeline()->AssignImmutable({se});
      auto in = SurfaceTextureInput::Create(gles, d.name, plan, t);
      ASSERT_TRUE(in.ok()) << in.status.errorMessage;
      GpuDecodeSession session(&source, &source.timeline(), in.value->decoder(), in.value->binder());
      auto bnd = session.Acquire(0);
      ASSERT_TRUE(bnd.ok()) << d.name << " " << clip.name << ": " << bnd.status.errorMessage;
      const Scene scene = FillScene(t, 0, 0);
      auto canvas = renderer.CreateTarget(t.codedWidth, t.codedHeight, TextureFormat::Rgba8);
      ASSERT_TRUE(canvas.ok());
      ASSERT_TRUE(renderer.Render(scene, [&](const Draw&) { return &bnd.value; }, canvas.value).ok);
      Readout gpu;
      ASSERT_TRUE(ReadTarget(dev, canvas.value, &gpu).ok);
      renderer.ReleaseTarget(&canvas.value);
      double withUndo = 0, without = 0;
      for (int k = 0; k < clip.patchCount; ++k) {
        const ProbePatch& p = clip.patches[k];
        if (!p.fit) continue;
        double mean[3] = {0, 0, 0};
        int n = 0;
        for (int y = p.y + 6; y < p.y + p.height - 6; ++y) {
          for (int x = p.x + 6; x < p.x + p.width - 6; ++x) {
            for (int c = 0; c < 3; ++c) mean[c] += gpu.At(x, y, c);
            ++n;
          }
        }
        const Vec3 code = {p.code[0], p.code[1], p.code[2]};
        const Vec3 want = Apply(stream, code);
        const Vec3 asDriver = Apply(driver, code);
        for (int c = 0; c < 3; ++c) {
          withUndo = std::max(withUndo, std::fabs(mean[c] / n - want[c]) * 255.0);
          without = std::max(without, std::fabs(asDriver[c] - want[c]) * 255.0);
        }
      }
      std::printf("GOLDEN %-58s patches off %.2f codes with the undo, %.2f without (driver %d %s)\n",
                  ("undo-patches " + std::string(clip.name) + " " + d.name).c_str(), withUndo, without,
                  m.matrix, m.range == ColorRange::Full ? "full" : "limited");
      std::fflush(stdout);
      EXPECT_LE(withUndo, 2.0) << d.name << " " << clip.name;
      EXPECT_GE(without, 4.0) << d.name << " " << clip.name << ": the patches do not tell undo apart";
      ++ran;
    }
  }
  std::printf("UNDO patch cases run: %d\n", ran);
}

}  // namespace golden
}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx

namespace {

std::vector<std::string> Split(const std::string& s, char c) {
  std::vector<std::string> out;
  std::stringstream ss(s);
  std::string item;
  while (std::getline(ss, item, c)) out.push_back(item);
  return out;
}

}  // namespace

extern "C" JNIEXPORT jint JNICALL Java_com_sherpaonnx_video_gpu_test_StGoldenMain_run(
    JNIEnv* env, jclass, jstring dir, jobjectArray decoders, jobjectArray gtestArgs) {
  using namespace sherpa_onnx::video::compose::golden;
  const char* d = env->GetStringUTFChars(dir, nullptr);
  gDir = d;
  env->ReleaseStringUTFChars(dir, d);
  for (jsize i = 0; i < env->GetArrayLength(decoders); ++i) {
    auto js = static_cast<jstring>(env->GetObjectArrayElement(decoders, i));
    const char* c = env->GetStringUTFChars(js, nullptr);
    const auto f = Split(c, '|');
    env->ReleaseStringUTFChars(js, c);
    if (f.size() < 6) continue;
    DecoderInfo info;
    info.name = f[0];
    info.mime = f[1];
    info.minW = std::stoi(f[2]);
    info.maxW = std::stoi(f[3]);
    info.minH = std::stoi(f[4]);
    info.maxH = std::stoi(f[5]);
    if (f.size() > 6) {
      for (const auto& p : Split(f[6], ',')) {
        if (!p.empty()) info.profiles.push_back(std::stoi(p));
      }
    }
    std::printf("DECODER %s %s %dx%d..%dx%d maxBitDepth=%d\n", info.name.c_str(), info.mime.c_str(),
                info.minW, info.minH, info.maxW, info.maxH, info.maxBitDepth());
    gDecoders.push_back(info);
  }
  if (!sherpa_onnx::video::InitSurfaceTextureBridge(env)) {
    std::printf("FATAL: DecoderSurfaceTexture not found\n");
    return 2;
  }
  std::vector<std::string> args = {"st_golden"};
  for (jsize i = 0; i < env->GetArrayLength(gtestArgs); ++i) {
    auto js = static_cast<jstring>(env->GetObjectArrayElement(gtestArgs, i));
    const char* c = env->GetStringUTFChars(js, nullptr);
    args.emplace_back(c);
    env->ReleaseStringUTFChars(js, c);
  }
  std::vector<char*> argv;
  for (auto& a : args) argv.push_back(a.data());
  int argc = static_cast<int>(argv.size());
  ::testing::InitGoogleTest(&argc, argv.data());
  const int rc = RUN_ALL_TESTS();
  // The device and its EGL context go before the JVM exits.
  auto& envg = Env::Get();
  envg.renderer.reset();
  envg.device.reset();
  std::fflush(stdout);
  return rc;
}
