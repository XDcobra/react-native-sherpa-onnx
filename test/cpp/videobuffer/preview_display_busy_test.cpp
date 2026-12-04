// VIDEO_PREVIEW_DECODER_BUSY: a view attaching while every display decoder
// its decode policy allows is taken (each step's slot in the codec arbiter is
// full) gets no decoder, waits, and takes one by itself when a slot frees;
// play() rejects with the code meanwhile. A preview without a view plays its
// sound without a display slot. One free step (software) is used.
#include "VideoRegistry.h"
#include "codec/CodecArbiter.h"
#include "codec/CodecCaps.h"
#include "codec/CodecCatalog.h"
#include "preview/PreviewPlayer.h"
#include "preview/Renderers.h"
#include "preview_sim.h"

#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

using namespace sherpa_onnx::video;
using namespace sherpa_onnx::video::preview;
namespace codec = sherpa_onnx::codec;
using preview_sim::SimOut;
using preview_sim::SimTime;

namespace {

/** A view's renderer: it shows the first displayable packet of each run. */
class ShowingVideo : public IVideoRenderer {
 public:
  Status Configure(const VideoTrackInfo&) override { return Status::Ok(); }
  Status Submit(const EncodedPacket& pkt, bool display, uint64_t gen) override {
    if (display && gen != shownGen_) {
      shownGen_ = gen;
      if (onFirstFrameShown) onFirstFrameShown(gen, pkt.ptsUs);
    }
    return Status::Ok();
  }
  bool ReadyForMore() const override { return true; }
  void Flush(uint64_t) override {}
  void SignalEos(uint64_t gen) override {
    if (onEos) onEos(gen);
  }
  VideoRenderStats stats() const override { return {}; }
  void Close() override {}

 private:
  uint64_t shownGen_ = 0;
};

/** The platform side of an attach: which decoders it was asked to open. */
struct Platform {
  std::vector<std::string> opened;
  VideoRendererFactory Make() {
    return [this](const codec::Provider* provider, const VideoTrackInfo&,
                  Status* st) -> std::unique_ptr<IVideoRenderer> {
      opened.push_back(provider ? provider->name : "default");
      *st = Status::Ok();
      return std::make_unique<ShowingVideo>();
    };
  }
};

codec::Provider Decoder(const char* name, codec::Tier tier, codec::Origin origin) {
  codec::Provider p;
  p.media = codec::Media::Video;
  p.dir = codec::Direction::Decode;
  p.codec = "h264";
  p.tier = tier;
  p.origin = origin;
  p.name = name;
  p.caps.maxW = 4096;
  p.caps.maxH = 4096;
  return p;
}

class PreviewDisplayBusy : public ::testing::Test {
 protected:
  void SetUp() override {
    codec::CodecArbiter::Instance().ResetForTest();
    codec::CodecCaps::Instance().ClearOverrides();
    // One slot each, whatever the RAM class of the host.
    ASSERT_TRUE(codec::CodecCaps::Instance()
                    .SetOverride(codec::ResourceClass::HwVideoDecodeDisplay, 1)
                    .ok);
    ASSERT_TRUE(
        codec::CodecCaps::Instance().SetOverride(codec::ResourceClass::SwVideoDecode, 1).ok);
    auto& cat = codec::CodecCatalog::Instance();
    cat.Clear();
    cat.Register(Decoder("test.hw.h264", codec::Tier::Hardware, codec::Origin::Platform));
    cat.Register(Decoder("test.sw.h264", codec::Tier::Software, codec::Origin::Bundled));
    auto opened = VideoRegistry::Instance().CreateOfflineFromFile(
        "test/fixtures/videobuffer/av_h264_aac.mp4");
    ASSERT_TRUE(opened.ok()) << opened.status.errorMessage;
    entry_ = opened.value;
  }
  void TearDown() override {
    if (player_) {
      player_->Post({PreviewInputKind::Release}, 0);
      player_.reset();
    }
    other_.clear();
    codec::CodecArbiter::Instance().ResetForTest();
    codec::CodecCaps::Instance().ClearOverrides();
    if (entry_) VideoRegistry::Instance().Release(entry_->id());
  }

  /** Another preview holds the slot of `cls`. */
  void TakeSlot(codec::ResourceClass cls) {
    auto lease = codec::CodecArbiter::Instance().TryAcquire(cls, "vprev_other");
    ASSERT_TRUE(lease.ok());
    other_.push_back(std::move(lease.value));
  }

  /** A preview with sound on fake time, paused at 0, without a pump thread. */
  void MakePlayer(const char* id) {
    PreviewPlayerOptions opts;
    opts.audioDecision = AudioDecision::Track;
    player_ = std::make_shared<PreviewPlayer>(id, entry_, opts);
    player_->StopPump();
    player_->SetTimeSource(t_.Source());
    player_->TakeAudioRenderer(std::make_unique<SimOut>(&t_));
    ASSERT_TRUE(player_->Post({PreviewInputKind::Prepare}, 0).status.ok);
    ASSERT_TRUE(player_->Post({PreviewInputKind::Prepared}, 0).status.ok);
  }

