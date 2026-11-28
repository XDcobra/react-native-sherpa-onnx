// E24 / E15 / E16 on the real export (GPU compositor, Metal on the host):
// layers of other files over the clip (circle with a border, opacity, z
// order), two videos one after another, a still segment, the layers' sound in
// the mix with its volume, and the decoder budget's failure. The fixtures are
// flat clips of known luma and tone (scripts/compose/make_layer_fixtures.py),
// so every picture is checked by its luma at known places of every frame and
// the sound by its tones in the written file.

#include "VideoRegistry.h"
#include "codec/CodecArbiter.h"
#include "codec/CodecCatalog.h"
#include "codec/CodecRuntime.h"
#include "compose/DecoderBudget.h"
#include "core/MemoryBudget.h"
#include "decode/DecoderBackend.h"
#include "decode/DecoderPool.h"
#include "decode/FfmpegVideoDecoder.h"
#include "encode/EncoderBackend.h"
#include "encode/FakeEncoder.h"
#include "encode/GpuExportVideo.h"
#include "image/ImageRegistry.h"
#include "encode/VideoExportSession.h"
#if defined(__APPLE__)
#include "ImageIOImageDecoder.h"
#endif

#include "image/decode/vendor/stb_image_write.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <functional>
#include <thread>
#include <cstring>
#include <cstdio>
#include <memory>
#include <string>
#include <sys/stat.h>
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

#ifdef HAVE_FFMPEG

namespace {

std::string Fixture(const std::string& name) { return "test/fixtures/layers/" + name; }
std::string TempPath(const std::string& name) { return std::string(::testing::TempDir()) + name; }

/** Every frame the encoder got: size, pts and the luma plane. */
struct Frames {
  std::vector<int64_t> pts;
  std::vector<std::vector<uint8_t>> luma;
  int w = 0;
  int h = 0;
};

/** Called with the index of every frame the encoder gets (a test looks at the export while it runs). */
std::function<void(size_t)>& OnEncode() {
  static std::function<void(size_t)> fn;
  return fn;
}

class LumaEncoder : public FakeEncoder {
 public:
  explicit LumaEncoder(Frames* out) : out_(out) {}
  Status Encode(const RawFrame& frame, std::vector<EncodedPacket>* out) override {
    if (OnEncode()) OnEncode()(out_->pts.size());
    out_->pts.push_back(frame.ptsUs);
    out_->w = frame.nv12.width;
    out_->h = frame.nv12.height;
    std::vector<uint8_t> y(static_cast<size_t>(frame.nv12.width) * frame.nv12.height);
    for (int r = 0; r < frame.nv12.height; ++r) {
      std::memcpy(y.data() + static_cast<size_t>(r) * frame.nv12.width,
                  frame.nv12.y.data + static_cast<size_t>(r) * frame.nv12.y.stride,
                  static_cast<size_t>(frame.nv12.width));
    }
    out_->luma.push_back(std::move(y));
    return FakeEncoder::Encode(frame, out);
  }

