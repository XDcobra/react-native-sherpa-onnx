// exportVideo building blocks: export plan (segments), overlay compositor,
// PCM sources for the sound track.

#include "AudioRegistry.h"
#include "VideoRegistry.h"
#include "codec/CodecArbiter.h"
#include "codec/CodecRuntime.h"
#include "core/MemoryBudget.h"
#include "decode/DecoderBackend.h"
#include "decode/DecoderPool.h"
#include "mix/AudioMixer.h"
#include "encode/EncoderBackend.h"
#include "encode/ExportAudio.h"
#include "encode/ExportPlan.h"
#include "encode/FakeEncoder.h"
#include "encode/OverlayCompositor.h"
#include "encode/VideoExportSession.h"
#include "synth.h"

#include "image/decode/vendor/stb_image_write.h"

#include <atomic>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <unistd.h>
#include <vector>

#include <gtest/gtest.h>

#ifdef HAVE_FFMPEG
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
}
#endif

using namespace sherpa_onnx::video;
using sherpa_onnx::video::test::FillIpp;

namespace {

constexpr int64_t kFrameUs = 33333;

std::string TempPath(const std::string& name) {
  return std::string(::testing::TempDir()) + name;
}

/** Writes a `w`×`h` RGBA PNG filled with one colour. */
std::string WritePng(const std::string& name, int w, int h, uint8_t r, uint8_t g,
                     uint8_t b, uint8_t a) {
  std::vector<uint8_t> px(static_cast<size_t>(w) * h * 4);
  for (size_t i = 0; i < px.size(); i += 4) {
    px[i] = r;
    px[i + 1] = g;
    px[i + 2] = b;
    px[i + 3] = a;
  }
  const std::string path = TempPath(name);
  FILE* f = fopen(path.c_str(), "wb");
  EXPECT_NE(f, nullptr);
  // The SDK builds stb_image_write with STBI_WRITE_NO_STDIO.
  EXPECT_NE(stbi_write_png_to_func(
                [](void* ctx, void* data, int size) {
                  fwrite(data, 1, static_cast<size_t>(size), static_cast<FILE*>(ctx));
                },
                f, w, h, 4, px.data(), w * 4),
            0);
  fclose(f);
  return path;
}

/** Mono sine PCM. */
class SinePcm : public ExportPcmSource {
 public:
  SinePcm(int rate, int64_t frames) : rate_(rate), frames_(frames) {}
  int sampleRate() const override { return rate_; }
  int64_t frameCount() const override { return frames_; }
  int64_t Read(int64_t offset, float* dst, int64_t count) override {
    if (offset >= frames_) return 0;
    const int64_t n = std::min(count, frames_ - offset);
    for (int64_t i = 0; i < n; ++i) {
      dst[i] = 0.25f * static_cast<float>(std::sin(2.0 * M_PI * 440.0 *
                                                   (offset + i) / rate_));
    }
    return n;
  }

 private:
  int rate_;
  int64_t frames_;
};

/** Records the luma at one pixel and the pts of every frame it encodes. */
struct Captured {
  std::vector<int64_t> pts;
  std::vector<int> probeY;
};

class CapturingEncoder : public FakeEncoder {
 public:
  CapturingEncoder(Captured* out, int px, int py) : out_(out), px_(px), py_(py) {}
  Status Encode(const RawFrame& frame, std::vector<EncodedPacket>* out) override {
    out_->pts.push_back(frame.ptsUs);
    out_->probeY.push_back(
        frame.nv12.y.data[static_cast<size_t>(py_) * frame.nv12.y.stride + px_]);
    return FakeEncoder::Encode(frame, out);
  }

 private:
  Captured* out_;
  int px_;
  int py_;
};

}  // namespace

// --------------------------------------------------------------------------
// ExportPlan

