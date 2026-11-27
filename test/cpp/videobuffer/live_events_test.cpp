// The live video buffer's JS events carry the fields the docs list
// (docs/videobuffer-streaming.md, "JS Events").

#include "VideoRegistry.h"
#include "decode/FakeDecoder.h"
#include "live/LiveVideoEntry.h"

#include <cstdlib>
#include <mutex>
#include <string>
#include <vector>

#include <gtest/gtest.h>

using namespace sherpa_onnx::video;

namespace {

constexpr int64_t kFrameUs = 33333;

struct Captured {
  std::string type;
  std::string id;
  std::string json;
};

// Installs a registry event sink for the test and removes it afterwards.
class SinkGuard {
 public:
  SinkGuard() {
    VideoRegistry::Instance().SetEventSink(
        [this](const std::string& type, const std::string& id,
               const std::string& json) {
          std::lock_guard<std::mutex> lock(mu_);
          events_.push_back({type, id, json});
        });
  }
  ~SinkGuard() { VideoRegistry::Instance().SetEventSink(nullptr); }

  std::vector<Captured> Of(const std::string& id, const std::string& type) {
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<Captured> out;
    for (const auto& e : events_) {
      if (e.id == id && e.type == type) out.push_back(e);
    }
    return out;
  }
  std::vector<std::string> TypesOf(const std::string& id) {
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<std::string> out;
    for (const auto& e : events_) {
      if (e.id == id) out.push_back(e.type);
    }
    return out;
  }

 private:
  std::mutex mu_;
  std::vector<Captured> events_;
};

// The integer value of `"name":<n>` in a flat JSON object; -999 when missing.
int64_t Field(const std::string& json, const std::string& name) {
  const std::string key = "\"" + name + "\":";
  const size_t at = json.find(key);
  if (at == std::string::npos) return -999;
  return std::strtoll(json.c_str() + at + key.size(), nullptr, 10);
}

std::shared_ptr<LiveVideoEntry> RingOnlyLive(int64_t ringSeconds = 10) {
  LiveVideoOptions opts;
  opts.ringUs = ringSeconds * 1000000;
  opts.spool.mode = SpoolRetentionMode::None;
  auto e = LiveVideoEntry::Create(opts, "/tmp");
  VideoTrackInfo t;
  t.codedWidth = 64;
  t.codedHeight = 48;
  EXPECT_TRUE(e->SetCodecConfig(VideoCodec::H264, {}, t).ok);
  return e;
}

// `seconds` of 30 fps frames, a keyframe every 30.
std::vector<EncodedPacket> Clip30(int seconds, int64_t firstIndex = 0) {
  std::vector<EncodedPacket> out;
  for (int i = 0; i < seconds * 30; ++i) {
    const int64_t pts = (firstIndex + i) * kFrameUs;
    out.push_back(FakeDecoderBackend::MakePacket(
        firstIndex + i, pts, pts, i % 30 == 0 ? kSampleKey : 0u));
  }
  return out;
}

}  // namespace

TEST(LiveVideoEvents, PacketsAppendedCarriesTheLiveEdgeAndTheCounts) {
  SinkGuard sink;
  auto e = RingOnlyLive();
  for (const auto& p : Clip30(2)) ASSERT_TRUE(e->AppendPacket(p).ok);
  const auto appended = sink.Of(e->id(), "packetsAppended");
  ASSERT_EQ(appended.size(), 60u);
  EXPECT_EQ(Field(appended.front().json, "frameCount"), 1);
  EXPECT_EQ(Field(appended.front().json, "totalFramesWritten"), 1);
  // The live edge is where the newest frame ends.
  EXPECT_EQ(Field(appended.front().json, "liveEdgeUs"), kFrameUs);
  const auto info = e->Info();
  EXPECT_EQ(Field(appended.back().json, "frameCount"), 60);
  EXPECT_EQ(Field(appended.back().json, "totalFramesWritten"), 60);
  EXPECT_EQ(Field(appended.back().json, "liveEdgeUs"), info.liveEdgeUs);
  EXPECT_GT(info.liveEdgeUs, 0);
}

TEST(LiveVideoEvents, PacketsBeforeTheFirstKeyframeAreNotAppended) {
  SinkGuard sink;
  auto e = RingOnlyLive();
  // A stream joined mid-GOP: the ring drops the three frames before the key.
  for (int i = 0; i < 3; ++i) {
    auto p = FakeDecoderBackend::MakePacket(i, i * kFrameUs, i * kFrameUs, 0);
    ASSERT_TRUE(e->AppendPacket(p).ok);
  }
  EXPECT_TRUE(sink.Of(e->id(), "packetsAppended").empty());
  for (const auto& p : Clip30(1, 3)) ASSERT_TRUE(e->AppendPacket(p).ok);
  const auto appended = sink.Of(e->id(), "packetsAppended");
  ASSERT_EQ(appended.size(), 30u);
  EXPECT_EQ(Field(appended.front().json, "frameCount"), 1);
  // Counted in the total, as `getVideoBufferInfo` counts them.
  EXPECT_EQ(Field(appended.front().json, "totalFramesWritten"), 4);
}

TEST(LiveVideoEvents, AGopIsCommittedWhenTheNextKeyframeClosesItAndAtFinish) {
  SinkGuard sink;
  auto e = RingOnlyLive();
  for (const auto& p : Clip30(3)) ASSERT_TRUE(e->AppendPacket(p).ok);
  auto gops = sink.Of(e->id(), "gopCommitted");
  // Keyframes at 0, 30, 60: the ones at 30 and 60 close a GOP each.
  ASSERT_EQ(gops.size(), 2u);
  EXPECT_EQ(Field(gops[0].json, "frameCount"), 31);
  EXPECT_EQ(Field(gops[0].json, "liveEdgeUs"), 31 * kFrameUs);
  EXPECT_EQ(Field(gops[1].json, "frameCount"), 61);
  ASSERT_TRUE(e->Finish().ok);
  gops = sink.Of(e->id(), "gopCommitted");
  ASSERT_EQ(gops.size(), 3u) << "finalize commits the last GOP";
  EXPECT_EQ(Field(gops[2].json, "frameCount"), 90);
  EXPECT_EQ(Field(gops[2].json, "liveEdgeUs"), e->Info().liveEdgeUs);
}

TEST(LiveVideoEvents, FinishedCarriesTheFrameCountAfterTheLastGop) {
  SinkGuard sink;
  auto e = RingOnlyLive();
  for (const auto& p : Clip30(2)) ASSERT_TRUE(e->AppendPacket(p).ok);
  ASSERT_TRUE(e->Finish().ok);
  const auto finished = sink.Of(e->id(), "finished");
  ASSERT_EQ(finished.size(), 1u);
  EXPECT_EQ(Field(finished[0].json, "frameCount"), 60);
  const auto types = sink.TypesOf(e->id());
  ASSERT_GE(types.size(), 2u);
  EXPECT_EQ(types[types.size() - 2], "gopCommitted");
  EXPECT_EQ(types.back(), "finished");
}

TEST(LiveVideoEvents, AnEmptyBufferCommitsNoGopAtFinish) {
  SinkGuard sink;
  auto e = RingOnlyLive();
  ASSERT_TRUE(e->Finish().ok);
  EXPECT_TRUE(sink.Of(e->id(), "gopCommitted").empty());
  const auto finished = sink.Of(e->id(), "finished");
  ASSERT_EQ(finished.size(), 1u);
  EXPECT_EQ(Field(finished[0].json, "frameCount"), 0);
}