 private:
  Frames* out_;
};

std::string WritePng(const std::string& name, int w, int h, uint8_t v, uint8_t a) {
  std::vector<uint8_t> px(static_cast<size_t>(w) * h * 4);
  for (size_t i = 0; i < px.size(); i += 4) {
    px[i] = px[i + 1] = px[i + 2] = v;
    px[i + 3] = a;
  }
  const std::string path = TempPath(name);
  FILE* f = fopen(path.c_str(), "wb");
  EXPECT_NE(f, nullptr);
  stbi_write_png_to_func(
      [](void* ctx, void* data, int size) {
        fwrite(data, 1, static_cast<size_t>(size), static_cast<FILE*>(ctx));
      },
      f, w, h, 4, px.data(), w * 4);
  fclose(f);
  return path;
}

/** Mono samples of the first audio stream of `path` (from its first sample). */
bool DecodeAudio(const std::string& path, int* rate, std::vector<float>* out) {
  AVFormatContext* fmt = nullptr;
  if (avformat_open_input(&fmt, path.c_str(), nullptr, nullptr) < 0) return false;
  std::unique_ptr<AVFormatContext, void (*)(AVFormatContext*)> hold(
      fmt, [](AVFormatContext* c) { avformat_close_input(&c); });
  if (avformat_find_stream_info(fmt, nullptr) < 0) return false;
  const int ai = av_find_best_stream(fmt, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
  if (ai < 0) return false;
  AVStream* st = fmt->streams[ai];
  const AVCodec* codec = avcodec_find_decoder(st->codecpar->codec_id);
  AVCodecContext* ctx = avcodec_alloc_context3(codec);
  avcodec_parameters_to_context(ctx, st->codecpar);
  if (avcodec_open2(ctx, codec, nullptr) < 0) {
    avcodec_free_context(&ctx);
    return false;
  }
  *rate = ctx->sample_rate;
  AVPacket* pkt = av_packet_alloc();
  AVFrame* frame = av_frame_alloc();
  auto drain = [&]() {
    while (avcodec_receive_frame(ctx, frame) >= 0) {
      const int ch = frame->ch_layout.nb_channels;
      for (int i = 0; i < frame->nb_samples; ++i) {
        float v = 0;
        if (frame->format == AV_SAMPLE_FMT_FLTP) {
          for (int c = 0; c < ch; ++c) v += reinterpret_cast<const float*>(frame->extended_data[c])[i];
          v /= ch;
        } else if (frame->format == AV_SAMPLE_FMT_FLT) {
          for (int c = 0; c < ch; ++c) v += reinterpret_cast<const float*>(frame->extended_data[0])[i * ch + c];
          v /= ch;
        }
        out->push_back(v);
      }
      av_frame_unref(frame);
    }
  };
  while (av_read_frame(fmt, pkt) >= 0) {
    if (pkt->stream_index == ai) {
      avcodec_send_packet(ctx, pkt);
      drain();
    }
    av_packet_unref(pkt);
  }
  avcodec_send_packet(ctx, nullptr);
  drain();
  av_frame_free(&frame);
  av_packet_free(&pkt);
  avcodec_free_context(&ctx);
  return !out->empty();
}

/** Amplitude of the tone `hz` in samples [a, b) (Goertzel). */
double Tone(const std::vector<float>& s, int rate, double hz, double fromS, double toS) {
  const size_t a = static_cast<size_t>(fromS * rate);
  const size_t b = std::min(s.size(), static_cast<size_t>(toS * rate));
  if (b <= a) return 0;
  const double w = 2 * M_PI * hz / rate;
  double re = 0;
  double im = 0;
  for (size_t i = a; i < b; ++i) {
    re += s[i] * std::cos(w * i);
    im += s[i] * std::sin(w * i);
  }
  return 2 * std::sqrt(re * re + im * im) / static_cast<double>(b - a);
}

class ExportLayersTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ResetDecoderFactoryForTest();
    RegisterBundledVideoSwDecoders();
    RegisterEncoderFactory([this]() {
      return std::unique_ptr<EncoderBackend>(new LumaEncoder(&frames_));
    });
    RegisterFakeEncoderProvidersForTest();
    DecoderPool::Instance().CloseAll();
    VideoRegistry::Instance().SetCacheDir("/tmp");
    sherpa_onnx::codec::CodecRuntime::Instance().Init(8LL * 1024 * 1024 * 1024);
#if defined(__APPLE__)
    compose::RegisterImageIODecoder();
#endif
    auto& budget = compose::DecoderBudget::Instance();
    budget.ResetForTest();
    budget.SetDevice(8LL << 30, 8);
    budget.SetHardwareCapacity([](const compose::DecodeStream&) {
      compose::HardwareDecodeCapacity c;
      c.present = true;
      c.instances = 8;
      c.fps = 1000;
      return c;
    });
  }
  void TearDown() override {
    for (const auto& id : ids_) VideoRegistry::Instance().Release(id);
    DecoderPool::Instance().CloseAll();
    ResetDecoderFactoryForTest();
    ResetEncoderFactoryForTest();
    MemoryBudget::Instance().ResetUsedForTest();
    sherpa_onnx::codec::CodecArbiter::Instance().ResetForTest();
    compose::DecoderBudget::Instance().ResetForTest();
    OnEncode() = nullptr;
  }

  std::string Open(const std::string& fixture) {
    auto opened = VideoRegistry::Instance().CreateOfflineFromFile(Fixture(fixture));
    EXPECT_TRUE(opened.ok()) << opened.status.errorMessage;
    if (!opened.ok()) return "";
    ids_.push_back(opened.value->id());
    return opened.value->id();
  }

