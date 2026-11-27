#import <AVFoundation/AVFoundation.h>

#include <gtest/gtest.h>

#include <chrono>
#include <cstdlib>
#include <memory>
#include <vector>

#include "DecodedSampleBufferRenderer.h"
#include "SampleBufferAudioRenderer.h"
#include "SampleBufferVideoRenderer.h"
#include "VideoRegistry.h"
#include "VideoToolboxDecoder.h"
#include "decode/FfmpegVideoDecoder.h"
#include "preview/VideoFeeder.h"

using namespace sherpa_onnx::video;
using namespace sherpa_onnx::video::preview;

// The iOS preview renderers on the B-frame clip (decode order 30K 34 32 31 33 38 36 35
// 37 ...). The frame a renderer reports as the first one shown after a seek is the seek
// result, the position and the time the clock starts from, so it must be the frame the
// layer displays first: the lowest pts at or after the target (presentation order),
// whatever order the packets go in. The hardware renderer hands packets to the display
// layer, which decodes them itself; the software renderer decodes with FFmpeg (output in
// presentation order, lagging its input: B-frame reorder, frame threads) or with
// VideoToolbox's software decoder (output in decode order, asynchronously; the default
// display decoder on the simulator, which has no hardware decoder).
//
// Frame N of the clip is at N/30 s.
namespace {

constexpr const char* kClip = "test/fixtures/videobuffer/h264_720p_5s_b.mp4";

struct Target {
  int64_t requestUs;
  int frame;  // the frame an exact seek lands on (Android's preview lands there too)
};

// Mid-frame and near frame boundaries; 3, 37, 61 and 70 are B-frames.
const Target kExact[] = {{101000, 3},    {1250000, 37},  {2017000, 61},
                         {2345000, 70},  {3001000, 90},  {3517000, 106},
                         {3950000, 118}};

int64_t FramePts(int n) { return n * 1000000LL / 30; }

void Spin(double seconds) {
  [[NSRunLoop currentRunLoop]
      runUntilDate:[NSDate dateWithTimeIntervalSinceNow:seconds]];
}

/**
 * A preview's picture path without the player: the display layer on a paused
 * synchronizer clock (as the view attaches it), one renderer, and seeks run the
 * way the player runs them (clock paused at the target, flush, a new feeder, the
 * preroll, pumps until the renderer reports its first frame; the clock then
 * moves to that frame).
 */
struct Rig {
  AVSampleBufferDisplayLayer* layer = [[AVSampleBufferDisplayLayer alloc] init];
  std::unique_ptr<SynchronizerClock> clock = SynchronizerClock::CreateStandalone();
  std::shared_ptr<OfflineVideoEntry> entry;
  IVideoRenderer* renderer = nullptr;
  uint64_t gen = 0;
  std::vector<int64_t> handed;  // frames the renderer gave the layer to display

  bool Open() {
    auto opened = VideoRegistry::Instance().CreateOfflineFromFile(kClip);
    if (!opened.ok()) return false;
    entry = opened.value;
    return clock != nullptr && clock->AttachVideoLayer((__bridge void*)layer);
  }
  ~Rig() {
    if (entry) VideoRegistry::Instance().Release(entry->id());
  }
  const VideoTrackInfo& track() { return entry->packets()->track(); }

