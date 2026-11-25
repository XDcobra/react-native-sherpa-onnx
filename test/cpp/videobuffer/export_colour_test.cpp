// E25 on real files: detection (demuxer and probe) of HLG, PQ with its HDR
// metadata in the SEI / in boxes / tagged in the VUI only, Dolby Vision 8.4,
// Apple Log; and the export's SDR default on the GPU compositor (Metal on the
// host): an HDR clip comes out 8-bit BT.709, its greys where the BT.2390 tone
// map puts them. The fixtures are the test pattern of
// scripts/compose/make_hdr_clips.py (grey patches of known display light in
// the top row, 64 px each).

#include "VideoRegistry.h"
#include "codec/CodecArbiter.h"
#include "codec/CodecRuntime.h"
#include "compose/ColorMath.h"
#include "core/MemoryBudget.h"
#include "decode/DecoderBackend.h"
#include "decode/DecoderPool.h"
#include "demux/FfmpegDemuxer.h"
#include "demux/FfmpegProbe.h"
#include "encode/EncoderBackend.h"
#include "encode/FakeEncoder.h"
#include "encode/VideoExportSession.h"

#include <cmath>
#include <cstring>
#include <fstream>
#include <string>
#include <unistd.h>
#include <vector>

#include <gtest/gtest.h>

#ifdef HAVE_FFMPEG
extern "C" {
#include <libavutil/log.h>
}
#endif

using namespace sherpa_onnx::video;

#ifdef HAVE_FFMPEG

namespace {

std::string Fixture(const std::string& name) { return "test/fixtures/videobuffer/" + name; }

bool Have(const std::string& name) { return std::ifstream(Fixture(name)).good(); }

VideoTrackInfo Demux(const std::string& name) {
  FfmpegDemuxer d;
  const int prev = av_log_get_level();
  av_log_set_level(AV_LOG_QUIET);
  auto st = d.Open(Fixture(name));
  av_log_set_level(prev);
  EXPECT_TRUE(st.ok) << name << ": " << st.errorMessage;
  return d.track();
}

/** The first frame's planes as the (fake) encoder got them. */
struct Picture {
  int w = 0;
  int h = 0;
  std::vector<uint8_t> y;
  std::vector<uint8_t> uv;
  int frames = 0;
};

class CaptureEncoder : public FakeEncoder {
 public:
  explicit CaptureEncoder(Picture* p) : p_(p) {}
  Status Encode(const RawFrame& f, std::vector<EncodedPacket>* out) override {
    if (p_->frames++ == 0) {
      p_->w = f.nv12.width;
      p_->h = f.nv12.height;
      p_->y.resize(static_cast<size_t>(p_->w) * p_->h);
      p_->uv.resize(static_cast<size_t>(p_->w) * (p_->h / 2));
      for (int r = 0; r < p_->h; ++r) {
        std::memcpy(p_->y.data() + static_cast<size_t>(r) * p_->w,
                    f.nv12.y.data + static_cast<size_t>(r) * f.nv12.y.stride, p_->w);
      }
      for (int r = 0; r < p_->h / 2; ++r) {
        std::memcpy(p_->uv.data() + static_cast<size_t>(r) * p_->w,
                    f.nv12.uv.data + static_cast<size_t>(r) * f.nv12.uv.stride, p_->w);
      }
    }
    return FakeEncoder::Encode(f, out);
  }