  Status Export(const std::string& id, VideoExportOptions& opts, const std::string& name) {
    frames_ = Frames();
    path_ = TempPath(name);
    unlink(path_.c_str());
    opts.bitrate = 400000;
    opts.decodePolicy = sherpa_onnx::codec::Policy::Software;
    return VideoExportSession::Run(id, path_, "mp4", opts, nullptr, nullptr);
  }

  int Y(size_t frame, int x, int y) const {
    return frames_.luma[frame][static_cast<size_t>(y) * frames_.w + x];
  }

  Frames frames_;
  std::string path_;
  std::vector<std::string> ids_;
};

}  // namespace

TEST_F(ExportLayersTest, FacecamCircleWithABorderOverTheClip) {
  const std::string main = Open("layer_dark_160x90_30.mp4");
  const std::string cam = Open("layer_bright_120x90_24.mp4");
  VideoExportOptions opts;
  opts.audioSource = ExportAudioSource::None;
  // A circle top right: 0.3 of 160 = 48 px across, centred on (120, 27).
  opts.compositionJson = "{\"sources\":[{\"video\":\"" + cam +
                         "\"}],\"layers\":[{\"source\":1,\"fromUs\":0,\"toUs\":2000000,"
                         "\"cx\":0.75,\"cy\":0.3,\"w\":0.3,\"shape\":\"circle\","
                         "\"border\":{\"width\":0.05,\"color\":\"#000000\"}}]}";
  auto st = Export(main, opts, "layers_circle.mp4");
  ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
  ASSERT_EQ(frames_.pts.size(), 60u) << "the clip's frames";
  ASSERT_EQ(frames_.w, 160);
  ASSERT_EQ(frames_.h, 90);
  EXPECT_EQ(opts.report.decoders, 2);
  for (size_t f = 0; f < frames_.pts.size(); f += 7) {
    EXPECT_NEAR(Y(f, 120, 27), 208, 8) << "the camera in the circle, frame " << f;
    EXPECT_NEAR(Y(f, 20, 60), 43, 8) << "the clip outside the box, frame " << f;
    EXPECT_NEAR(Y(f, 98, 7), 43, 10) << "the clip in the box's corner (outside the circle), frame " << f;
    // The border: 0.05 of 90 = 4.5 px inside the circle's edge (radius 24).
    EXPECT_LT(Y(f, 120 + 22, 27), 60) << "the black border, frame " << f;
  }
}

TEST_F(ExportLayersTest, ImageLayerWithOpacityAndZOrder) {
  const std::string main = Open("layer_dark_160x90_30.mp4");
  const std::string mid = Open("layer_mid_96x96_60.mp4");
  const std::string white = WritePng("layers_white.png", 32, 32, 255, 255);
  VideoExportOptions opts;
  opts.audioSource = ExportAudioSource::None;
  opts.toUs = 1000000;
  // The mid-grey 60 fps clip on the left half (z 1), the white image at half
  // opacity over its right part and beyond (z 2, drawn later).
  opts.compositionJson = "{\"sources\":[{\"video\":\"" + mid + "\"},{\"image\":\"" + white +
                         "\"}],\"layers\":["
                         "{\"source\":1,\"fromUs\":0,\"toUs\":1000000,\"cx\":0.25,\"cy\":0.5,"
                         "\"w\":0.5,\"sourceRect\":[0,0.125,1,0.75],\"z\":1},"
                         "{\"source\":2,\"fromUs\":0,\"toUs\":1000000,\"cx\":0.5,\"cy\":0.5,"
                         "\"w\":0.4,\"opacity\":0.5,\"z\":2}]}";
  auto st = Export(main, opts, "layers_opacity.mp4");
  ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
  ASSERT_EQ(frames_.pts.size(), 30u);
  const size_t f = 15;
  EXPECT_NEAR(Y(f, 10, 45), 126, 8) << "the mid clip alone";
  EXPECT_NEAR(Y(f, 150, 45), 43, 8) << "the dark clip alone";
  // White at half over mid grey, and over the dark clip (RGB blend, then Y').
  EXPECT_NEAR(Y(f, 70, 45), 16 + 219 * (0.5 * 1.0 + 0.5 * 0.5), 8) << "image over the mid clip";
  EXPECT_NEAR(Y(f, 90, 45), 16 + 219 * (0.5 * 1.0 + 0.5 * 0.125), 8) << "image over the dark clip";
}