  /** The first frame the renderer reports for a seek to `tUs`, or -1. */
  int64_t Seek(int64_t tUs, SeekMode mode, int64_t* targetUs = nullptr) {
    ++gen;
    clock->SetRate(0, tUs);
    renderer->Flush(gen);
    int64_t first = -1;
    const uint64_t g = gen;
    renderer->onFirstFrameShown = [&first, g](uint64_t got, int64_t pts) {
      if (got == g && first < 0) first = pts;
    };
    handed.clear();
    renderer->onFrameShown = [this, g](uint64_t got, int64_t pts) {
      if (got == g) handed.push_back(pts);
    };
    VideoFeeder feeder(entry, renderer);
    feeder.Start(tUs, mode, gen);
    renderer->SetPrerollUntil(mode == SeekMode::Accurate ? feeder.targetUs() : tUs);
    if (targetUs) *targetUs = feeder.targetUs();
    for (int i = 0; i < 400 && first < 0; ++i) {
      feeder.Pump();
      Spin(0.002);
      renderer->Drain(tUs, 0, 0);  // the player's pump drains the renderer each tick
    }
    if (first >= 0) clock->SetRate(0, first);
    renderer->onFirstFrameShown = nullptr;
    renderer->onFrameShown = nullptr;
    return first;
  }
};

/**
 * Exact seeks: the reported first frame is the target, and nothing before it
 * is handed to the layer.
 */
void ExpectExactSeeksLandOnTheTargetFrame(Rig* rig, const char* path) {
  for (const Target& t : kExact) {
    int64_t targetUs = -1;
    const int64_t shown = rig->Seek(t.requestUs, SeekMode::Accurate, &targetUs);
    EXPECT_NEAR(static_cast<double>(targetUs), static_cast<double>(FramePts(t.frame)), 1.0)
        << path << " feeder target for " << t.requestUs;
    EXPECT_EQ(shown, targetUs) << path << " seek to " << t.requestUs << " reported "
                               << shown << " (frame " << (shown * 30 + 500000) / 1000000
                               << "), the target is frame " << t.frame;
    for (const int64_t pts : rig->handed) {
      EXPECT_GE(pts, targetUs) << path << " handed a frame before the target "
                               << "of the seek to " << t.requestUs;
    }
  }
}

void HardwareRenderer(Rig* rig, SampleBufferVideoRenderer* r) {
  r->SetLayer((__bridge void*)rig->layer);
  ASSERT_TRUE(r->Configure(rig->track()).ok);
  rig->renderer = r;
}

void SoftwareRenderer(Rig* rig, DecodedSampleBufferRenderer* r,
                      std::shared_ptr<DecoderBackend> decoder =
                          std::make_shared<FfmpegVideoDecoder>()) {
  r->SetLayer((__bridge void*)rig->layer);
  r->SetDecoder(std::move(decoder));
  ASSERT_TRUE(r->Configure(rig->track()).ok);
  rig->renderer = r;
}

}  // namespace

TEST(IosPreviewBFrameSeek, HardwareRendererReportsTheTargetFrame) {
  Rig rig;
  ASSERT_TRUE(rig.Open());
  SampleBufferVideoRenderer renderer;
  ASSERT_NO_FATAL_FAILURE(HardwareRenderer(&rig, &renderer));
  ExpectExactSeeksLandOnTheTargetFrame(&rig, "hardware");
  renderer.Close();
}

TEST(IosPreviewBFrameSeek, SoftwareRendererReportsTheTargetFrame) {
  Rig rig;
  ASSERT_TRUE(rig.Open());
  DecodedSampleBufferRenderer renderer;
  ASSERT_NO_FATAL_FAILURE(SoftwareRenderer(&rig, &renderer));
  ExpectExactSeeksLandOnTheTargetFrame(&rig, "software");
  renderer.Close();
}

TEST(IosPreviewBFrameSeek, SoftwareRendererOnVideoToolboxReportsTheTargetFrame) {
  Rig rig;
  ASSERT_TRUE(rig.Open());
  DecodedSampleBufferRenderer renderer;
  ASSERT_NO_FATAL_FAILURE(SoftwareRenderer(
      &rig, &renderer,
      std::make_shared<VideoToolboxDecoder>(VideoToolboxDecoder::Mode::Software)));
  ExpectExactSeeksLandOnTheTargetFrame(&rig, "software (VideoToolbox)");
  EXPECT_EQ(rig.Seek(1250000, SeekMode::ClosestKeyframe), FramePts(30))
      << "software (VideoToolbox), keyframe seek";
  EXPECT_NEAR(static_cast<double>(rig.Seek(4990000, SeekMode::Accurate)),
              static_cast<double>(FramePts(149)), 1.0)
      << "software (VideoToolbox), last frame";
  renderer.Close();
}

