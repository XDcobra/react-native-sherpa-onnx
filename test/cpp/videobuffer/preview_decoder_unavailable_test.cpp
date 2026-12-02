// A preview whose decode policy leaves no decoder that can show the clip ends in
// `error` (VIDEO_DECODER_UNAVAILABLE, or VIDEO_SW_DECODER_DISABLED) and play()
// rejects with the code, instead of playing on without a picture. `hardware`
// never falls back to a software decoder, on the platform renderer and on the
// compositor.
#include "VideoRegistry.h"
#include "codec/CodecArbiter.h"
#include "codec/CodecCaps.h"
#include "codec/CodecCatalog.h"
#include "preview/PlaybackController.h"
#include "preview/PreviewPlayer.h"
#include "preview/Renderers.h"
#include "preview_sim.h"

#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

using namespace sherpa_onnx::video;
using namespace sherpa_onnx::video::preview;
namespace codec = sherpa_onnx::codec;
using preview_sim::SimOut;
using preview_sim::SimTime;

namespace {

TEST(PreviewControllerUnavailable, EndsInErrorWithTheCodeAndStopsTheSound) {
  ControllerState s;
  s.state = PreviewState::Playing;
  s.videoAttached = true;
  s.audioPlayable = true;
  s.seekableEndUs = 5'000'000;
  PreviewInput in;
  in.kind = PreviewInputKind::RendererUnavailable;
  in.status = Status::Fail(kErrDecoderUnavailable, "no hardware decoder");
  auto r = PlaybackController::Handle(s, in, 1'000'000);
  ASSERT_TRUE(r.status.ok);
  EXPECT_EQ(r.state.state, PreviewState::Error);
  bool error = false;
  bool pause = false;
  bool clock = false;
  for (const auto& e : r.effects) {
    if (e.kind == PreviewEffectKind::EmitError) {
      error = true;
      EXPECT_EQ(e.code, kErrDecoderUnavailable);
      EXPECT_EQ(e.message, "no hardware decoder");
    }
    pause = pause || e.kind == PreviewEffectKind::AudioPause;
    clock = clock || (e.kind == PreviewEffectKind::ClockSetRate && e.rate == 0);
  }
  EXPECT_TRUE(error);
  EXPECT_TRUE(pause);
  EXPECT_TRUE(clock);
  // No retry, unlike RendererFailed, which restarts the preview once.
  in.kind = PreviewInputKind::RendererUnavailable;
  EXPECT_FALSE(PlaybackController::Handle(r.state, in, 1'000'000).status.ok);
}

struct Events {
  std::mutex mu;
  std::vector<std::pair<std::string, std::string>> all;
  int Count(const std::string& type) {
    std::lock_guard<std::mutex> l(mu);
    int n = 0;
    for (const auto& e : all) n += e.first == type ? 1 : 0;
    return n;
  }
  std::string Last(const std::string& type) {
    std::lock_guard<std::mutex> l(mu);
    std::string out;
    for (const auto& e : all) {
      if (e.first == type) out = e.second;
    }
    return out;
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

/** A compositor whose hardware decoder takes packets and shows no frame. */
class SilentCompositor : public IVideoRenderer {
 public:
  Status Configure(const VideoTrackInfo&) override { return Status::Ok(); }
  Status Submit(const EncodedPacket&, bool, uint64_t) override {
    if (!failed_ && onFailed) {
      failed_ = true;
      onFailed(Status::Fail(kErrCodecUnsupported, "decoder c2.test.hevc produced no frame"));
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

class PreviewDecoderUnavailable : public ::testing::Test {
 protected:
  void SetUp() override {
    codec::CodecArbiter::Instance().ResetForTest();
    codec::CodecCaps::Instance().ClearOverrides();
    auto& cat = codec::CodecCatalog::Instance();
    cat.Clear();
    // Only a software decoder is registered: `hardware` has no plan step.
    cat.Register(Decoder("test.sw.h264", codec::Tier::Software, codec::Origin::Bundled));
    auto opened = VideoRegistry::Instance().CreateOfflineFromFile(
        "test/fixtures/videobuffer/av_h264_aac.mp4");
    ASSERT_TRUE(opened.ok()) << opened.status.errorMessage;
    entry_ = opened.value;
    events_ = std::make_shared<Events>();
    PreviewRegistry::Instance().SetEventSink(
        [ev = events_](const std::string& type, const std::string&, const std::string& json) {
          std::lock_guard<std::mutex> l(ev->mu);
          ev->all.emplace_back(type, json);
        });
  }
  void TearDown() override {
    PreviewRegistry::Instance().SetEventSink(nullptr);
    if (player_) {
      player_->Post({PreviewInputKind::Release}, 0);
      player_.reset();
    }
    codec::CodecArbiter::Instance().ResetForTest();
    codec::CodecCaps::Instance().ClearOverrides();
    if (entry_) VideoRegistry::Instance().Release(entry_->id());
  }

  void MakePlayer(const char* id, codec::Policy policy) {
    PreviewPlayerOptions opts;
    opts.audioDecision = AudioDecision::Track;
    opts.decodePolicy = policy;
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

  /** The platform renderer: refuses with `code` when the plan has no step for it. */
  VideoRendererFactory PlatformFactory(const char* code) {
    return [this, code](const codec::Provider* provider, const VideoTrackInfo&,
                        Status* st) -> std::unique_ptr<IVideoRenderer> {
      opened_.push_back(provider ? provider->name : "default");
      if (provider == nullptr) {
        *st = Status::Fail(code, "no decoder name");
        return nullptr;
      }
      *st = Status::Ok();
      return std::make_unique<ShowingVideo>();
    };
  }

  SimTime t_;
  std::shared_ptr<VideoEntry> entry_;
  std::shared_ptr<PreviewPlayer> player_;
  std::shared_ptr<Events> events_;
  std::vector<std::string> opened_;
};

}  // namespace

TEST_F(PreviewDecoderUnavailable, HardwareWithoutAHardwareStepEndsInErrorAndPlayRejects) {
  MakePlayer("vprev_unavail_platform", codec::Policy::Hardware);
  const Status st = player_->AttachVideo(PlatformFactory(kErrDecoderUnavailable));
  EXPECT_EQ(st.errorCode, kErrDecoderUnavailable);
  EXPECT_EQ(player_->state().state, PreviewState::Error);
  EXPECT_EQ(events_->Count("error"), 1);
  EXPECT_NE(events_->Last("error").find("VIDEO_DECODER_UNAVAILABLE"), std::string::npos)
      << events_->Last("error");
  const auto play = player_->Post({PreviewInputKind::Play}, player_->state().positionUs);
  EXPECT_FALSE(play.status.ok);
  EXPECT_EQ(play.status.errorCode, kErrDecoderUnavailable);
  EXPECT_NE(player_->state().state, PreviewState::Playing);
}

TEST_F(PreviewDecoderUnavailable, ADisabledSoftwareDecoderEndsInErrorToo) {
  MakePlayer("vprev_unavail_swoff", codec::Policy::Hardware);
  const Status st = player_->AttachVideo(PlatformFactory(kErrSwDecoderDisabled));
  EXPECT_EQ(st.errorCode, kErrSwDecoderDisabled);
  EXPECT_EQ(player_->state().state, PreviewState::Error);
  EXPECT_NE(events_->Last("error").find("VIDEO_SW_DECODER_DISABLED"), std::string::npos)
      << events_->Last("error");
}

TEST_F(PreviewDecoderUnavailable, ADecoderThatOpensIsNotAnError) {
  MakePlayer("vprev_unavail_ok", codec::Policy::Software);
  EXPECT_TRUE(player_->AttachVideo(PlatformFactory(kErrDecoderUnavailable)).ok);
  EXPECT_EQ(events_->Count("error"), 0);
  EXPECT_TRUE(player_->Post({PreviewInputKind::Play}, 0).status.ok);
}

TEST_F(PreviewDecoderUnavailable, HardwareNeverSwitchesTheCompositorToSoftware) {
  MakePlayer("vprev_unavail_compositor", codec::Policy::Hardware);
  std::vector<bool> softwareOnly;
  const Status attached = player_->AttachCompositor(
      [&softwareOnly](bool software) -> std::unique_ptr<IVideoRenderer> {
        softwareOnly.push_back(software);
        return std::make_unique<SilentCompositor>();
      },
      []() { return Status::Ok(); });
  ASSERT_TRUE(attached.ok) << attached.errorMessage;
  PumpMs(200);
  EXPECT_EQ(softwareOnly, std::vector<bool>({false})) << "a software decoder was opened";
  EXPECT_EQ(player_->state().state, PreviewState::Error);
  const std::string err = events_->Last("error");
  EXPECT_NE(err.find("VIDEO_DECODER_UNAVAILABLE"), std::string::npos) << err;
  EXPECT_NE(err.find("produced no frame"), std::string::npos) << err;
  EXPECT_EQ(player_->Post({PreviewInputKind::Play}, 0).status.errorCode, kErrDecoderUnavailable);
}

TEST_F(PreviewDecoderUnavailable, PreferHardwareStillSwitchesTheCompositorToSoftware) {
  MakePlayer("vprev_unavail_prefer", codec::Policy::PreferHardware);
  std::vector<bool> softwareOnly;
  const Status attached = player_->AttachCompositor(
      [&softwareOnly](bool software) -> std::unique_ptr<IVideoRenderer> {
        softwareOnly.push_back(software);
        if (software) return std::make_unique<ShowingVideo>();
        return std::make_unique<SilentCompositor>();
      },
      []() { return Status::Ok(); });
  ASSERT_TRUE(attached.ok) << attached.errorMessage;
  PumpMs(200);
  EXPECT_EQ(softwareOnly, std::vector<bool>({false, true}));
  EXPECT_NE(player_->state().state, PreviewState::Error);
  EXPECT_EQ(events_->Count("error"), 0);
}