TEST(ExportPlanTest, PlacesRangesBackToBackFromZero) {
  ExportPlan plan;
  auto st = BuildExportPlan({{2'000'000, 3'000'000}, {0, 500'000}, {2'500'000, 2'600'000}},
                            0, 10'000'000, &plan);
  ASSERT_TRUE(st.ok) << st.errorMessage;
  ASSERT_EQ(plan.pieces.size(), 3u);
  EXPECT_EQ(plan.pieces[0].outStartUs, 0);
  EXPECT_EQ(plan.pieces[1].outStartUs, 1'000'000);
  EXPECT_EQ(plan.pieces[2].outStartUs, 1'500'000);
  EXPECT_EQ(plan.durationUs, 1'600'000);
}

TEST(ExportPlanTest, ClampsToClipAndRejectsEmpty) {
  ExportPlan plan;
  ASSERT_TRUE(BuildExportPlan({{-5, 1'000}, {9'000, 99'000}}, 0, 10'000, &plan).ok);
  EXPECT_EQ(plan.pieces[0].srcFromUs, 0);
  EXPECT_EQ(plan.pieces[1].srcToUs, 10'000);
  EXPECT_EQ(plan.durationUs, 2'000);
  EXPECT_EQ(BuildExportPlan({}, 0, 10, &plan).errorCode, kErrInvalidArgument);
  EXPECT_EQ(BuildExportPlan({{5, 5}}, 0, 10, &plan).errorCode, kErrInvalidArgument);
  EXPECT_EQ(BuildExportPlan({{20, 30}}, 0, 10, &plan).errorCode, kErrInvalidArgument);
}

TEST(ExportPlanTest, BlanksTakeOutputTimeAnywhere) {
  const ExportRange blank = ExportRange::Blank(400'000);
  struct Case {
    const char* name;
    std::vector<ExportRange> ranges;
    std::vector<int64_t> starts;
    std::vector<bool> blanks;
    int64_t duration;
    bool hasSource;
  };
  const Case cases[] = {
      {"leading", {blank, {1'000'000, 2'000'000}}, {0, 400'000}, {true, false},
       1'400'000, true},
      {"middle", {{0, 500'000}, blank, {3'000'000, 3'100'000}},
       {0, 500'000, 900'000}, {false, true, false}, 1'000'000, true},
      {"trailing", {{0, 500'000}, blank}, {0, 500'000}, {false, true}, 900'000,
       true},
      {"all blank", {blank, ExportRange::Blank(100'000)}, {0, 400'000},
       {true, true}, 500'000, false},
  };
  for (const Case& c : cases) {
    ExportPlan plan;
    auto st = BuildExportPlan(c.ranges, 0, 10'000'000, &plan);
    ASSERT_TRUE(st.ok) << c.name << ": " << st.errorMessage;
    ASSERT_EQ(plan.pieces.size(), c.starts.size()) << c.name;
    for (size_t i = 0; i < c.starts.size(); ++i) {
      EXPECT_EQ(plan.pieces[i].outStartUs, c.starts[i]) << c.name << " " << i;
      EXPECT_EQ(plan.pieces[i].blank, c.blanks[i]) << c.name << " " << i;
    }
    EXPECT_EQ(plan.durationUs, c.duration) << c.name;
    EXPECT_EQ(plan.hasSource(), c.hasSource) << c.name;
    EXPECT_EQ(plan.pieces.back().outEndUs(), c.duration) << c.name;
  }
}

TEST(ExportPlanTest, BlankIgnoresClipBoundsAndRejectsNegative) {
  ExportPlan plan;
  // Longer than the clip: a blank is output time, not source time.
  ASSERT_TRUE(BuildExportPlan({ExportRange::Blank(50'000)}, 0, 10'000, &plan).ok);
  EXPECT_EQ(plan.durationUs, 50'000);
  EXPECT_EQ(plan.pieces[0].srcFromUs, 0);
  EXPECT_EQ(plan.pieces[0].srcToUs, 0);
  auto st = BuildExportPlan({{0, 5'000}, ExportRange::Blank(-1)}, 0, 10'000, &plan);
  EXPECT_EQ(st.errorCode, kErrInvalidArgument);
  EXPECT_NE(st.errorMessage.find("segment 1"), std::string::npos) << st.errorMessage;
  // blankUs 0 is a source range, so it needs fromUs < toUs.
  EXPECT_EQ(BuildExportPlan({ExportRange::Blank(0)}, 0, 10'000, &plan).errorCode,
            kErrInvalidArgument);
}

// --------------------------------------------------------------------------
// OverlayCompositor

class OverlayTest : public ::testing::Test {
 protected:
  static constexpr int kW = 64;
  static constexpr int kH = 48;
  void SetUp() override {
    y_.assign(kW * kH, 120);
    uv_.assign(kW * kH / 2, 128);
    src_.width = kW;
    src_.height = kH;
    src_.y = {y_.data(), kW};
    src_.uv = {uv_.data(), kW};
  }
  std::vector<uint8_t> y_;
  std::vector<uint8_t> uv_;
  Nv12View src_;
};

TEST_F(OverlayTest, OpaqueWhiteCoversItsRectOnly) {
  OverlayCompositor c;
  ExportOverlaySpec s;
  s.imagePath = WritePng("ov_white.png", 16, 16, 255, 255, 255, 255);
  s.fromUs = 100;
  s.toUs = 200;
  s.x = 0.25;
  s.y = 0.25;
  s.w = 0.5;
  s.h = 0.5;
  ASSERT_TRUE(c.Init({s}, kW, kH, ColorMatrix::Bt709, ColorRange::Limited).ok);

  Nv12View out;
  auto r = c.Compose(50, src_, &out);
  ASSERT_TRUE(r.ok());
  EXPECT_FALSE(r.value) << "not visible before fromUs";
  EXPECT_EQ(c.decodedCount(), 0) << "decoded lazily";

  r = c.Compose(150, src_, &out);
  ASSERT_TRUE(r.ok());
  ASSERT_TRUE(r.value);
  EXPECT_EQ(out.y.data[24 * out.y.stride + 32], 235) << "white, limited range";
  EXPECT_EQ(out.y.data[2 * out.y.stride + 2], 120) << "outside untouched";
  EXPECT_EQ(y_[24 * kW + 32], 120) << "source frame never modified";
  const uint8_t* uv = out.uv.data + 12 * out.uv.stride + 16 * 2;
  EXPECT_NEAR(uv[0], 128, 1);
  EXPECT_NEAR(uv[1], 128, 1);

  r = c.Compose(200, src_, &out);
  ASSERT_TRUE(r.ok());
  EXPECT_FALSE(r.value) << "gone at toUs";
}

TEST_F(OverlayTest, HalfAlphaAndOpacityBlend) {
  OverlayCompositor c;
  ExportOverlaySpec s;
  s.imagePath = WritePng("ov_black_half.png", 8, 8, 0, 0, 0, 128);
  s.fromUs = 0;
  s.toUs = 1000;
  s.opacity = 1.0;
  ExportOverlaySpec t = s;
  t.imagePath = WritePng("ov_black_full.png", 8, 8, 0, 0, 0, 255);
  t.opacity = 0.5;
  t.x = 0.5;
  t.w = 0.5;
  s.w = 0.5;
  ASSERT_TRUE(c.Init({s, t}, kW, kH, ColorMatrix::Bt601, ColorRange::Limited).ok);
  Nv12View out;
  auto r = c.Compose(10, src_, &out);
  ASSERT_TRUE(r.ok());
  ASSERT_TRUE(r.value);
  // Black at ~50 %: halfway from 120 down to 16.
  EXPECT_NEAR(out.y.data[10 * out.y.stride + 10], 68, 1);
  EXPECT_NEAR(out.y.data[10 * out.y.stride + 50], 68, 1);
}

TEST_F(OverlayTest, RejectsBadSpecsAndMissingFiles) {
  OverlayCompositor c;
  ExportOverlaySpec s;
  s.imagePath = "/nonexistent/overlay.png";
  s.fromUs = 0;
  s.toUs = 10;
  ASSERT_TRUE(c.Init({s}, kW, kH, ColorMatrix::Bt709, ColorRange::Limited).ok);
  Nv12View out;
  auto r = c.Compose(0, src_, &out);
  EXPECT_FALSE(r.ok());
  EXPECT_EQ(r.status.errorCode, kErrInvalidArgument);

  ExportOverlaySpec bad = s;
  bad.toUs = 0;
  EXPECT_FALSE(c.Init({bad}, kW, kH, ColorMatrix::Bt709, ColorRange::Limited).ok);
  bad = s;
  bad.x = 1.5;
  EXPECT_FALSE(c.Init({bad}, kW, kH, ColorMatrix::Bt709, ColorRange::Limited).ok);
  bad = s;
  bad.opacity = 2;
  EXPECT_FALSE(c.Init({bad}, kW, kH, ColorMatrix::Bt709, ColorRange::Limited).ok);
  bad = s;
  bad.imagePath.clear();
  EXPECT_FALSE(c.Init({bad}, kW, kH, ColorMatrix::Bt709, ColorRange::Limited).ok);
}

// --------------------------------------------------------------------------
// The export's PCM sources are mixes (mix::MixPcmSource). These two replaced
// the ConcatPcmSource / AudioBufferPcmSource tests with the same expectations.

namespace {

std::string MakeOfflineBuffer(const std::vector<float>& samples, int rate, int channels) {
  pa_configure_cache_dir(::testing::TempDir());
  pa_configure_threshold(4ULL * 1024ULL * 1024ULL * 1024ULL);
  std::string json, code, msg;
  EXPECT_TRUE(pa_create_offline_from_samples(samples.data(), samples.size(), rate,
                                             channels, &json, &code, &msg))
      << code << " " << msg;
  const auto at = json.find("off_");
  EXPECT_NE(at, std::string::npos) << json;
  return json.substr(at, json.find('"', at) - at);
}

}  // namespace

TEST(ExportPcmTest, MixPadsLeadAndTail) {
  // Was ConcatPadsLeadAndTail: a silent part of 2 frames, then a part with a
  // lead of 1 frame, 3 frames of material and 6 frames in all.
  const std::string id = MakeOfflineBuffer({1.f, 2.f, 3.f}, 8000, 1);
  mix::MixPlan plan;
  plan.sampleRate = 8000;
  plan.channels = 1;
  plan.durationUs = 8 * 125;  // 8 frames
  mix::Clip c;
  c.id = "part";
  c.source.kind = mix::SourceKind::Buffer;
  c.source.ref = id;
  c.startUs = 3 * 125;  // 2 silent frames + a lead of 1
  c.sourceOutUs = 5 * 125;  // 5 frames asked for, 3 there: silence after
  plan.clips.push_back(c);
  mix::SourceStore store(8000, 1, "");
  auto compiled = mix::PrepareMix(plan, &store, nullptr);
  ASSERT_TRUE(compiled.ok()) << compiled.status.errorMessage;
  mix::MixPcmSource src(compiled.value);
  ASSERT_EQ(src.frameCount(), 8);
  std::vector<float> out(8, -1.f);
  ASSERT_EQ(src.Read(0, out.data(), 8), 8);
  const std::vector<float> want = {0, 0, 0, 1, 2, 3, 0, 0};
  EXPECT_EQ(out, want);
  std::vector<float> mid(3, -1.f);
  ASSERT_EQ(src.Read(3, mid.data(), 3), 3);
  EXPECT_EQ(mid, (std::vector<float>{1, 2, 3}));
  pa_release_buffer(id);
}

TEST(ExportPcmTest, AudioBufferMixReadsInPlace) {
  // Was AudioBufferSourceReadsInPlace: `audio: { buffer }` is a one-clip mix.
  std::vector<float> samples(1600);
  for (size_t i = 0; i < samples.size(); ++i) samples[i] = static_cast<float>(i);
  const std::string id = MakeOfflineBuffer(samples, 16000, 1);

  auto opened = mix::BufferMixSource(id);
  ASSERT_TRUE(opened.ok()) << opened.status.errorMessage;
  EXPECT_EQ(opened.value->sampleRate(), 16000);
  EXPECT_EQ(opened.value->channels(), 1);
  EXPECT_EQ(opened.value->frameCount(), 1600);
  std::vector<float> out(10);
  ASSERT_EQ(opened.value->Read(1595, out.data(), 10), 5);
  EXPECT_EQ(out[0], 1595.f);

  auto missing = mix::BufferMixSource("off_missing");
  EXPECT_FALSE(missing.ok());
  EXPECT_EQ(missing.status.errorCode, kErrInvalidArgument);
  pa_release_buffer(id);
}