TEST_F(ExportLayersTest, TwoVideosOneAfterAnother) {
  const std::string main = Open("layer_dark_160x90_30.mp4");
  const std::string other = Open("layer_bright_120x90_24.mp4");
  VideoExportOptions opts;
  opts.audioSource = ExportAudioSource::None;
  opts.segments = {{0, 1000000}, ExportRange::Of(1, 0, 1000000)};
  opts.compositionJson =
      "{\"sources\":[{\"video\":\"" + other + "\"}],\"pieces\":[0,1]}";
  auto st = Export(main, opts, "layers_two_videos.mp4");
  ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
  ASSERT_EQ(frames_.pts.size(), 30u + 24u);
  for (size_t f = 1; f < frames_.pts.size(); ++f) EXPECT_GT(frames_.pts[f], frames_.pts[f - 1]);
  EXPECT_NEAR(static_cast<double>(frames_.pts[30]), 1e6, 2) << "the second video starts at 1 s";
  EXPECT_NEAR(Y(10, 80, 45), 43, 8);
  EXPECT_NEAR(Y(40, 80, 45), 208, 8) << "the second video fills the canvas";
  EXPECT_NEAR(Y(40, 2, 2), 208, 8);
}

TEST_F(ExportLayersTest, StillSegmentThenTheClip) {
  const std::string main = Open("layer_dark_160x90_30.mp4");
  const std::string white = WritePng("layers_still.png", 64, 36, 255, 255);
  VideoExportOptions opts;
  opts.audioSource = ExportAudioSource::None;
  opts.segments = {ExportRange::Still(1, 500000), {0, 500000}};
  opts.compositionJson = "{\"sources\":[{\"image\":\"" + white + "\"}],\"pieces\":[1,0]}";
  auto st = Export(main, opts, "layers_still.mp4");
  ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
  ASSERT_EQ(frames_.pts.size(), 15u + 15u);
  EXPECT_NEAR(Y(3, 80, 45), 235, 6) << "the still";
  EXPECT_NEAR(Y(20, 80, 45), 43, 8) << "then the clip";
  EXPECT_EQ(opts.report.decoders, 1) << "the image needs no decoder";
}

TEST_F(ExportLayersTest, LayerSoundIsMixedWithItsVolume) {
  const std::string main = Open("layer_dark_160x90_30.mp4");
  const std::string cam = Open("layer_bright_120x90_24.mp4");
  VideoExportOptions opts;
  opts.audioSource = ExportAudioSource::Track;
  opts.compositionJson = "{\"sources\":[{\"video\":\"" + cam +
                         "\"}],\"layers\":[{\"source\":1,\"fromUs\":500000,\"toUs\":1500000,"
                         "\"cx\":0.5,\"cy\":0.5,\"w\":0.5,\"volume\":0.5}]}";
  auto st = Export(main, opts, "layers_sound.mp4");
  ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
  int rate = 0;
  std::vector<float> s;
  ASSERT_TRUE(DecodeAudio(path_, &rate, &s));
  // The fixtures' tones have an amplitude of 0.075 (ffmpeg's sine at 1/8,
  // times 0.6). The clip's 440 Hz all along; the layer's 880 Hz at half of
  // that only while the layer is on.
  EXPECT_NEAR(Tone(s, rate, 440, 0.1, 0.4), 0.075, 0.01);
  EXPECT_NEAR(Tone(s, rate, 440, 0.7, 1.3), 0.075, 0.01);
  EXPECT_LT(Tone(s, rate, 880, 0.1, 0.4), 0.003) << "before the layer";
  EXPECT_NEAR(Tone(s, rate, 880, 0.7, 1.3), 0.0375, 0.006) << "the layer at volume 0.5";
  EXPECT_LT(Tone(s, rate, 880, 1.6, 1.9), 0.003) << "after the layer";
}