  void PumpMs(int ms) {
    for (int i = 0; i < ms / 5; ++i) {
      t_.AdvanceUs(5000);
      player_->PumpOnce();
    }
  }

  SimTime t_;
  std::shared_ptr<VideoEntry> entry_;
  std::shared_ptr<PreviewPlayer> player_;
  std::vector<codec::Lease> other_;
};

}  // namespace

TEST_F(PreviewDisplayBusy, AViewWithEveryDisplayDecoderTakenWaitsAndPlayRejects) {
  TakeSlot(codec::ResourceClass::HwVideoDecodeDisplay);
  TakeSlot(codec::ResourceClass::SwVideoDecode);
  MakePlayer("vprev_busy");
  Platform platform;
  const Status st = player_->AttachVideo(platform.Make());
  EXPECT_EQ(st.errorCode, kErrPreviewDecoderBusy) << st.errorMessage;
  EXPECT_NE(st.errorMessage.find("vprev_other"), std::string::npos) << st.errorMessage;
  EXPECT_TRUE(platform.opened.empty()) << "a decoder was opened without a slot";
  EXPECT_FALSE(player_->state().videoAttached);
  EXPECT_TRUE(player_->videoWaitsForDecoder());
  const auto play = player_->Post({PreviewInputKind::Play}, player_->state().positionUs);
  EXPECT_FALSE(play.status.ok);
  EXPECT_EQ(play.status.errorCode, kErrPreviewDecoderBusy);
  EXPECT_NE(player_->state().state, PreviewState::Playing);
  PumpMs(500);
  EXPECT_TRUE(platform.opened.empty());
  // The other preview lets its hardware slot go: the view takes it by itself.
  other_.erase(other_.begin());
  PumpMs(300);
  ASSERT_EQ(platform.opened.size(), 1u);
  EXPECT_EQ(platform.opened[0], "test.hw.h264");
  EXPECT_TRUE(player_->state().videoAttached);
  EXPECT_FALSE(player_->videoWaitsForDecoder());
  EXPECT_TRUE(player_->HoldsDisplayLease());
  EXPECT_EQ(codec::CodecArbiter::Instance().InUse(codec::ResourceClass::HwVideoDecodeDisplay), 1);
  EXPECT_TRUE(player_->Post({PreviewInputKind::Play}, player_->state().positionUs).status.ok);
}

TEST_F(PreviewDisplayBusy, PlayRetriesTheAttachBeforeItRejects) {
  TakeSlot(codec::ResourceClass::HwVideoDecodeDisplay);
  TakeSlot(codec::ResourceClass::SwVideoDecode);
  MakePlayer("vprev_busy_play");
  Platform platform;
  EXPECT_EQ(player_->AttachVideo(platform.Make()).errorCode, kErrPreviewDecoderBusy);
  other_.clear();
  // No pump since: play itself finds the free slot.
  EXPECT_TRUE(player_->Post({PreviewInputKind::Play}, player_->state().positionUs).status.ok);
  ASSERT_EQ(platform.opened.size(), 1u);
  EXPECT_TRUE(player_->state().videoAttached);
}

TEST_F(PreviewDisplayBusy, AFreeSoftwareStepIsUsedWhenTheHardwareSlotIsTaken) {
  TakeSlot(codec::ResourceClass::HwVideoDecodeDisplay);
  MakePlayer("vprev_busy_sw");
  Platform platform;
  EXPECT_TRUE(player_->AttachVideo(platform.Make()).ok);
  ASSERT_EQ(platform.opened.size(), 1u);
  EXPECT_EQ(platform.opened[0], "test.sw.h264");
  EXPECT_EQ(codec::CodecArbiter::Instance().InUse(codec::ResourceClass::SwVideoDecode), 1);
  EXPECT_TRUE(player_->state().videoAttached);
}

