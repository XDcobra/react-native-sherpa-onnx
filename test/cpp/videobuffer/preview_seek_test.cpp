#include "OfflineVideoEntry.h"
#include "VideoRegistry.h"
#include "preview/VideoFeeder.h"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

using namespace sherpa_onnx::video;
using namespace sherpa_onnx::video::preview;

// Frame N of these fixtures is at N / 30 s. An exact preview seek shows the
// frame nearest to the target (the rule of an exported frame): it decodes from
// the keyframe at or before that frame and hides every decoded frame before it,
// whatever order the packets come in.

namespace {

class RecordingRenderer : public IVideoRenderer {
 public:
  struct Fed {
    int64_t ptsUs;
    bool key;
    bool display;
  };
  Status Configure(const VideoTrackInfo&) override { return Status::Ok(); }
  Status Submit(const EncodedPacket& pkt, bool display, uint64_t) override {
    fed.push_back({pkt.ptsUs, (pkt.flags & kSampleKey) != 0, display});
    return Status::Ok();
  }
  bool ReadyForMore() const override { return true; }
  void Flush(uint64_t) override {}
  void SignalEos(uint64_t) override { eos = true; }
  VideoRenderStats stats() const override { return {}; }
  void Close() override {}

  std::vector<Fed> fed;
  bool eos = false;
};

std::string Fixture(const char* name) {
  return std::string("test/fixtures/videobuffer/") + name;
}

struct Case {
  const char* file;
  int64_t targetUs;
  int frame;  // the frame an exact seek must show
};

}  // namespace

class PreviewSeekTest : public ::testing::TestWithParam<Case> {};

TEST_P(PreviewSeekTest, ExactSeekShowsTheNearestFrameDecodedFromAKeyframeBefore) {
  const Case c = GetParam();
  auto opened = VideoRegistry::Instance().CreateOfflineFromFile(Fixture(c.file));
  ASSERT_TRUE(opened.ok()) << opened.status.errorMessage;
  RecordingRenderer renderer;
  VideoFeeder feeder(opened.value, &renderer);
  feeder.Start(c.targetUs, SeekMode::Accurate, 1);
  for (int i = 0; i < 1000 && !renderer.eos; ++i) feeder.Pump();
  ASSERT_FALSE(renderer.fed.empty());

  // Decoding starts at a keyframe that is not after the target frame.
  EXPECT_TRUE(renderer.fed.front().key);
  EXPECT_LE(renderer.fed.front().ptsUs, c.targetUs);

  const int64_t framePts = c.frame * 1000000LL / 30;
  EXPECT_NEAR(static_cast<double>(feeder.targetUs()), static_cast<double>(framePts), 1500.0);
  // Shown: exactly the packets at or after the target frame, by time.
  for (const auto& f : renderer.fed) {
    EXPECT_EQ(f.display, f.ptsUs >= feeder.targetUs()) << "pts " << f.ptsUs;
  }
  VideoRegistry::Instance().Release(opened.value->id());
}

TEST_P(PreviewSeekTest, KeyframeSeekShowsEveryPacketFromTheClosestKeyframe) {
  const Case c = GetParam();
  auto opened = VideoRegistry::Instance().CreateOfflineFromFile(Fixture(c.file));
  ASSERT_TRUE(opened.ok()) << opened.status.errorMessage;
  RecordingRenderer renderer;
  VideoFeeder feeder(opened.value, &renderer);
  feeder.Start(c.targetUs, SeekMode::ClosestKeyframe, 1);
  for (int i = 0; i < 1000 && !renderer.eos; ++i) feeder.Pump();
  ASSERT_FALSE(renderer.fed.empty());
  EXPECT_TRUE(renderer.fed.front().key);
  for (const auto& f : renderer.fed) EXPECT_TRUE(f.display);
  VideoRegistry::Instance().Release(opened.value->id());
}

INSTANTIATE_TEST_SUITE_P(
    Targets, PreviewSeekTest,
    ::testing::Values(Case{"mkv_h264_bf_3s.mkv", 100000, 3},
                      Case{"mkv_h264_bf_3s.mkv", 1033000, 31},
                      Case{"mkv_h264_bf_3s.mkv", 1233000, 37},
                      Case{"mkv_h264_bf_3s.mkv", 1567000, 47},
                      Case{"mkv_h264_bf_3s.mkv", 2500000, 75},
                      Case{"av_clicks_aac.mp4", 1033000, 31},
                      Case{"av_clicks_aac.mp4", 1233000, 37},
                      Case{"av_clicks_aac.mp4", 1567000, 47}));