TEST_F(ExportLayersTest, OverTheDecoderBudgetFailsBeforeAnyFrame) {
  auto& budget = compose::DecoderBudget::Instance();
  budget.SetHardwareCapacity(nullptr);
  budget.SetDevice(8LL << 30, 1);  // one software decoder, no hardware
  const std::string main = Open("layer_dark_160x90_30.mp4");
  const std::string cam = Open("layer_bright_120x90_24.mp4");
  VideoExportOptions opts;
  opts.audioSource = ExportAudioSource::None;
  opts.compositionJson = "{\"sources\":[{\"video\":\"" + cam +
                         "\"}],\"layers\":[{\"source\":1,\"fromUs\":0,\"toUs\":2000000,"
                         "\"cx\":0.5,\"cy\":0.5,\"w\":0.5}]}";
  auto st = Export(main, opts, "layers_budget.mp4");
  ASSERT_FALSE(st.ok);
  EXPECT_EQ(st.errorCode, kErrDecoderBudget) << st.errorMessage;
  EXPECT_NE(st.errorMessage.find("decodes 2 videos at once"), std::string::npos) << st.errorMessage;
  EXPECT_NE(st.errorMessage.find("runs 1"), std::string::npos) << st.errorMessage;
  EXPECT_TRUE(frames_.pts.empty()) << "nothing was encoded";
  // One after another still fits (opened at its first frame instead of ahead).
  VideoExportOptions seq;
  seq.audioSource = ExportAudioSource::None;
  seq.segments = {{0, 1000000}, ExportRange::Of(1, 0, 1000000)};
  seq.compositionJson = "{\"sources\":[{\"video\":\"" + cam + "\"}],\"pieces\":[0,1]}";
  st = Export(main, seq, "layers_budget_seq.mp4");
  ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
  EXPECT_EQ(frames_.pts.size(), 54u);
  EXPECT_EQ(seq.report.decoders, 1);
}

TEST_F(ExportLayersTest, AStillOfTheCompositionIsItsExportFrame) {
  const std::string main = Open("layer_dark_160x90_30.mp4");
  const std::string cam = Open("layer_bright_120x90_24.mp4");
  VideoExportOptions opts;
  opts.audioSource = ExportAudioSource::None;
  opts.compositionJson = "{\"sources\":[{\"video\":\"" + cam +
                         "\"}],\"layers\":[{\"source\":1,\"fromUs\":0,\"toUs\":2000000,"
                         "\"cx\":0.75,\"cy\":0.3,\"w\":0.3,\"shape\":\"round\",\"cornerRadius\":0.3}]}";
  std::string img;
  auto st = RenderGpuExportStill(main, 1000000, opts, &img);
  ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
  ASSERT_FALSE(img.empty());
  auto st2 = Export(main, opts, "layers_still_parity.mp4");
  ASSERT_TRUE(st2.ok) << st2.errorMessage;
  // The still at 1 s is output frame 30 of the export.
  int w = 0;
  int h = 0;
  const uint8_t* rgb = sherpa_onnx::image::ImageRegistry::Instance().GetFrameRgbPtr(img, 0, &w, &h);
  ASSERT_NE(rgb, nullptr);
  EXPECT_EQ(w, 160);
  const uint8_t* centre = rgb + (static_cast<size_t>(27) * 160 + 120) * 3;
  EXPECT_NEAR(centre[0], 224, 8) << "the layer in the still";
  EXPECT_NEAR(Y(30, 120, 27), 208, 8) << "the layer in the export frame";
  sherpa_onnx::image::ImageRegistry::Instance().Release(img);
}


// X-7: a clip that is exported alone is a decoder the budget counts while it
// runs (it reserved nothing: a composition planned meanwhile saw the whole
// device free), and the reservation goes with the export.
TEST_F(ExportLayersTest, AClipExportedAloneHoldsItsDecoderInTheBudgetWhileItRuns) {
  auto& budget = compose::DecoderBudget::Instance();
  budget.SetHardwareCapacity(nullptr);
  budget.SetDevice(8LL << 30, 8);  // two software decoders at this size
  const std::string main = Open("layer_dark_160x90_30.mp4");
  int heldDuring = -1;
  bool otherPlanFits = true;
  OnEncode() = [&](size_t i) {
    if (i != 5) return;
    heldDuring = budget.Totals().decoders();
    compose::SourceUse a;
    a.source = 0;
    a.stream.width = 160;
    a.stream.height = 90;
    a.first = 0;
    a.past = 10;
    compose::SourceUse b = a;
    b.source = 1;
    compose::DecoderPlan plan;
    otherPlanFits = budget.Plan({a, b}, &plan).ok;
  };
  VideoExportOptions opts;
  opts.audioSource = ExportAudioSource::None;
  auto st = Export(main, opts, "layers_alone_budget.mp4");
  ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
  EXPECT_EQ(heldDuring, 1);
  EXPECT_FALSE(otherPlanFits) << "two more do not fit beside the exported clip";
  EXPECT_EQ(budget.Totals().owners, 0) << "released with the export";
}