TEST_F(PreviewDisplayBusy, WithoutAViewPlayNeedsNoDisplaySlot) {
  TakeSlot(codec::ResourceClass::HwVideoDecodeDisplay);
  TakeSlot(codec::ResourceClass::SwVideoDecode);
  MakePlayer("vprev_busy_novideo");
  EXPECT_TRUE(player_->Post({PreviewInputKind::Play}, 0).status.ok);
  PumpMs(300);
  EXPECT_EQ(player_->state().state, PreviewState::Playing);
  EXPECT_GT(player_->state().positionUs, 200'000);
}

TEST_F(PreviewDisplayBusy, ReleasingTheHolderFreesItsSlotWhileItIsStillReferenced) {
  // The other preview is a real one, released through the registry while a
  // reference to it lives on (a bridge call, a view): its slot goes at the
  // release, and the waiting view takes it.
  TakeSlot(codec::ResourceClass::SwVideoDecode);
  PreviewPlayerOptions holderOpts;
  holderOpts.audioDecision = AudioDecision::Absent;
  auto holder = PreviewRegistry::Instance().Create(entry_, holderOpts);
  holder->StopPump();
  holder->SetTimeSource(t_.Source());
  ASSERT_TRUE(holder->Post({PreviewInputKind::Prepare}, 0).status.ok);
  ASSERT_TRUE(holder->Post({PreviewInputKind::Prepared}, 0).status.ok);
  Platform first;
  ASSERT_TRUE(holder->AttachVideo(first.Make()).ok);
  ASSERT_TRUE(holder->HoldsDisplayLease());
  MakePlayer("vprev_busy_wait");
  Platform platform;
  const Status st = player_->AttachVideo(platform.Make());
  EXPECT_EQ(st.errorCode, kErrPreviewDecoderBusy);
  EXPECT_NE(st.errorMessage.find(holder->id()), std::string::npos) << st.errorMessage;
  ASSERT_TRUE(PreviewRegistry::Instance().Release(holder->id()));
  EXPECT_FALSE(holder->HoldsDisplayLease());
  PumpMs(300);
  ASSERT_EQ(platform.opened.size(), 1u);
  EXPECT_EQ(platform.opened[0], "test.hw.h264");
  EXPECT_TRUE(player_->state().videoAttached);
  holder.reset();
}

TEST_F(PreviewDisplayBusy, ADetachEndsTheWait) {
  TakeSlot(codec::ResourceClass::HwVideoDecodeDisplay);
  TakeSlot(codec::ResourceClass::SwVideoDecode);
  MakePlayer("vprev_busy_detach");
  Platform platform;
  EXPECT_EQ(player_->AttachVideo(platform.Make()).errorCode, kErrPreviewDecoderBusy);
  player_->DetachVideoRenderer();
  EXPECT_FALSE(player_->videoWaitsForDecoder());
  other_.clear();
  PumpMs(300);
  EXPECT_TRUE(platform.opened.empty());
  EXPECT_TRUE(player_->Post({PreviewInputKind::Play}, 0).status.ok);
}

namespace {

/** A compositor whose decoder finds the pool full when it opens (on its own thread). */
class BusyCompositor : public IVideoRenderer {
 public:
  Status Configure(const VideoTrackInfo&) override { return Status::Ok(); }
  Status Submit(const EncodedPacket&, bool, uint64_t) override {
    if (!failed_ && onFailed) {
      failed_ = true;
      onFailed(Status::Fail(kErrPreviewDecoderBusy, "pool-full"));
    }
    return Status::Ok();
  }
  bool ReadyForMore() const override { return true; }
  void Flush(uint64_t) override {}
  void SignalEos(uint64_t) override {}
  VideoRenderStats stats() const override { return {}; }
  void Close() override {}

 private:
  bool failed_ = false;
};

}  // namespace

TEST_F(PreviewDisplayBusy, ACompositorHandingABusyViewToThePlatformRendererLeavesItWaiting) {
  // `renderer: 'auto'`: the compositor attaches, its decoder finds every
  // display slot taken, and the view goes to the platform renderer, which waits
  // for a decoder. Until one frees the view has no renderer (videoAttached
  // false) and play() rejects with the code; then the platform renderer attaches.
  TakeSlot(codec::ResourceClass::HwVideoDecodeDisplay);
  TakeSlot(codec::ResourceClass::SwVideoDecode);
  MakePlayer("vprev_busy_compositor");
  Platform platform;
  const Status attached = player_->AttachCompositor(
      [](bool) -> std::unique_ptr<IVideoRenderer> { return std::make_unique<BusyCompositor>(); },
      [this, &platform]() { return player_->AttachVideo(platform.Make()); });
  ASSERT_TRUE(attached.ok) << attached.errorMessage;
  PumpMs(100);
  EXPECT_FALSE(player_->state().videoAttached) << "the busy view has no renderer";
  EXPECT_TRUE(player_->videoWaitsForDecoder());
  EXPECT_NE(player_->state().state, PreviewState::Error);
  EXPECT_NE(player_->state().state, PreviewState::Seeking) << "the attach seek settled";
  const auto play = player_->Post({PreviewInputKind::Play}, player_->state().positionUs);
  EXPECT_EQ(play.status.errorCode, kErrPreviewDecoderBusy);
  EXPECT_TRUE(platform.opened.empty());
  other_.erase(other_.begin());
  PumpMs(300);
  ASSERT_EQ(platform.opened.size(), 1u);
  EXPECT_TRUE(player_->state().videoAttached);
  EXPECT_TRUE(player_->Post({PreviewInputKind::Play}, player_->state().positionUs).status.ok);
}
