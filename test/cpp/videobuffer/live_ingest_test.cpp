// A file ingest into a live buffer runs off the bridge's queue now, so a
// finalize or a release can reach it while it runs: a finalize stops it (what
// is in stays), a release stops it with VIDEO_BUFFER_NOT_FOUND, and a second
// ingest into the same buffer is refused while one runs.
#include "VideoRegistry.h"
#include "live/LiveIngest.h"
#include "live/LiveVideoEntry.h"

#include <chrono>
#include <future>
#include <memory>
#include <string>
#include <thread>

#include <gtest/gtest.h>

using namespace sherpa_onnx::video;

namespace {

// 5 s of H.264 (B-frames), 30 fps.
const char* kClip = "test/fixtures/videobuffer/h264_720p_5s_b.mp4";

std::shared_ptr<LiveVideoEntry> NewLive() {
  LiveVideoOptions opts;
  opts.ringUs = 30000000;
  opts.spool.mode = SpoolRetentionMode::None;
  auto r = VideoRegistry::Instance().CreateLive(opts);
  EXPECT_TRUE(r.ok());
  return r.value;
}

LiveIngestOptions Realtime() {
  LiveIngestOptions o;
  o.pacing = IngestPacing::Realtime;
  o.includeAudio = false;
  return o;
}

int64_t MsSince(std::chrono::steady_clock::time_point t0) {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now() - t0)
      .count();
}

}  // namespace

TEST(LiveIngestStop, AFinalizeStopsARealtimeIngestWithoutAnError) {
  auto live = NewLive();
  const auto t0 = std::chrono::steady_clock::now();
  auto run = std::async(std::launch::async, [&] {
    return LiveIngest::Run(kClip, live.get(), Realtime());
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(400));
  ASSERT_TRUE(live->Finish().ok);
  const Status st = run.get();
  EXPECT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
  EXPECT_LT(MsSince(t0), 1500) << "stops at once, not after the 5 s clip";
  const int64_t frames = live->Info().frameCount;
  EXPECT_GT(frames, 0);
  EXPECT_LT(frames, 150) << "what came in before the finalize stays";
  VideoRegistry::Instance().Release(live->id());
}

TEST(LiveIngestStop, AReleaseStopsARealtimeIngest) {
  auto live = NewLive();
  const auto t0 = std::chrono::steady_clock::now();
  auto run = std::async(std::launch::async, [&] {
    return LiveIngest::Run(kClip, live.get(), Realtime());
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(400));
  ASSERT_TRUE(VideoRegistry::Instance().Release(live->id()));
  const Status st = run.get();
  EXPECT_FALSE(st.ok);
  EXPECT_EQ(st.errorCode, kErrBufferNotFound);
  EXPECT_LT(MsSince(t0), 1500);
}

TEST(LiveIngestStop, ASecondIngestIntoTheSameBufferIsRefusedWhileOneRuns) {
  auto live = NewLive();
  auto first = std::async(std::launch::async, [&] {
    return LiveIngest::Run(kClip, live.get(), Realtime());
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  LiveIngestOptions fast;
  fast.includeAudio = false;
  const Status second = LiveIngest::Run(kClip, live.get(), fast);
  EXPECT_FALSE(second.ok);
  EXPECT_EQ(second.errorCode, kErrInvalidState);
  ASSERT_TRUE(live->Finish().ok);
  EXPECT_TRUE(first.get().ok);
  // Into a finished buffer: refused as before.
  const Status late = LiveIngest::Run(kClip, live.get(), fast);
  EXPECT_FALSE(late.ok);
  EXPECT_EQ(late.errorCode, kErrInvalidState);
  VideoRegistry::Instance().Release(live->id());
}

TEST(LiveIngestStop, AnAsFastIngestStillDeliversTheWholeClip) {
  auto live = NewLive();
  LiveIngestOptions fast;
  fast.includeAudio = false;
  const Status st = LiveIngest::Run(kClip, live.get(), fast);
  ASSERT_TRUE(st.ok) << st.errorMessage;
  EXPECT_EQ(live->Info().frameCount, 150);
  EXPECT_EQ(live->state(), VideoBufferState::Recording);
  VideoRegistry::Instance().Release(live->id());
}