// A clip alone never fails on the budget (one decoder always runs), also when
// other compositions hold everything.
TEST_F(ExportLayersTest, AClipExportedAloneRunsOverTheBudget) {
  auto& budget = compose::DecoderBudget::Instance();
  budget.SetHardwareCapacity(nullptr);
  budget.SetDevice(8LL << 30, 1);  // one software decoder
  compose::SourceUse u;
  u.stream.width = 160;
  u.stream.height = 90;
  u.first = 0;
  u.past = 10;
  compose::DecoderPlan held;
  ASSERT_TRUE(budget.PlanAndReserve("other-export", {u}, &held).ok);
  const std::string main = Open("layer_dark_160x90_30.mp4");
  VideoExportOptions opts;
  opts.audioSource = ExportAudioSource::None;
  auto st = Export(main, opts, "layers_alone_over.mp4");
  ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
  EXPECT_GE(frames_.pts.size(), 30u);
  EXPECT_EQ(budget.Totals().owners, 1) << "only the other export's hold is left";
}

// Open item 8 (P12), unchanged by the budget counting a clip alone: a preview
// keeps its software decoder slot, a batch of thumbnails then fails at once
// with `VIDEO_DECODER_BUSY` (not with the decoder budget's code) and holds
// nothing in the budget afterwards.
TEST_F(ExportLayersTest, ThumbnailsFailBusyWhileAPreviewKeepsTheSoftwareSlots) {
  using sherpa_onnx::codec::CodecArbiter;
  using sherpa_onnx::codec::ResourceClass;
  const std::string main = Open("layer_dark_160x90_30.mp4");
  std::vector<sherpa_onnx::codec::Lease> preview;
  const int slots = CodecArbiter::Instance().Max(ResourceClass::SwVideoDecode);
  for (int i = 0; i < slots; ++i) {
    auto l = CodecArbiter::Instance().TryAcquire(ResourceClass::SwVideoDecode,
                                                 "preview:" + std::to_string(i));
    ASSERT_TRUE(l.ok());
    preview.push_back(std::move(l.value));
  }
  VideoExportOptions opts;
  opts.decodePolicy = sherpa_onnx::codec::Policy::Software;
  GpuThumbnails th;
  auto st = RenderGpuThumbnails(main, {0, 500000}, opts, &th);
  ASSERT_FALSE(st.ok);
  EXPECT_EQ(st.errorCode, kErrDecoderBusy) << st.errorMessage;
  EXPECT_EQ(compose::DecoderBudget::Instance().Totals().owners, 0);
  preview.clear();
  auto again = RenderGpuThumbnails(main, {0, 500000}, opts, &th);
  EXPECT_TRUE(again.ok) << again.errorCode << " " << again.errorMessage;
}


// --- X-10 / X-11: decoder lifetime and cancel latency, with a "platform"
// decoder (FFmpeg behind the interface) that counts what is open and can fail
// or stall on demand. -------------------------------------------------------

namespace {

struct DecoderProbe {
  std::atomic<int> open{0};
  std::atomic<int> peak{0};
  std::atomic<int> opened{0};
  /** Submit fails from this packet on (a hardware decoder giving up midstream); -1 = never. */
  std::atomic<int> failFromPacket{-1};
  /** Submit says "full" and the wait blocks from this packet on (a stuck codec); -1 = never. */
  std::atomic<int> stallFromPacket{-1};
  void Reset() {
    open = 0;
    peak = 0;
    opened = 0;
    failFromPacket = -1;
    stallFromPacket = -1;
  }
};

DecoderProbe& Probe() {
  static DecoderProbe p;
  return p;
}

class ProbedDecoder : public DecoderBackend {
 public:
  ~ProbedDecoder() override { Close(); }
  Status Configure(const VideoTrackInfo& track) override {
    Status st = inner_.Configure(track);
    if (st.ok && !counted_) {
      counted_ = true;
      ++Probe().opened;
      const int now = ++Probe().open;
      int peak = Probe().peak.load();
      while (now > peak && !Probe().peak.compare_exchange_weak(peak, now)) {
      }
    }
    return st;
  }
  Status Submit(const EncodedPacket& p) override {
    const int n = packets_;
    const int fail = Probe().failFromPacket.load();
    if (fail >= 0 && n >= fail) return Status::Fail(kErrDecodeFailed, "probe decoder gave up");
    const int stall = Probe().stallFromPacket.load();
    if (stall >= 0 && n >= stall) return Status::Fail(kErrTryAgain, "probe decoder is stuck");
    ++packets_;
    return inner_.Submit(p);
  }
  Status Flush() override { return inner_.Flush(); }
  Status SignalEnd() override { return inner_.SignalEnd(); }
  bool Receive(DecodedRawFrame* out) override { return Stalled() ? false : inner_.Receive(out); }
  bool ReceiveWait(DecodedRawFrame* out, int64_t timeoutUs) override {
    if (Stalled()) {
      std::this_thread::sleep_for(std::chrono::microseconds(timeoutUs));
      return false;
    }
    return inner_.Receive(out);
  }
  void Close() override {
    inner_.Close();
    if (counted_) {
      counted_ = false;
      --Probe().open;
    }
  }
  int submitCount() const override { return inner_.submitCount(); }
  int flushCount() const override { return inner_.flushCount(); }