// The last frames of the clip come out of a decoder with a reorder delay only once it is
// told the stream ended: an exact seek to the last frame must still show it (and settle).
TEST(IosPreviewBFrameSeek, ASeekToTheLastFrameShowsIt) {
  Rig rig;
  ASSERT_TRUE(rig.Open());
  SampleBufferVideoRenderer hw;
  ASSERT_NO_FATAL_FAILURE(HardwareRenderer(&rig, &hw));
  EXPECT_NEAR(static_cast<double>(rig.Seek(4990000, SeekMode::Accurate)),
              static_cast<double>(FramePts(149)), 1.0)
      << "hardware";
  hw.Close();

  DecodedSampleBufferRenderer sw;
  ASSERT_NO_FATAL_FAILURE(SoftwareRenderer(&rig, &sw));
  for (const int frame : {149, 148, 147}) {
    const int64_t shown = rig.Seek(FramePts(frame) + 1000, SeekMode::Accurate);
    EXPECT_NEAR(static_cast<double>(shown), static_cast<double>(FramePts(frame)), 1.0)
        << "software, frame " << frame;
  }
  sw.Close();
}

// A keyframe seek shows the keyframe it decodes from (its first packet), as before.
TEST(IosPreviewBFrameSeek, AKeyframeSeekShowsTheKeyframe) {
  Rig rig;
  ASSERT_TRUE(rig.Open());
  SampleBufferVideoRenderer hw;
  ASSERT_NO_FATAL_FAILURE(HardwareRenderer(&rig, &hw));
  EXPECT_EQ(rig.Seek(1250000, SeekMode::ClosestKeyframe), FramePts(30)) << "hardware";
  EXPECT_EQ(rig.Seek(2400000, SeekMode::Keyframe), FramePts(60)) << "hardware";
  hw.Close();
  DecodedSampleBufferRenderer sw;
  ASSERT_NO_FATAL_FAILURE(SoftwareRenderer(&rig, &sw));
  EXPECT_EQ(rig.Seek(1250000, SeekMode::ClosestKeyframe), FramePts(30)) << "software";
  sw.Close();
}

// A seek back while the decoder still holds frames of the old position (packets
// of the following GOP fed after the last seek's first frame, as playback goes
// on): none of them is handed to the layer, and the seek lands on its target.
// VideoToolbox finishes such frames asynchronously, in the flush the seek starts
// with.
TEST(IosPreviewBFrameSeek, ASeekBackShowsNoFrameOfTheOldPosition) {
  Rig rig;
  ASSERT_TRUE(rig.Open());
  auto vt = std::make_shared<VideoToolboxDecoder>(VideoToolboxDecoder::Mode::Software);
  DecodedSampleBufferRenderer renderer;
  ASSERT_NO_FATAL_FAILURE(SoftwareRenderer(&rig, &renderer, vt));
  const Timeline* tl = rig.entry->timeline();
  Timeline::Located gop;
  ASSERT_TRUE(tl->Locate(FramePts(120), Timeline::Pick::KeyframeAtOrBefore, &gop));
  ASSERT_EQ(gop.keyPtsUs, FramePts(120));
  for (const int later : {106, 118, 90}) {
    ASSERT_EQ(rig.Seek(FramePts(later) + 1000, SeekMode::Accurate), FramePts(later));
    for (int64_t d = gop.keyDecodeIndex; d < gop.keyDecodeIndex + 6; ++d) {
      EncodedPacket pkt;
      ASSERT_TRUE(rig.entry->packets()->ReadPacket(d, &pkt).ok);
      ASSERT_TRUE(vt->Submit(pkt).ok);
    }
    const int64_t shown = rig.Seek(101000, SeekMode::Accurate);
    EXPECT_EQ(shown, FramePts(3)) << "seek back from frame " << later;
    for (const int64_t pts : rig.handed) {
      EXPECT_LT(pts, FramePts(30)) << "seek back from frame " << later << " handed frame "
                                   << (pts * 30 + 500000) / 1000000 << " of the old position";
    }
  }
  renderer.Close();
}

