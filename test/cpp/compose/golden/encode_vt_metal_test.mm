// G4 on Apple: VideoToolbox decode (GPU mode) -> texture cache -> renderer ->
// encoder input -> file, on the real GPU and the real encoder:
//  - VideoToolbox pool input: both planes rendered into the session's own
//    pixel buffers (420v, x420 for 10-bit HEVC Main10), handed over after
//    their fence;
//  - readback (Metal blit) into NV12 buffers: VideoToolbox's buffer input and
//    the bundled libvpx VP9 encoder.
// Every case is checked here (packet count, pts) and, on the macOS host, the
// files are checked independently by scripts/compose/verify_encode.py with
// ffprobe / ffmpeg (count, pts, PSNR and content per frame, VUI and colr, the
// sample entry). The iOS simulator runs the in-process checks only.

#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>
#include <TargetConditionals.h>

#include <gtest/gtest.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <vector>

#include "MetalGpuDevice.h"
#include "PixelBufferFrames.h"
#include "PixelBufferSink.h"
#include "VideoToolboxDecoder.h"
#include "VideoToolboxEncoder.h"
#include "apple_fixture.h"
#include "compose/EncodePipeline.h"
#include "compose/GpuDecodeSession.h"
#include "compose/ReadbackSink.h"
#include "encode/EncoderConfigWait.h"
#include "encode/EncoderInputMode.h"

#ifdef HAVE_FFMPEG
#include "encode/FfmpegVideoEncoder.h"
#include "encode_mux_host.h"
#endif

using namespace sherpa_onnx::video;
using namespace sherpa_onnx::video::compose;
using namespace sherpa_onnx::video::compose::golden;

