// Looping with an output that can play on through the end of the clip: the sound
// is written again behind its end without a flush (no output start-up latency at
// the loop point), the restart runs, and the position wraps. An output without
// the capability keeps the flush-and-restart loop.
#include "VideoRegistry.h"
#include "preview/PreviewPlayer.h"
#include "preview/Renderers.h"
#include "preview_sim.h"

#include <memory>

#include <gtest/gtest.h>

using namespace sherpa_onnx::video;
using namespace sherpa_onnx::video::preview;
using preview_sim::SimOut;
using preview_sim::SimTime;

namespace {

class ContinuousOut : public SimOut {
 public:
  ContinuousOut(SimTime* t, bool continuous) : SimOut(t), continuous_(continuous) {}
  void Flush(uint64_t gen) override {
    ++flushes;
    SimOut::Flush(gen);
  }
  void EndOfStream() override { ++endOfStreams; }
  bool SupportsContinuousLoop() override { return continuous_; }
  int flushes = 0;
  int endOfStreams = 0;

 private:
  bool continuous_;
};

struct LoopRun {
  int flushes = 0;
  int endOfStreams = 0;
  int wraps = 0;
  PreviewState state = PreviewState::Idle;
};

LoopRun Loop(bool continuous) {
  LoopRun out;
  auto opened = VideoRegistry::Instance().CreateOfflineFromFile(
      "test/fixtures/videobuffer/av_h264_aac.mp4");
  EXPECT_TRUE(opened.ok()) << opened.status.errorMessage;
  if (!opened.ok()) return out;
  auto entry = opened.value;
  SimTime t;
  PreviewPlayerOptions opts;
  opts.audioDecision = AudioDecision::Track;
  opts.controller.loop = true;
  auto player = std::make_shared<PreviewPlayer>(continuous ? "vprev_loop_c" : "vprev_loop_p",
                                                entry, opts);
  player->StopPump();
  player->SetTimeSource(t.Source());
  auto sound = std::make_unique<ContinuousOut>(&t, continuous);
  ContinuousOut* raw = sound.get();
  player->TakeAudioRenderer(std::move(sound));
  EXPECT_TRUE(player->Post({PreviewInputKind::Prepare}, 0).status.ok);
  EXPECT_TRUE(player->Post({PreviewInputKind::Prepared}, 0).status.ok);
  EXPECT_TRUE(player->Post({PreviewInputKind::Play}, 0).status.ok);
  int64_t last = 0;
  const int64_t durUs = player->state().seekableEndUs;
  // Three clip lengths.
  for (int64_t us = 0; us < 3 * durUs + 1'000'000; us += 5000) {
    t.AdvanceUs(5000);
    player->PumpOnce();
    const int64_t pos = player->state().positionUs;
    if (pos + durUs / 2 < last) ++out.wraps;
    last = pos;
  }
  out.flushes = raw->flushes;
  out.endOfStreams = raw->endOfStreams;
  out.state = player->state().state;
  player->Post({PreviewInputKind::Release}, 0);
  VideoRegistry::Instance().Release(entry->id());
  return out;
}

}  // namespace

TEST(PreviewLoopSound, AContinuousOutputIsNotStoppedOrFlushedAtTheLoopPoint) {
  const LoopRun r = Loop(true);
  EXPECT_GE(r.wraps, 2);
  EXPECT_EQ(r.state, PreviewState::Playing);
  EXPECT_LE(r.flushes, 1) << "the sound was flushed at a loop point";
  EXPECT_EQ(r.endOfStreams, 0) << "the output was ended at a loop point";
}

TEST(PreviewLoopSound, AnOutputWithoutTheCapabilityFlushesAtEachLoop) {
  const LoopRun r = Loop(false);
  EXPECT_GE(r.wraps, 2);
  EXPECT_EQ(r.state, PreviewState::Playing);
  EXPECT_GE(r.flushes, 2);
}