 private:
  Picture* p_;
};

class ExportColourTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ResetDecoderFactoryForTest();
    RegisterBundledVideoSwDecoders();
    RegisterEncoderFactory([this]() { return std::unique_ptr<EncoderBackend>(new CaptureEncoder(&pic_)); });
    RegisterFakeEncoderProvidersForTest();
    DecoderPool::Instance().CloseAll();
    VideoRegistry::Instance().SetCacheDir("/tmp");
    sherpa_onnx::codec::CodecRuntime::Instance().Init(8LL * 1024 * 1024 * 1024);
  }
  void TearDown() override {
    for (const auto& id : ids_) VideoRegistry::Instance().Release(id);
    DecoderPool::Instance().CloseAll();
    ResetDecoderFactoryForTest();
    ResetEncoderFactoryForTest();
    MemoryBudget::Instance().ResetUsedForTest();
    sherpa_onnx::codec::CodecArbiter::Instance().ResetForTest();
  }

  Status Export(const std::string& fixture, VideoExportOptions& opts) {
    pic_ = Picture();
    auto opened = VideoRegistry::Instance().CreateOfflineFromFile(Fixture(fixture));
    if (!opened.ok()) return opened.status;
    ids_.push_back(opened.value->id());
    const std::string path = std::string(::testing::TempDir()) + "colour_" + fixture + ".mp4";
    unlink(path.c_str());
    opts.audioSource = ExportAudioSource::None;
    opts.bitrate = 2'000'000;
    opts.decodePolicy = sherpa_onnx::codec::Policy::Software;
    auto st = VideoExportSession::Run(opened.value->id(), path, "mp4", opts, nullptr, nullptr);
    unlink(path.c_str());
    return st;
  }

  /** Mean luma code of the grey patch `i` (64 px wide, rows 0..111), its centre half. */
  double GreyLuma(int i) const {
    double s = 0;
    int n = 0;
    for (int y = 28; y < 84; ++y) {
      for (int x = i * 64 + 16; x < i * 64 + 48; ++x) {
        s += pic_.y[static_cast<size_t>(y) * pic_.w + x];
        ++n;
      }
    }
    return s / n;
  }

  Picture pic_;
  std::vector<std::string> ids_;
};

/** BT.709 limited-range luma code of an SDR display light (white at 203 cd/m2). */
double SdrLumaCode(double nits) {
  return 16 + 219 * std::pow(std::min(nits / 203.0, 1.0), 1 / 2.4);
}

}  // namespace

TEST(ColourDetection, HlgPqDolbyVisionAndAppleLog) {
  for (const char* f : {"hdr_hlg10.mp4", "hdr_pq10_sei.mp4", "hdr_pq10_box.mp4",
                        "hdr_pq10_vui.mp4", "hdr_dv84.mp4", "hdr_applelog.mov"}) {
    if (!Have(f)) GTEST_SKIP() << "missing " << f;
  }
  VideoTrackInfo t = Demux("hdr_hlg10.mp4");
  EXPECT_EQ(t.color, (ColorDescription{9, 18, 9, 1}));
  EXPECT_EQ(t.bitDepth, 10);
  EXPECT_EQ(t.matrix, ColorMatrix::Bt2020);
  EXPECT_FALSE(t.hdr.hasMastering);
  EXPECT_EQ(t.dolbyVision.profile, -1);

  // PQ with the metadata in the SEI of the configuration record only.
  t = Demux("hdr_pq10_sei.mp4");
  EXPECT_EQ(t.color.transfer, 16);
  ASSERT_TRUE(t.hdr.hasMastering) << "mastering display from the SEI";
  EXPECT_NEAR(t.hdr.maxLuminance, 1000, 1e-6);
  EXPECT_NEAR(t.hdr.minLuminance, 0.0001, 1e-9);
  EXPECT_NEAR(t.hdr.primaries[0], 0.68, 1e-6) << "red x (P3)";
  EXPECT_NEAR(t.hdr.primaries[7], 0.329, 1e-6) << "white y";
  ASSERT_TRUE(t.hdr.hasContentLight);
  EXPECT_EQ(t.hdr.maxCll, 1000);
  EXPECT_EQ(t.hdr.maxFall, 400);

  // In the first access unit only (the hvcC has no SEI), as phone encoders write it.
  if (Have("hdr_pq10_au.mp4")) {
    t = Demux("hdr_pq10_au.mp4");
    ASSERT_TRUE(t.hdr.hasMastering) << "mastering display from the first access unit";
    EXPECT_NEAR(t.hdr.maxLuminance, 1000, 1e-6);
    EXPECT_EQ(t.hdr.maxFall, 400);
    VideoFileProbe p;
    ASSERT_TRUE(ProbeVideoFile(Fixture("hdr_pq10_au.mp4"), &p).ok);
    EXPECT_EQ(p.hdr.maxCll, 1000) << "the probe reads the same access unit";
  }

  // In the container only (mdcv / clli, no SEI).
  t = Demux("hdr_pq10_box.mp4");
  ASSERT_TRUE(t.hdr.hasMastering) << "mastering display from mdcv";
  EXPECT_NEAR(t.hdr.maxLuminance, 1000, 1e-6);
  EXPECT_EQ(t.hdr.maxCll, 1000);

  // Tagged in the VUI only (no colr): the HEVC parameter sets fill the description.
  t = Demux("hdr_pq10_vui.mp4");
  EXPECT_EQ(t.color, (ColorDescription{9, 16, 9, 1}));
  EXPECT_EQ(t.matrix, ColorMatrix::Bt2020);

  // Dolby Vision 8.4: the configuration record; the base layer is HLG.
  t = Demux("hdr_dv84.mp4");
  EXPECT_EQ(t.dolbyVision.profile, 8);
  EXPECT_EQ(t.dolbyVision.compatibility, 4);
  EXPECT_TRUE(t.dolbyVision.rpu);
  EXPECT_EQ(t.color.transfer, 18);

  // Apple Log: the `logs` atom of the sample entry (BT.2020, tagged BT.709 curve).
  t = Demux("hdr_applelog.mov");
  EXPECT_EQ(t.log, StreamLogCurve::AppleLog);
  EXPECT_EQ(t.color.primaries, 9);
}