namespace {

/** A decoder that loses the frames asked for: the frame an exact seek lands on never comes out. */
class DroppingDecoder : public DecoderBackend {
 public:
  explicit DroppingDecoder(std::shared_ptr<DecoderBackend> inner) : inner_(std::move(inner)) {}
  void Drop(std::vector<int64_t> ptsUs) { drop_ = std::move(ptsUs); }
  Status Configure(const VideoTrackInfo& t) override { return inner_->Configure(t); }
  Status Submit(const EncodedPacket& p) override { return inner_->Submit(p); }
  Status Flush() override { return inner_->Flush(); }
  Status SignalEnd() override { return inner_->SignalEnd(); }
  bool Receive(DecodedRawFrame* out) override { return Filter(out, 0, false); }
  bool ReceiveWait(DecodedRawFrame* out, int64_t timeoutUs) override {
    return Filter(out, timeoutUs, true);
  }
  void Close() override { inner_->Close(); }
  int submitCount() const override { return inner_->submitCount(); }
  int flushCount() const override { return inner_->flushCount(); }
  ColorRange OutputRange(const VideoTrackInfo& t) const override { return inner_->OutputRange(t); }

 private:
  bool Filter(DecodedRawFrame* out, int64_t timeoutUs, bool wait) {
    for (;;) {
      if (!(wait ? inner_->ReceiveWait(out, timeoutUs) : inner_->Receive(out))) return false;
      bool dropped = false;
      for (const int64_t d : drop_) dropped = dropped || std::llabs(out->ptsUs - d) <= 1;
      if (!dropped) return true;
      *out = DecodedRawFrame();
    }
  }
  std::shared_ptr<DecoderBackend> inner_;
  std::vector<int64_t> drop_;
};

}  // namespace

// The decoder loses the frame an exact seek lands on (a corrupt or skipped frame, a
// hardware decoder that drops one after a flush): the seek still settles, on the
// nearest frame the layer is given, and nothing before the target is shown.
TEST(IosPreviewBFrameSeek, ASeekSettlesWhenTheDecoderDropsTheTargetFrame) {
  struct Case {
    const char* name;
    bool videoToolbox;
  };
  for (const Case c : {Case{"FFmpeg", false}, Case{"VideoToolbox software", true}}) {
    Rig rig;
    ASSERT_TRUE(rig.Open());
    std::shared_ptr<DecoderBackend> real =
        c.videoToolbox
            ? std::shared_ptr<DecoderBackend>(std::make_shared<VideoToolboxDecoder>(
                  VideoToolboxDecoder::Mode::Software))
            : std::shared_ptr<DecoderBackend>(std::make_shared<FfmpegVideoDecoder>());
    auto dropping = std::make_shared<DroppingDecoder>(real);
    DecodedSampleBufferRenderer renderer;
    ASSERT_NO_FATAL_FAILURE(SoftwareRenderer(&rig, &renderer, dropping));
    struct Seek {
      int frame;
      std::vector<int> dropped;
      int expected;
    };
    // 37 and 61 are B-frames; the last case loses three frames in a row.
    for (const Seek& s :
         {Seek{37, {37}, 38}, Seek{61, {61}, 62}, Seek{100, {100, 101, 102}, 103}}) {
      std::vector<int64_t> d;
      for (const int f : s.dropped) d.push_back(FramePts(f));
      dropping->Drop(d);
      const auto t0 = std::chrono::steady_clock::now();
      const int64_t shown = rig.Seek(FramePts(s.frame) + 1000, SeekMode::Accurate);
      const double ms =
          std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
      EXPECT_NEAR(static_cast<double>(shown), static_cast<double>(FramePts(s.expected)), 1.0)
          << c.name << " seek to frame " << s.frame << " (dropped) took " << ms << " ms";
      EXPECT_LT(ms, 700.0) << c.name << " seek to frame " << s.frame;
      for (const int64_t pts : rig.handed) {
        EXPECT_GE(pts, FramePts(s.frame)) << c.name << " handed a frame before the target";
      }
    }
    dropping->Drop({});
    EXPECT_NEAR(static_cast<double>(rig.Seek(FramePts(37) + 1000, SeekMode::Accurate)),
                static_cast<double>(FramePts(37)), 1.0)
        << c.name << " a seek after the drops lands on its frame again";
    renderer.Close();
  }
}