 private:
  bool Stalled() const {
    const int stall = Probe().stallFromPacket.load();
    return stall >= 0 && packets_ >= stall;
  }
  FfmpegVideoDecoder inner_;
  int packets_ = 0;
  bool counted_ = false;
};

class ExportDecodersTest : public ExportLayersTest {
 protected:
  void SetUp() override {
    ExportLayersTest::SetUp();
    Probe().Reset();
    sherpa_onnx::codec::CodecCatalog::Instance().Clear();
    RegisterFakeEncoderProvidersForTest();
    RegisterBundledVideoSwDecoders();
    RegisterNamedVideoCodec("mc.hw", "h264", false, true, 0, 0, 4096, 4096, 2, 2, 0, 16, 16, 8, 0);
    SetNamedDecoderOpener([](const std::string& name) -> std::unique_ptr<DecoderBackend> {
      if (name == "mc.hw") return std::make_unique<ProbedDecoder>();
      return nullptr;
    });
  }
  void TearDown() override {
    SetNamedDecoderOpener({});
    sherpa_onnx::codec::CodecCatalog::Instance().Clear();
    ExportLayersTest::TearDown();
  }

  /** `Export` with the default decoder policy (the "platform" decoder first). */
  Status ExportAuto(const std::string& id, VideoExportOptions& opts, const std::string& name,
                    std::atomic<bool>* cancel = nullptr) {
    frames_ = Frames();
    path_ = TempPath(name);
    unlink(path_.c_str());
    opts.bitrate = 400000;
    return VideoExportSession::Run(id, path_, "mp4", opts, cancel, nullptr);
  }

  /** The clip, a blank of `blankFrames`, then the second video: it opens `blankFrames - 30 - 8` ahead. */
  void ClipBlankClip(const std::string& main, const std::string& cam, int64_t blankFrames,
                     VideoExportOptions* opts) {
    opts->audioSource = ExportAudioSource::None;
    opts->segments = {{0, 1000000},
                      ExportRange::Blank(blankFrames * 1000000 / 30 + 1),
                      ExportRange::Of(1, 0, 1000000)};
    opts->compositionJson = "{\"sources\":[{\"video\":\"" + cam + "\"}],\"pieces\":[0,0,1]}";
  }
};

}  // namespace

// Thumbnails open a source at its first frame and close it after its last
// (lead 0): the previous source did not wait for eight more thumbnails, which
// held two decoders where the plan counted one.
TEST_F(ExportDecodersTest, ThumbnailsCloseASourceBeforeTheNextOpens) {
  const std::string main = Open("layer_dark_160x90_30.mp4");
  const std::string cam = Open("layer_bright_120x90_24.mp4");
  VideoExportOptions opts;
  opts.audioSource = ExportAudioSource::None;
  opts.segments = {{0, 1000000}, ExportRange::Of(1, 0, 1000000)};
  opts.compositionJson = "{\"sources\":[{\"video\":\"" + cam + "\"}],\"pieces\":[0,1]}";
  GpuThumbnails th;
  auto st = RenderGpuThumbnails(main, {0, 100000, 200000, 1100000, 1200000}, opts, &th);
  ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
  EXPECT_EQ(Probe().opened.load(), 2);
  EXPECT_EQ(Probe().peak.load(), 1) << "the first source was closed before the second opened";
}