namespace {

double NowMs() {
  return std::chrono::duration<double, std::milli>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

std::string Env(const char* k, const std::string& def) {
  const char* v = std::getenv(k);
  return v ? v : def;
}

struct Case {
  std::string name, fixture, codec, mode;  // mode: auto | readback
  int start = 0, count = 1, bits = 8;
  bool serial = false;
};

std::vector<Case> DefaultCases() {
  std::vector<Case> c;
  for (int n : {1, 2, 3, 10}) {
    c.push_back({"vt_h264_720p_" + std::to_string(n), "h264_720p_5s_b.mp4", "h264", "auto", 0, n});
    c.push_back({"vt_hevc_720p_" + std::to_string(n), "h264_720p_5s_b.mp4", "hevc", "auto", 0, n});
  }
  c.push_back({"vt_h264_720p_midgop", "h264_720p_5s_b.mp4", "h264", "auto", 17, 15});
  c.push_back({"vt_h264_720p_long", "h264_720p_5s_b.mp4", "h264", "auto", 0, 150});
  c.push_back({"vt_hevc_720p_long", "h264_720p_5s_b.mp4", "hevc", "auto", 0, 150});
  c.push_back({"vt_h264_1080p_3", "gpu_1080p.mp4", "h264", "auto", 0, 3});
  c.push_back({"vt_colour_bt709", "gpu_colour_bt709.mp4", "h264", "auto", 0, 2});
  c.push_back({"vt_colour_bt601", "gpu_colour_bt601.mp4", "h264", "auto", 0, 2});
  c.push_back({"vt_hevc10_bt2020", "gpu_hevc10_bt2020.mp4", "hevc", "auto", 0, 2, 10});
  c.push_back({"vt_h264_readback_10", "h264_720p_5s_b.mp4", "h264", "readback", 0, 10});
  c.push_back({"vt_hevc_readback_long", "h264_720p_5s_b.mp4", "hevc", "readback", 0, 150});
  c.push_back({"vp9_readback_10", "h264_720p_5s_b.mp4", "vp9", "readback", 0, 10});
  c.push_back({"vt_h264_10bit_refused", "gpu_hevc10_bt2020.mp4", "h264", "auto", 0, 2, 10});
  if (!Env("ENCODE_EXTRA_FIXTURES", "").empty()) {
    for (const char* codec : {"h264", "hevc"}) {
      const std::string cs = codec;
      for (const char* size : {"1080", "4k"}) {
        const std::string f = std::string("id") + size + "_" + cs + "_bf.mp4";
        const int n = std::string(size) == "4k" ? 90 : 300;
        c.push_back({"vt_" + cs + "_" + size + "_pipelined", f, cs, "auto", 0, n});
        c.push_back({"vt_" + cs + "_" + size + "_serial", f, cs, "auto", 0, n, 8, true});
      }
    }
    c.push_back({"vt_hevc10_1080p_hlg", "id1080_hevc10_hlg.mp4", "hevc", "auto", 0, 90, 10});
  }
  return c;
}


Scene FillScene(const VideoTrackInfo& t, int bitDepth, ColorRange range, int64_t frame) {
  Scene s;
  s.canvas.width = t.codedWidth;
  s.canvas.height = t.codedHeight;
  Draw d;
  d.source.kind = DrawKind::Video;
  d.source.frameIndex = frame;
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

std::string Json(const std::string& s) {
  std::string o = "\"";
  for (char ch : s) {
    if (ch == '"' || ch == '\\') o += '\\';
    o += ch;
  }
  return o + "\"";
}

}  // namespace

TEST(ComposeEncodeVt, DecodeComposeEncode) {
  auto created = CreateMetalGpuDevice();
  if (!created.ok()) GTEST_SKIP() << created.status.errorMessage;
  std::unique_ptr<GpuDevice> dev = std::move(created.value);
  Renderer renderer(dev.get());
  const std::string fixtures = Env("GOLDEN_FIXTURES", "test/fixtures/videobuffer");
  const std::string extra = Env("ENCODE_EXTRA_FIXTURES", "");
  // Default: next to the test binary (CMake passes its build directory), so any build directory works.
#ifdef ENCODE_OUT_DEFAULT
  const std::string out = Env("ENCODE_OUT", ENCODE_OUT_DEFAULT);
#else
  const std::string out = Env("ENCODE_OUT", "compose-encode-out");
#endif
  mkdir(out.c_str(), 0755);
  int ran = 0;
  for (const Case& c : DefaultCases()) {
    std::string path = fixtures + "/" + c.fixture;
    struct stat sb;
    if (stat(path.c_str(), &sb) != 0 && !extra.empty()) path = extra + "/" + c.fixture;
    AppleFixture fx;
    std::string err;
    ASSERT_TRUE(LoadApple(path, &fx, &err)) << c.name << ": " << err;
    VideoTrackInfo& t = fx.track;
    if (t.codec == VideoCodec::Hevc && c.fixture.find("10") != std::string::npos) {
      t.bitDepth = 10;
      fx.source.SetTrack(t);
    }
    std::vector<int64_t> pts;
    for (size_t i = 0; i < fx.source.sampleCount(); ++i) {
      SampleEntry e;
      ASSERT_TRUE(fx.source.timeline().Get(static_cast<int64_t>(i), &e).ok);
      pts.push_back(e.ptsUs);
    }
    const int count = std::min<int>(c.count, static_cast<int>(pts.size()) - c.start);

    auto dec = std::make_shared<VideoToolboxDecoder>(VideoToolboxDecoder::Mode::Hardware);
    dec->SetGpuOutput(true);
    if (!dec->Configure(t).ok) {
      dec = std::make_shared<VideoToolboxDecoder>(VideoToolboxDecoder::Mode::Software);
      dec->SetGpuOutput(true);
    }
    dec->Close();
    const ColorRange range = dec->OutputRange(t);
    int depth = 8;
    FrameBinder binder = MakePixelBufferBinder(dev.get(), t.matrix, range);
    GpuDecodeSession session(&fx.source, &fx.source.timeline(), dec, [&](DecodedRawFrame&& f) {
      depth = f.bitDepth;
      return binder(std::move(f));
    });

    // The encoder, its input chosen before Configure.
    const VideoCodec outCodec =
        c.codec == "hevc" ? VideoCodec::Hevc : c.codec == "vp9" ? VideoCodec::Vp9 : VideoCodec::H264;
    EncoderInputQuery q;
    q.host = EncoderHost::Apple;
    q.platformEncoder = c.codec != "vp9" && c.mode != "readback";
    q.encoderName = c.codec == "vp9" ? "ffmpeg.vp9" : "vt";
    q.codec = outCodec;
    q.bitDepth = c.bits;
    VideoTrackInfo et;
    et.codec = outCodec;
    et.codedWidth = et.displayWidth = t.codedWidth;
    et.codedHeight = et.displayHeight = t.codedHeight;
    et.nominalFps = {30, 1};
    et.bitDepth = c.bits;
    OutputColor declared;
    declared.matrix = MatrixCode(t.matrix);
    declared.range = range;
    declared.bitDepth = c.bits;
    declared.primaries = t.color.primaries != 2 ? t.color.primaries : 1;
    declared.transfer = t.color.transfer != 2 ? t.color.transfer : 1;
    et.color.matrix = declared.matrix;
    et.color.primaries = declared.primaries;
    et.color.transfer = declared.transfer;
    et.color.range = range == ColorRange::Full ? 2 : 1;
    EncoderInputChoice choice;
    auto opened = OpenEncoderForOutput(
        q.encoderName, q, et, std::max(t.codedWidth * t.codedHeight * 8, 4'000'000), &choice,
        [&](const std::string& n) -> std::unique_ptr<EncoderBackend> {
#ifdef HAVE_FFMPEG
          if (n == "ffmpeg.vp9") return std::make_unique<FfmpegVideoEncoder>();
#endif
          if (n == "ffmpeg.vp9") return nullptr;
          return std::make_unique<VideoToolboxEncoder>(VideoToolboxEncoder::Mode::Hardware);
        });
    std::ostringstream js;
    const std::string ext = c.codec == "vp9" ? ".webm" : ".mp4";
    js << "{\"name\":" << Json(c.name) << ",\"file\":" << Json(c.name + ext)
       << ",\"fixture\":" << Json(c.fixture) << ",\"start\":" << c.start << ",\"count\":" << count
       << ",\"codec\":" << Json(c.codec) << ",\"mode\":" << Json(c.mode)
       << ",\"serial\":" << (c.serial ? "true" : "false") << ",\"bits\":" << c.bits
       << ",\"encoder\":" << Json(q.encoderName) << ",\"input\":" << Json(EncoderInputName(choice.mode));
    auto finish = [&](const std::string& result, const std::string& why) {
      js << ",\"result\":" << Json(result) << ",\"why\":" << Json(why) << "}";
      std::ofstream(out + "/" + c.name + ".json") << js.str() << "\n";
      std::printf("ENCODE %-28s %s %s\n", c.name.c_str(), result.c_str(), why.c_str());
    };
    if (c.name.find("refused") != std::string::npos) {
      EXPECT_FALSE(opened.ok()) << c.name;
      finish("refused", opened.status.errorMessage);
      continue;
    }
    if (!opened.ok() && c.codec == "vp9") {
      finish("skip", "no libvpx: " + opened.status.errorMessage);
      continue;
    }
    ASSERT_TRUE(opened.ok()) << c.name << ": " << opened.status.errorMessage;
    EncoderBackend* encoder = opened.value.get();
    std::unique_ptr<OutputSink> sink;
    if (choice.mode == EncoderInput::PixelBufferPool) {
      sink = std::make_unique<PixelBufferSink>(dev.get(), encoder, declared, t.codedWidth,
                                               t.codedHeight, 3);
    } else {
      sink = std::make_unique<ReadbackSink>(encoder, declared, t.codedWidth, t.codedHeight, 3);
    }
    PipelineOptions po;
    po.serial = c.serial;
    EncodePipeline pipe(&renderer, sink.get(), po);
    ASSERT_TRUE(pipe.Begin(t.codedWidth, t.codedHeight, TextureFormat::Rgba8).ok);
    int next = c.start;
    std::vector<EncodedPacket> pending, all;
    const double t0 = NowMs();
    auto push = [&](std::vector<EncodedPacket>* o, bool* done) -> Status {
      if (next >= c.start + count) {
        *done = true;
        return Status::Ok();
      }
      auto b = session.Acquire(next);
      if (!b.ok()) return b.status;
      auto binding = std::make_shared<FrameBinding>(std::move(b.value));
      const FrameBinding* bp = binding.get();
      const int64_t outPts = pts[static_cast<size_t>(next)] - pts[static_cast<size_t>(c.start)];
      Status s = pipe.Push(FillScene(t, depth, range, next), [bp](const Draw&) { return bp; },
                           {binding->lease, binding}, outPts, o);
      ++next;
      return s;
    };
    bool done = false, flushed = false;
    int primed = 0;
    Status st = Status::Ok();
    if (c.codec != "vp9") {
      st = PrimeEncoderConfig([&] { return !encoder->CodecConfig().empty(); }, push,
                              [&](std::vector<EncodedPacket>* o) { return pipe.Finish(o); },
                              &pending, &done, &flushed, &primed);
    }
    all = std::move(pending);
    while (st.ok && !done) st = push(&all, &done);
    if (st.ok && !flushed) st = pipe.Finish(&all);
    const double ms = NowMs() - t0;
    ASSERT_TRUE(st.ok) << c.name << ": " << st.errorMessage;
    // In-process: one packet per frame, the expected pts.
    std::vector<int64_t> got;
    for (const auto& p : all) got.push_back(p.ptsUs);
    std::sort(got.begin(), got.end());
    ASSERT_EQ(got.size(), static_cast<size_t>(count)) << c.name;
    for (int i = 0; i < count; ++i) {
      EXPECT_EQ(got[i], pts[c.start + i] - pts[c.start]) << c.name << " frame " << i;
    }
    js << ",\"configAfterFrames\":" << primed << ",\"configByFlush\":" << (flushed ? "true" : "false")
       << ",\"ms\":" << ms << ",\"fps\":" << count * 1000.0 / ms
       << ",\"renderMs\":" << pipe.stats().renderMs << ",\"waitMs\":" << pipe.stats().waitMs
       << ",\"maxInFlight\":" << pipe.stats().maxInFlight << ",\"srcPts\":[";
    for (int i = c.start; i < c.start + count; ++i) js << (i > c.start ? "," : "") << pts[i];
    js << "]";
    const auto config = encoder->CodecConfig();
    sink.reset();
    encoder->Close();
#ifdef HAVE_FFMPEG
    Status m = MuxForTest(out + "/" + c.name + ext, c.codec, t.codedWidth, t.codedHeight, et.color, config, all);
    ASSERT_TRUE(m.ok) << c.name;
    finish("ok", std::to_string(count) + " frames " + EncoderInputName(choice.mode) + " " +
                     std::to_string(count * 1000.0 / ms) + " fps");
#else
    finish("checked", std::to_string(count) + " frames, count and pts in process");
#endif
    ++ran;
  }
  EXPECT_GT(ran, 0);
#if TARGET_OS_OSX && defined(HAVE_FFMPEG)
  const std::string cmd = "python3 -I scripts/compose/verify_encode.py " + out + " " + fixtures +
                          (extra.empty() ? "" : " " + extra) + " --json " + out + "/verify.json";
  std::printf("VERIFY %s\n", cmd.c_str());
  std::fflush(stdout);
  EXPECT_EQ(std::system(cmd.c_str()), 0) << "the independent check failed (see above)";
#endif
}

// E25 getHdrExportSupport on Apple: a VideoToolbox HEVC Main10 session opens,
// and Dolby Vision regeneration (iOS 18 / macOS 15) writes RPU NAL units.
TEST(ComposeEncodeVt, HdrExportProbes) {
  const bool main10 = sherpa_onnx::video::VideoToolboxHevcMain10Available();
  const bool dv = sherpa_onnx::video::VideoToolboxDolbyVisionAvailable();
  std::printf("VT HEVC Main10 %s, Dolby Vision regeneration %s\n", main10 ? "yes" : "no",
              dv ? "yes" : "no");
#if TARGET_OS_OSX
  EXPECT_TRUE(main10) << "every Apple silicon Mac encodes HEVC Main10";
#endif
  if (dv) EXPECT_TRUE(main10);
}