TEST(ColourDetection, TheProbeReadsTheSame) {
  if (!Have("hdr_applelog.mov") || !Have("hdr_pq10_sei.mp4")) GTEST_SKIP();
  VideoFileProbe p;
  ASSERT_TRUE(ProbeVideoFile(Fixture("hdr_pq10_sei.mp4"), &p).ok);
  EXPECT_STREQ(ProbeColourCurve(p), "pq");
  EXPECT_EQ(p.bitDepth, 10);
  EXPECT_EQ(p.hdr.maxCll, 1000);
  const std::string j = ProbeColourJson(p);
  EXPECT_NE(j.find("\"curve\":\"pq\""), std::string::npos) << j;
  EXPECT_NE(j.find("\"maxCll\":1000"), std::string::npos) << j;
  ASSERT_TRUE(ProbeVideoFile(Fixture("hdr_applelog.mov"), &p).ok);
  EXPECT_STREQ(ProbeColourCurve(p), "appleLog");
  ASSERT_TRUE(ProbeVideoFile(Fixture("hdr_dv84.mp4"), &p).ok);
  EXPECT_STREQ(ProbeColourCurve(p), "hlg");
  EXPECT_NE(ProbeColourJson(p).find("\"dolbyVision\":{\"profile\":8"), std::string::npos);
  ASSERT_TRUE(ProbeVideoFile(Fixture("colour_bt709.mp4"), &p).ok);
  EXPECT_STREQ(ProbeColourCurve(p), "sdr");
}

// The probe and the demuxer share one colour path: a file without a `colr` box
// reads as its SPS VUI says in both (H.264 through avcC, HEVC at decoder open).
TEST(ColourDetection, TheProbeReadsTheVuiLikeTheDemuxer) {
  if (!Have("colour_vui_h264.mp4")) GTEST_SKIP();
  VideoFileProbe p;
  ASSERT_TRUE(ProbeVideoFile(Fixture("colour_vui_h264.mp4"), &p).ok);
  EXPECT_EQ(p.color, (ColorDescription{1, 1, 1, 1})) << "H.264 VUI only: BT.709 limited";
  FfmpegDemuxer d;
  ASSERT_TRUE(d.Open(Fixture("colour_vui_h264.mp4")).ok);
  EXPECT_EQ(d.track().color, p.color);
  if (Have("hdr_pq10_vui.mp4")) {
    ASSERT_TRUE(ProbeVideoFile(Fixture("hdr_pq10_vui.mp4"), &p).ok);
    EXPECT_EQ(p.color, (ColorDescription{9, 16, 9, 1})) << "HEVC VUI only";
  }
  if (Have("colour_vui709_colr601_h264.mp4")) {
    ASSERT_TRUE(ProbeVideoFile(Fixture("colour_vui709_colr601_h264.mp4"), &p).ok);
    EXPECT_EQ(p.color, (ColorDescription{6, 6, 6, 1})) << "colr wins over the VUI";
  }
}