// A source that ends exactly when the next one opens ahead (its retire point
// is the next one's open point): the plan frees the first decoder there, so
// the first closes before the second opens, not after.
TEST_F(ExportDecodersTest, ASourceClosesBeforeTheNextOneOpensWhereThePlanFreedIt) {
  const std::string main = Open("layer_dark_160x90_30.mp4");
  const std::string cam = Open("layer_bright_120x90_24.mp4");
  VideoExportOptions opts;
  // The clip's last frame is 29; it is closed 8 frames later (38); the second
  // video (first frame 68) opens 30 frames ahead of it: also at 38.
  ClipBlankClip(main, cam, 38, &opts);
  auto st = ExportAuto(main, opts, "decoders_adjacent.mp4");
  ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
  ASSERT_EQ(frames_.pts.size(), 30u + 38u + 24u);
  EXPECT_EQ(Probe().opened.load(), 2);
  EXPECT_EQ(Probe().peak.load(), 1);
}

// A hardware decoder that gives up midstream hands over to the software
// decoder once; the report then names the decoder that finished the job (it
// kept the hardware decoder's name), and the swap waits for the frames that
// still sample the old decoder's images.
TEST_F(ExportDecodersTest, TheReportNamesTheSoftwareDecoderAfterTheFallback) {
  const std::string main = Open("layer_dark_160x90_30.mp4");
  Probe().failFromPacket = 20;
  VideoExportOptions opts;
  opts.audioSource = ExportAudioSource::None;
  auto st = ExportAuto(main, opts, "decoders_fallback.mp4");
  ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
  EXPECT_EQ(Probe().opened.load(), 1) << "the hardware decoder opened once";
  EXPECT_EQ(Probe().open.load(), 0) << "and was closed";
  EXPECT_GE(frames_.pts.size(), 30u);
  EXPECT_EQ(opts.decoderDecision.tier, sherpa_onnx::codec::Tier::Software)
      << opts.decoderDecision.provider;
  EXPECT_EQ(opts.decoderDecision.provider, "ffmpeg.h264");
}

// X-11: a cancel while the decoder is stuck returns at once, not after the
// decoder's wait ran out (seconds).
TEST_F(ExportDecodersTest, ACancelDuringABlockedDecodeReturnsAtOnce) {
  const std::string main = Open("layer_dark_160x90_30.mp4");
  Probe().stallFromPacket = 4;
  VideoExportOptions opts;
  opts.audioSource = ExportAudioSource::None;
  std::atomic<bool> cancel{false};
  Status st;
  std::atomic<bool> done{false};
  const auto t0 = std::chrono::steady_clock::now();
  std::thread run([&] {
    st = ExportAuto(main, opts, "decoders_cancel.mp4", &cancel);
    done = true;
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(250));
  ASSERT_FALSE(done.load()) << "the decoder is stuck: the export waits";
  const auto tCancel = std::chrono::steady_clock::now();
  cancel = true;
  run.join();
  const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::steady_clock::now() - tCancel)
                      .count();
  (void)t0;
  EXPECT_EQ(st.errorCode, kErrCancelled) << st.errorMessage;
  EXPECT_LT(ms, 100) << "from the cancel to the return";
  EXPECT_EQ(Probe().open.load(), 0) << "the stuck decoder was closed";
  struct stat sb;
  EXPECT_NE(stat(path_.c_str(), &sb), 0) << "no file is left";
}

// A cancel while the first frame is awaited (the decoder is stuck from its first
// packet): nothing between the start of the run and the first frame looked at it.
TEST_F(ExportDecodersTest, ACancelBeforeTheFirstFrameReturnsAtOnce) {
  const std::string main = Open("layer_dark_160x90_30.mp4");
  Probe().stallFromPacket = 0;
  VideoExportOptions opts;
  opts.audioSource = ExportAudioSource::None;
  std::atomic<bool> cancel{false};
  Status st;
  std::atomic<bool> done{false};
  std::thread run([&] {
    st = ExportAuto(main, opts, "decoders_cancel_first.mp4", &cancel);
    done = true;
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(250));
  ASSERT_FALSE(done.load()) << "no frame arrives: the export waits for the first one";
  const auto tCancel = std::chrono::steady_clock::now();
  cancel = true;
  run.join();
  const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::steady_clock::now() - tCancel)
                      .count();
  EXPECT_EQ(st.errorCode, kErrCancelled) << st.errorMessage;
  EXPECT_LT(ms, 100) << "from the cancel to the return";
  EXPECT_EQ(Probe().open.load(), 0);
}

#endif  // HAVE_FFMPEG