TEST_F(ExportColourTest, AnHdrClipComesOutSdrWithItsGreysToneMapped) {
  if (!Have("hdr_pq10_sei.mp4") || !Have("hdr_hlg10.mp4")) GTEST_SKIP();
  // Greys of the pattern: 0, 1, 10, 26, 100, 203, 400, 1000 cd/m2 (PQ, mastered at 1000).
  const double nits[] = {0, 1, 10, 26, 100, 203, 400, 1000};
  for (const char* f : {"hdr_pq10_sei.mp4", "hdr_hlg10.mp4"}) {
    VideoExportOptions opts;
    auto st = Export(f, opts);
    ASSERT_TRUE(st.ok) << f << ": " << st.errorCode << " " << st.errorMessage;
    ASSERT_GT(pic_.frames, 0);
    EXPECT_EQ(opts.report.dynamicRange, "sdr");
    EXPECT_EQ(opts.report.bitDepth, 8);
    EXPECT_EQ(opts.report.color, (ColorDescription{1, 1, 1, 1})) << f;
    compose::EetfParams p;
    p.sourcePeakNits = 1000;
    p.targetPeakNits = 203;
    for (int i = 0; i < 8; ++i) {
      const double mapped = compose::PqEotf(compose::Bt2390Eetf(compose::PqInverseEotf(nits[i]), p));
      EXPECT_NEAR(GreyLuma(i), SdrLumaCode(mapped), 1.6) << f << " grey " << nits[i] << " cd/m2";
    }
    // Brighter greys stay brighter (the roll-off is monotonic) and 1000 is white.
    EXPECT_GT(GreyLuma(7), GreyLuma(6));
    EXPECT_NEAR(GreyLuma(7), 235, 1.6);
  }
}

TEST_F(ExportColourTest, KeepHdrNeedsHevc) {
  if (!Have("hdr_hlg10.mp4")) GTEST_SKIP();
  VideoExportOptions opts;
  opts.codec = VideoCodec::H264;
  opts.compositionJson = R"({"sources":[],"colour":{"dynamicRange":"keepHdr"}})";
  auto st = Export("hdr_hlg10.mp4", opts);
  EXPECT_FALSE(st.ok);
  EXPECT_EQ(st.errorCode, kErrInvalidArgument);
  EXPECT_NE(st.errorMessage.find("hevc"), std::string::npos) << st.errorMessage;
}

TEST_F(ExportColourTest, KeepHdrWithoutA10BitEncoderIsRefusedClearly) {
  if (!Have("hdr_hlg10.mp4")) GTEST_SKIP();
  // The host test's fake encoders take NV12 buffers only (no 10-bit input).
  VideoExportOptions opts;
  opts.codec = VideoCodec::Hevc;
  opts.compositionJson = R"({"sources":[],"colour":{"dynamicRange":"keepHdr"}})";
  auto st = Export("hdr_hlg10.mp4", opts);
  EXPECT_FALSE(st.ok);
  EXPECT_EQ(st.errorCode, kErrHdrExportUnsupported) << st.errorMessage;
  // The message says why each encoder could not take it, not only the last one's failure.
  EXPECT_NE(st.errorMessage.find("8-bit NV12 only"), std::string::npos) << st.errorMessage;
}

TEST_F(ExportColourTest, ABadLutFileFailsTheExportNamingIt) {
  if (!Have("colour_bt709.mp4")) GTEST_SKIP();
  const std::string bad = std::string(::testing::TempDir()) + "bad.cube";
  std::ofstream(bad) << "LUT_3D_SIZE 2\n0 0 0\n";
  VideoExportOptions opts;
  opts.compositionJson = R"({"sources":[],"colour":{"luts":[")" + bad +
                         R"("],"pieces":[{"lut":{"index":0}}]}})";
  auto st = Export("colour_bt709.mp4", opts);
  EXPECT_FALSE(st.ok);
  EXPECT_EQ(st.errorCode, kErrInvalidArgument);
  EXPECT_NE(st.errorMessage.find("lut: line"), std::string::npos) << st.errorMessage;
}

#endif  // HAVE_FFMPEG
