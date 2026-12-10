// G6: the preview on the GPU compositor (`CompositorRenderer`), over a
// recording GPU device and the real FFmpeg decoder with the plane upload, fed
// by the preview's own `VideoFeeder` from a real clip. Covers the platform
// renderers' rules the compositor keeps: the first frame after a seek shows at
// once under a frozen clock, late frames are dropped, early ones wait, the
// exact-seek preroll is never shown, EOS only after the last frame, the
// silence watchdog, a flush never shows a frame handed out before it, and the
// hand-over (the view is given back before `Close` returns). Plus the vsync
// grid and the `Auto` renderer rule.

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <deque>
#include <fstream>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "ImageRegistry.h"
#include "OfflineVideoEntry.h"
#include "VideoRegistry.h"
#include "compose/ColorStage.h"
#include "compose/DecoderBudget.h"
#include "compose/GpuExportPlatform.h"
#include "decode/FfmpegVideoDecoder.h"
#include "fake_gpu_device.h"
#include "mix/AudioMixer.h"
#include "mix/MixBridge.h"
#include "preview/CompositorRenderer.h"
#include "preview/LateFrameCounter.h"
#include "preview/LayerSources.h"
#include "preview/PreviewPlayer.h"
#include "preview/RendererChoice.h"
#include "preview/VideoFeeder.h"
#include "codec/CodecArbiter.h"
#include "codec/CodecCaps.h"
#include "codec/CodecCatalog.h"
#include "codec/CodecRuntime.h"
#include "preview/VsyncGrid.h"

#if defined(__APPLE__)
#include <cmath>

#include "encode/GpuExportVideo.h"
#endif

using namespace sherpa_onnx::video;
using namespace sherpa_onnx::video::preview;
namespace compose = sherpa_onnx::video::compose;

namespace {

std::string Fixture(const char* name) { return std::string("test/fixtures/videobuffer/") + name; }

int64_t SteadyNowNs() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

/** A decoder that takes every packet and never emits a frame. */
class SilentDecoder : public DecoderBackend {
 public:
  Status Configure(const VideoTrackInfo&) override { return Status::Ok(); }
  Status Submit(const EncodedPacket&) override {
    ++n_;
    return Status::Ok();
  }
  Status Flush() override { return Status::Ok(); }
  bool Receive(DecodedRawFrame*) override { return false; }
  void Close() override {}
  int submitCount() const override { return n_; }
  int flushCount() const override { return 0; }

 private:
  int n_ = 0;
};

/** What the fake view saw. Read only after the renderer closed (or under `mu`). */
struct ViewLog {
  std::mutex mu;
  std::vector<int64_t> presentAt;
  int frames = 0;
  std::atomic<int> closes{0};
  // Never a clip's size: the canvas is scaled into the view.
  int width = 301;
  int height = 173;
  /** Frames the view refuses (an inactive app) once it showed `refuseAfter`, and the fence of each present. */
  std::atomic<int> refuse{0};
  int refuseAfter = 0;
  std::vector<compose::FenceValue> fences;
  /** Each present takes this long (a busy render thread). */
  std::atomic<int> presentDelayMs{0};
  /** Read each presented view back (`viewFormat`, `width` x `height`) into `lastView`. */
  bool readView = false;
  compose::TextureFormat viewFormat = compose::TextureFormat::Rgba8;
  std::vector<uint8_t> lastView;
  /** The view shows each frame at its present time (iOS), and when each was submitted. */
  bool presentsAtTime = false;
  std::vector<int64_t> submittedNs;
  /**
   * Gate (off by default): while `gated`, each present blocks at its start
   * (`waiting` counts those) until a test lets one pass with `permits`.
   */
  std::atomic<bool> gated{false};
  std::atomic<int> waiting{0};
  std::atomic<int> permits{0};
};

class FakePresenter : public PreviewPresenter {
 public:
  FakePresenter(compose::GpuDevice* d, std::shared_ptr<ViewLog> log) : d_(d), log_(std::move(log)) {}
  ~FakePresenter() override { Close(); }
  Result<compose::TargetTexture> BeginFrame(int, int) override {
    Result<compose::TargetTexture> r;
    int shownSoFar = 0;
    {
      std::lock_guard<std::mutex> l(log_->mu);
      shownSoFar = log_->frames;
    }
    if (log_->refuse.load() > 0 && shownSoFar >= log_->refuseAfter) {
      --log_->refuse;
      r.status = Status::Fail(kErrTryAgain, "inactive");
      return r;
    }
    if (tex_ == 0) {
      compose::TextureDesc td;
      td.width = log_->width;
      td.height = log_->height;
      td.format = log_->viewFormat;
      td.renderable = true;
      auto t = d_->CreateTexture(td);
      if (!t.ok()) {
        r.status = t.status;
        return r;
      }
      tex_ = t.value;
      auto rt = d_->CreateRenderTarget(tex_);
      if (!rt.ok()) {
        r.status = rt.status;
        return r;
      }
      target_ = rt.value;
    }
    compose::TargetTexture tt;
    tt.texture = tex_;
    tt.target = target_;
    tt.width = log_->width;
    tt.height = log_->height;
    tt.format = log_->viewFormat;
    r.value = tt;
    return r;
  }
  Status SubmitAndPresent(int64_t at, compose::FenceValue* fence) override {
    if (log_->gated.load()) {
      ++log_->waiting;
      // Bounded: a test that stops letting presents pass must not hang the close.
      for (int i = 0; i < 2000 && log_->gated.load(); ++i) {
        int p = log_->permits.load();
        if (p > 0 && log_->permits.compare_exchange_weak(p, p - 1)) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
      --log_->waiting;
    }
    if (log_->presentDelayMs.load() > 0) {
      std::this_thread::sleep_for(std::chrono::milliseconds(log_->presentDelayMs.load()));
    }
    uint32_t readback = 0;
    if (log_->readView) {
      auto rb = d_->RequestReadback(target_, compose::RectI{0, 0, log_->width, log_->height});
      if (!rb.ok()) return rb.status;
      readback = rb.value;
    }
    auto f = d_->Submit();
    if (!f.ok()) return f.status;
    *fence = f.value;
    std::vector<uint8_t> view;
    if (readback != 0) {
      Status st = d_->Wait(f.value, 2'000'000);
      if (!st.ok) return st;
      view.resize(static_cast<size_t>(log_->width) * log_->height * 4);
      st = d_->ReadPixels(readback, view.data(), static_cast<size_t>(log_->width) * 4);
      if (!st.ok) return st;
    }
    std::lock_guard<std::mutex> l(log_->mu);
    if (readback != 0) log_->lastView = std::move(view);
    log_->submittedNs.push_back(SteadyNowNs());
    log_->presentAt.push_back(at);
    log_->fences.push_back(f.value);
    ++log_->frames;
    return Status::Ok();
  }
  bool PresentsAtTime() const override { return log_->presentsAtTime; }
  void Close() override {
    if (closed_) return;
    closed_ = true;
    if (target_ != 0) d_->ReleaseRenderTarget(target_);
    if (tex_ != 0) d_->ReleaseTexture(tex_);
    ++log_->closes;
  }

 private:
  compose::GpuDevice* d_;
  std::shared_ptr<ViewLog> log_;
  uint32_t tex_ = 0;
  uint32_t target_ = 0;
  bool closed_ = false;
};

/** The export platform's decoder side on a recording device: FFmpeg + plane upload. */
/** Packets fed and frames taken out of a decoder (frames still inside = fed - taken). */
struct DecodeCounts {
  std::atomic<int> fed{0};
  std::atomic<int> taken{0};
  std::atomic<int> maxInside{0};
};

class CountingDecoder : public DecoderBackend {
 public:
  CountingDecoder(std::shared_ptr<DecoderBackend> inner, std::shared_ptr<DecodeCounts> c)
      : inner_(std::move(inner)), c_(std::move(c)) {}
  Status Configure(const VideoTrackInfo& t) override { return inner_->Configure(t); }
  Status Submit(const EncodedPacket& p) override {
    Status st = inner_->Submit(p);
    if (st.ok) {
      const int inside = ++c_->fed - c_->taken.load();
      if (inside > c_->maxInside.load()) c_->maxInside.store(inside);
    }
    return st;
  }
  Status Flush() override {
    c_->fed.store(0);
    c_->taken.store(0);
    return inner_->Flush();
  }
  Status SignalEnd() override { return inner_->SignalEnd(); }
  bool Receive(DecodedRawFrame* out) override {
    if (!inner_->Receive(out)) return false;
    ++c_->taken;
    return true;
  }
  void Close() override { inner_->Close(); }
  int submitCount() const override { return inner_->submitCount(); }
  int flushCount() const override { return inner_->flushCount(); }
  ColorRange OutputRange(const VideoTrackInfo& t) const override { return inner_->OutputRange(t); }

 private:
  std::shared_ptr<DecoderBackend> inner_;
  std::shared_ptr<DecodeCounts> c_;
};

/** A frame the decode-order fake keeps until `release` (pts -1: none). */
struct HoldBack {
  std::atomic<int64_t> ptsUs{-1};
  std::atomic<bool> release{false};
};

/**
 * A decoder that hands its frames out in decode order, as VideoToolbox does
 * for B-frame streams: after a flush the keyframe first (it decodes first),
 * then every second frame before the one ahead of it.
 */
class ReorderingDecoder : public DecoderBackend {
 public:
  ReorderingDecoder(std::shared_ptr<DecoderBackend> inner, std::shared_ptr<HoldBack> hold)
      : inner_(std::move(inner)), hold_(std::move(hold)) {}
  Status Configure(const VideoTrackInfo& t) override { return inner_->Configure(t); }
  Status Submit(const EncodedPacket& p) override { return inner_->Submit(p); }
  Status Flush() override {
    pending_.clear();
    held_.reset();
    swapped_ = false;
    ended_ = false;
    emitted_ = 0;
    return inner_->Flush();
  }
  Status SignalEnd() override {
    ended_ = true;
    return inner_->SignalEnd();
  }
  bool Receive(DecodedRawFrame* out) override {
    if (held_ && hold_->release.load()) {
      *out = std::move(*held_);
      held_.reset();
      return true;
    }
    DecodedRawFrame f;
    while (inner_->Receive(&f)) {
      if (hold_ && f.ptsUs == hold_->ptsUs.load() && !hold_->release.load()) {
        held_ = std::make_unique<DecodedRawFrame>(std::move(f));
        continue;
      }
      pending_.push_back(std::move(f));
    }
    if (emitted_ == 0 && !pending_.empty()) {
      ++emitted_;
      *out = std::move(pending_.front());
      pending_.pop_front();
      return true;
    }
    if (swapped_ && !pending_.empty()) {
      *out = std::move(pending_.front());
      pending_.pop_front();
      swapped_ = false;
      return true;
    }
    if (pending_.size() >= 2) {
      *out = std::move(pending_[1]);
      pending_.erase(pending_.begin() + 1);
      swapped_ = true;
      return true;
    }
    if (ended_ && !pending_.empty()) {
      *out = std::move(pending_.front());
      pending_.pop_front();
      return true;
    }
    return false;
  }
  void Close() override { inner_->Close(); }
  int submitCount() const override { return inner_->submitCount(); }
  int flushCount() const override { return inner_->flushCount(); }
  ColorRange OutputRange(const VideoTrackInfo& t) const override { return inner_->OutputRange(t); }

 private:
  std::shared_ptr<DecoderBackend> inner_;
  std::shared_ptr<HoldBack> hold_;
  std::deque<DecodedRawFrame> pending_;
  std::unique_ptr<DecodedRawFrame> held_;
  bool swapped_ = false;
  bool ended_ = false;
  int emitted_ = 0;
};

/** The first decoder a platform opens loses its session (VideoToolbox after the background) after `after` packets. */
struct SessionLoss {
  int after = 20;
  std::atomic<int> opens{0};
  std::atomic<int> refused{0};
};

/** A decoder whose session is gone after `after` packets: every later packet is refused with "invalid-session". */
class LosingDecoder : public DecoderBackend {
 public:
  LosingDecoder(std::shared_ptr<DecoderBackend> inner, std::shared_ptr<SessionLoss> loss)
      : inner_(std::move(inner)), loss_(std::move(loss)) {}
  Status Configure(const VideoTrackInfo& t) override { return inner_->Configure(t); }
  Status Submit(const EncodedPacket& p) override {
    if (submitted_ >= loss_->after) {
      ++loss_->refused;
      return Status::Fail(kDecoderSessionLostCode, "vt session");
    }
    ++submitted_;
    return inner_->Submit(p);
  }
  Status Flush() override { return inner_->Flush(); }
  Status SignalEnd() override { return inner_->SignalEnd(); }
  bool Receive(DecodedRawFrame* out) override { return inner_->Receive(out); }
  bool ReceiveWait(DecodedRawFrame* out, int64_t timeoutUs) override {
    return inner_->ReceiveWait(out, timeoutUs);
  }
  void Close() override { inner_->Close(); }
  int submitCount() const override { return inner_->submitCount(); }
  int flushCount() const override { return inner_->flushCount(); }
  ColorRange OutputRange(const VideoTrackInfo& t) const override { return inner_->OutputRange(t); }

 private:
  std::shared_ptr<DecoderBackend> inner_;
  std::shared_ptr<SessionLoss> loss_;
  int submitted_ = 0;
};

class FakePlatform : public compose::GpuExportPlatform {
 public:
  explicit FakePlatform(bool silent, std::shared_ptr<DecodeCounts> counts = nullptr,
                        bool decodeOrder = false, std::shared_ptr<HoldBack> hold = nullptr)
      : silent_(silent), counts_(std::move(counts)), decodeOrder_(decodeOrder),
        hold_(std::move(hold)) {}
  compose::GpuDevice* device() override { return &dev_; }
  std::string description() const override { return "fake gpu"; }
  Result<compose::GpuSourceDecoder> OpenDecoder(const std::string&,
                                                const VideoTrackInfo& track) override {
    if (silent_) {
      Result<compose::GpuSourceDecoder> r;
      r.value.decoder = std::make_shared<SilentDecoder>();
      r.value.binder = [](DecodedRawFrame&&) -> Result<compose::FrameBinding> {
        Result<compose::FrameBinding> b;
        b.status = Status::Fail(kErrDecodeFailed, "never");
        return b;
      };
      r.value.path = "silent";
      return r;
    }
    auto r = compose::OpenUploadDecoder(&dev_, std::make_unique<FfmpegVideoDecoder>(), track);
    if (r.ok() && counts_) {
      r.value.decoder = std::make_shared<CountingDecoder>(r.value.decoder, counts_);
    }
    if (r.ok() && decodeOrder_) {
      r.value.decoder = std::make_shared<ReorderingDecoder>(r.value.decoder, hold_);
      r.value.presentationOrder = false;
    }
    if (r.ok() && loss_ && loss_->opens++ == 0) {
      r.value.decoder = std::make_shared<LosingDecoder>(r.value.decoder, loss_);
    }
    return r;
  }
  void SetLoss(std::shared_ptr<SessionLoss> loss) { loss_ = std::move(loss); }
  Result<std::unique_ptr<compose::OutputSink>> MakeSink(EncoderBackend*, EncoderInput,
                                                        const compose::OutputColor&,
                                                        const compose::AffineMap&, int,
                                                        int) override {
    Result<std::unique_ptr<compose::OutputSink>> r;
    r.status = Status::Fail(kErrInvalidState, "no encoder in the preview");
    return r;
  }

 private:
  compose::test::FakeGpuDevice dev_;
  bool silent_;
  std::shared_ptr<DecodeCounts> counts_;
  bool decodeOrder_;
  std::shared_ptr<HoldBack> hold_;
  std::shared_ptr<SessionLoss> loss_;
};

struct Harness {
  std::shared_ptr<VideoEntry> entry;
  std::shared_ptr<ViewLog> view = std::make_shared<ViewLog>();
  std::shared_ptr<VsyncGrid> vsync;
  std::shared_ptr<DecodeCounts> counts = std::make_shared<DecodeCounts>();
  std::shared_ptr<HoldBack> hold = std::make_shared<HoldBack>();
  std::unique_ptr<CompositorRenderer> r;
  std::unique_ptr<VideoFeeder> feeder;
  std::mutex mu;
  std::vector<int64_t> shown;
  int64_t firstPts = -1;
  int eos = 0;
  std::vector<Status> failures;
  /** Runs inside Drain between collecting the frame events and the end-of-stream check. */
  std::function<void()> drainGap;

  explicit Harness(const char* clip, bool silent = false, int64_t silenceNs = 0,
                   bool withVsync = false, bool realGpu = false, bool decodeOrder = false,
                   std::shared_ptr<const PreviewCompositionSpec> composition = nullptr,
                   compose::FramingWire framing = {},
                   compose::OutputRequest outputRequest = {}) {
    auto opened = VideoRegistry::Instance().CreateOfflineFromFile(Fixture(clip));
    EXPECT_TRUE(opened.ok()) << opened.status.errorMessage;
    entry = opened.value;
    CompositorOptions o;
    o.ownerKey = "preview-test";
    o.timeline = entry->timeline();
    o.framing = std::move(framing);
    o.outputRequest = outputRequest;
    o.composition = composition;
    o.entry = composition ? entry : nullptr;
    if (realGpu) {
      // The export's platform (Metal + VideoToolbox / upload on the macOS host).
      o.makePlatform = compose::CreateGpuExportPlatform;
    } else {
      auto counts = this->counts;
      auto hold = this->hold;
      o.makePlatform = [silent, counts, decodeOrder,
                        hold]() -> Result<std::unique_ptr<compose::GpuExportPlatform>> {
        Result<std::unique_ptr<compose::GpuExportPlatform>> p;
        p.value = std::make_unique<FakePlatform>(silent, counts, decodeOrder, hold);
        return p;
      };
    }
    auto view = this->view;
    o.makePresenter = [view](compose::GpuDevice* d) -> Result<std::unique_ptr<PreviewPresenter>> {
      Result<std::unique_ptr<PreviewPresenter>> p;
      p.value = std::make_unique<FakePresenter>(d, view);
      return p;
    };
    if (silenceNs > 0) o.silenceTimeoutNs = silenceNs;
    o.afterFrameEventsCollectedForTest = [this] {
      if (drainGap) drainGap();
    };
    if (withVsync) {
      vsync = std::make_shared<VsyncGrid>();
      o.vsync = vsync;
    }
    r = std::make_unique<CompositorRenderer>(o);
    r->onFirstFrameShown = [this](uint64_t, int64_t pts) {
      std::lock_guard<std::mutex> l(mu);
      firstPts = pts;
    };
    r->onFrameShown = [this](uint64_t, int64_t pts) {
      std::lock_guard<std::mutex> l(mu);
      shown.push_back(pts);
    };
    r->onEos = [this](uint64_t) {
      std::lock_guard<std::mutex> l(mu);
      ++eos;
    };
    r->onFailed = [this](Status st) {
      std::lock_guard<std::mutex> l(mu);
      failures.push_back(st);
    };
  }
  ~Harness() {
    feeder.reset();
    if (r) r->Close();
    if (entry) VideoRegistry::Instance().Release(entry->id());
  }

  void Open() {
    ASSERT_TRUE(r->Configure(entry->packets()->track()).ok);
    ASSERT_TRUE(r->WaitOpen(5'000'000));
  }
  /** A seek: flush, then the feed from `tUs` (exact by default), as the player starts it. */
  void Seek(int64_t tUs, uint64_t gen, SeekMode mode = SeekMode::Accurate) {
    if (feeder) feeder->Flush(gen); else r->Flush(gen);
    feeder = std::make_unique<VideoFeeder>(entry, r.get());
    feeder->Start(tUs, mode, gen);
    r->SetPrerollUntil(mode == SeekMode::Accurate ? feeder->targetUs() : tUs);
  }
  /**
   * A seek while paused, as the player runs it: the clock stands at the
   * target until the first frame's event arrives, then the player pauses and
   * drains no more. True when the first frame was shown.
   */
  bool PumpUntilFirst(int64_t clockUs, int64_t forMs) {
    const int64_t end = SteadyNowNs() + forMs * 1'000'000;
    while (SteadyNowNs() < end) {
      feeder->Pump();
      r->Drain(clockUs, SteadyNowNs(), 16'666'667);
      {
        std::lock_guard<std::mutex> l(mu);
        if (firstPts >= 0 || !failures.empty()) return firstPts >= 0;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return false;
  }
  /** A sequence start under a clock frozen at `clockUs`: true when its first frame was shown. */
  bool PumpUntilFirstSequence(int64_t clockUs, int64_t forMs) {
    const int64_t end = SteadyNowNs() + forMs * 1'000'000;
    while (SteadyNowNs() < end) {
      r->Drain(clockUs, SteadyNowNs(), 16'666'667);
      {
        std::lock_guard<std::mutex> l(mu);
        if (firstPts >= 0 || !failures.empty()) return firstPts >= 0;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return false;
  }
  /** Pumps like the player: feed, then drain against `clockUs(now)`. */
  template <class Clock>
  void Pump(Clock clockUs, int64_t forMs) {
    const int64_t end = SteadyNowNs() + forMs * 1'000'000;
    while (SteadyNowNs() < end) {
      feeder->Pump();
      const int64_t now = SteadyNowNs();
      r->Drain(clockUs(now), now, 16'666'667);
      {
        std::lock_guard<std::mutex> l(mu);
        if (eos > 0 || !failures.empty()) return;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
  }
};

}  // namespace

// A frame the view refuses (iOS inactive) was recorded already: it is
// submitted at once, not left in the device until the next present (Metal kept
// every dropped frame's passes and source images in one open command buffer).
TEST(PreviewCompositor, ADroppedFrameIsSubmittedNotKeptForTheNextPresent) {
  // The view refuses 5 frames after it showed 3 (the app went inactive).
  auto fourthPresentFence = [](int refuse) {
    Harness h("mkv_h264_bf_3s.mkv");
    h.view->refuse = refuse;
    h.view->refuseAfter = 3;
    h.Open();
    h.Seek(0, 1);
    const int64_t t0 = SteadyNowNs();
    h.Pump([&](int64_t now) { return (now - t0) / 1000; }, 1500);
    h.r->Close();
    std::lock_guard<std::mutex> l(h.view->mu);
    EXPECT_GE(h.view->fences.size(), 4u) << "the preview stopped after the dropped frames";
    return h.view->fences.size() < 4 ? compose::FenceValue{0} : h.view->fences[3];
  };
  const compose::FenceValue plain = fourthPresentFence(0);
  const compose::FenceValue afterDrops = fourthPresentFence(5);
  EXPECT_GE(afterDrops, plain + 5) << "the dropped frames were never submitted";
}

// The first frame after a seek is the one the pump waits for before it sends
// more. When the view refuses it (the app inactive at a seek or a start), the
// preview must go on once the view takes frames again, not stay frozen.
TEST(PreviewCompositor, ARefusedFirstFrameDoesNotFreezeThePreview) {
  Harness h("mkv_h264_bf_3s.mkv");
  h.view->refuse = 5;  // from the very first frame
  h.Open();
  h.Seek(0, 1);
  const int64_t t0 = SteadyNowNs();
  h.Pump([&](int64_t now) { return (now - t0) / 1000; }, 1500);
  h.r->Close();
  std::lock_guard<std::mutex> l(h.view->mu);
  EXPECT_GE(h.view->frames, 10) << "frozen after the refused first frame";
}

TEST(PreviewCompositor, PlaysInOrderFromTheSeekTargetAndEndsAfterTheLastFrame) {
  Harness h("mkv_h264_bf_3s.mkv");
  h.Open();
  // Frame 75 of 90 (30 fps): an exact seek shows it first, never the preroll.
  const int64_t target = 2'500'000;
  h.Seek(target, 1);
  const int64_t t0 = SteadyNowNs();
  h.Pump([&](int64_t now) { return target + (now - t0) / 1000; }, 3000);
  h.r->Close();
  std::lock_guard<std::mutex> l(h.mu);
  ASSERT_TRUE(h.failures.empty()) << h.failures[0].errorMessage;
  EXPECT_EQ(h.eos, 1);
  ASSERT_FALSE(h.shown.empty());
  EXPECT_NEAR(static_cast<double>(h.firstPts), 2'500'000.0, 1500.0);
  EXPECT_EQ(h.shown.front(), h.firstPts);
  for (size_t i = 1; i < h.shown.size(); ++i) EXPECT_GT(h.shown[i], h.shown[i - 1]);
  const Timeline* tl = h.entry->timeline();
  SampleEntry last;
  ASSERT_TRUE(tl->Get(tl->frameCount() - 1, &last).ok);
  EXPECT_EQ(h.shown.back(), last.ptsUs);
  // Frames 75..89, on time on an idle host: all shown, none late.
  const CompositorReadouts ro = h.r->readouts();
  EXPECT_EQ(ro.presented, static_cast<int64_t>(h.shown.size()));
  EXPECT_EQ(h.shown.size() + static_cast<size_t>(ro.dropped), 15u);
  EXPECT_GT(ro.prerollSkipped, 0);  // the GOP from its keyframe up to frame 75
  EXPECT_EQ(ro.decodePath, "upload");
  EXPECT_EQ(ro.gpu, "fake gpu");
  EXPECT_EQ(ro.canvasWidth, h.entry->packets()->track().codedWidth);
  EXPECT_EQ(ro.viewWidth, 301);
  EXPECT_EQ(h.view->closes.load(), 1);
}

// The end of the stream never overtakes the shown callback of the last frame:
// the render thread finishes it after Drain collected the frame events but
// before Drain checks for the end. Every present is held at the view until the
// gap inside Drain lets it pass, so each Drain runs through that interleaving
// (a frame finishing between the event collection and the end check) instead
// of leaving it to the render thread's timing.
TEST(PreviewCompositor, TheEndIsNeverReportedBeforeTheLastFramesShownCallback) {
  Harness h("mkv_h264_bf_3s.mkv");
  h.view->gated = true;
  h.drainGap = [&h] {
    if (h.view->waiting.load() == 0) return;  // no frame is being presented right now
    int before;
    {
      std::lock_guard<std::mutex> l(h.view->mu);
      before = h.view->frames;
    }
    h.view->permits.fetch_add(1);
    // The frame finishes: wait (bounded) until the view logged it, then a short
    // moment for its event push and for the render thread to clear busy_.
    for (int i = 0; i < 100; ++i) {
      {
        std::lock_guard<std::mutex> l(h.view->mu);
        if (h.view->frames > before) break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  };
  size_t shownAtEos = 0;
  h.r->onEos = [&h, &shownAtEos](uint64_t) {
    std::lock_guard<std::mutex> l(h.mu);
    ++h.eos;
    shownAtEos = h.shown.size();
  };
  h.Open();
  const int64_t target = 2'500'000;
  h.Seek(target, 1);
  ASSERT_TRUE(h.PumpUntilFirst(target, 3000));
  const int64_t t0 = SteadyNowNs();
  h.Pump([&](int64_t now) { return target + (now - t0) / 1000; }, 4000);
  h.r->Close();
  std::lock_guard<std::mutex> l(h.mu);
  ASSERT_TRUE(h.failures.empty()) << h.failures[0].errorMessage;
  EXPECT_EQ(h.eos, 1);
  const Timeline* tl = h.entry->timeline();
  SampleEntry last;
  ASSERT_TRUE(tl->Get(tl->frameCount() - 1, &last).ok);
  ASSERT_FALSE(h.shown.empty());
  EXPECT_EQ(h.shown.back(), last.ptsUs) << "the last frame was never shown";
  EXPECT_EQ(shownAtEos, h.shown.size()) << "the end came before the last frame was shown";
}

// A decoder in decode order (VideoToolbox, B-frames): the preview still shows
// every frame in presentation order, the exact seek's target first, and drops
// none (frames shown before an earlier one came out made that one late).
TEST(PreviewCompositor, ADecoderInDecodeOrderStillPlaysInPresentationOrder) {
  Harness h("mkv_h264_bf_3s.mkv", false, 0, false, false, /*decodeOrder=*/true);
  h.Open();
  const int64_t target = 2'500'000;
  h.Seek(target, 1);
  // The player's clock stands at the target until the first frame is shown
  // (decoding the GOP up to it takes a host-dependent time); only then it runs.
  ASSERT_TRUE(h.PumpUntilFirst(target, 3000));
  const int64_t t0 = SteadyNowNs();
  h.Pump([&](int64_t now) { return target + (now - t0) / 1000; }, 3000);
  {
    std::lock_guard<std::mutex> l(h.mu);
    ASSERT_TRUE(h.failures.empty()) << h.failures[0].errorMessage;
    EXPECT_EQ(h.eos, 1);
    ASSERT_FALSE(h.shown.empty());
    EXPECT_NEAR(static_cast<double>(h.firstPts), 2'500'000.0, 1500.0);
    for (size_t i = 1; i < h.shown.size(); ++i) EXPECT_GT(h.shown[i], h.shown[i - 1]);
    const CompositorReadouts ro = h.r->readouts();
    EXPECT_EQ(ro.dropped, 0);
    EXPECT_EQ(h.shown.size(), 15u);
    h.firstPts = -1;
    h.shown.clear();
  }
  // A paused exact seek: the target frame, not the one the decoder emitted first.
  h.Seek(1'000'000, 2);
  ASSERT_TRUE(h.PumpUntilFirst(1'000'000, 2000));
  h.r->Close();
  std::lock_guard<std::mutex> l(h.mu);
  EXPECT_NEAR(static_cast<double>(h.firstPts), 1'000'000.0, 1500.0);
}

// The same from a keyframe seek (no target frame: the feed starts at the
// keyframe, which can lie after the seek time).
TEST(PreviewCompositor, ADecoderInDecodeOrderPlaysInOrderAfterAKeyframeSeek) {
  Harness h("mkv_h264_bf_3s.mkv", false, 0, false, false, /*decodeOrder=*/true);
  h.Open();
  h.Seek(1'000'000, 1, SeekMode::ClosestKeyframe);
  const int64_t t0 = SteadyNowNs();
  int64_t start = -1;
  h.Pump(
      [&](int64_t now) {
        std::lock_guard<std::mutex> l(h.mu);
        if (h.firstPts >= 0 && start < 0) start = h.firstPts;
        return (start < 0 ? 1'000'000 : start) + (now - t0) / 1000;
      },
      1500);
  h.r->Close();
  std::lock_guard<std::mutex> l(h.mu);
  ASSERT_TRUE(h.failures.empty()) << h.failures[0].errorMessage;
  ASSERT_GT(h.shown.size(), 10u);
  for (size_t i = 1; i < h.shown.size(); ++i) EXPECT_GT(h.shown[i], h.shown[i - 1]);
}

// A frame a decode-order decoder lets out only after a later one was shown is
// dropped: shown then, the picture would step back.
TEST(PreviewCompositor, AFrameThatComesOutAfterALaterOneWasShownIsDropped) {
  Harness h("mkv_h264_bf_3s.mkv", false, 0, false, false, /*decodeOrder=*/true);
  const Timeline* tl = h.entry->timeline();
  SampleEntry f85, f86;
  ASSERT_TRUE(tl->Get(85, &f85).ok);
  ASSERT_TRUE(tl->Get(86, &f86).ok);
  h.hold->ptsUs = f85.ptsUs;
  h.Open();
  h.Seek(2'500'000, 1);
  // The clock stands just before frame 86: it is shown while 85 is held.
  const int64_t clock = f86.ptsUs - 20'000;
  h.Pump([&](int64_t) { return clock; }, 500);
  {
    std::lock_guard<std::mutex> l(h.mu);
    ASSERT_FALSE(h.shown.empty());
    EXPECT_EQ(h.shown.back(), f86.ptsUs);
  }
  // Frame 85 comes out now, 13 ms late: not late enough for the clock's drop.
  h.hold->release = true;
  h.Pump([&](int64_t) { return clock; }, 500);
  h.r->Close();
  std::lock_guard<std::mutex> l(h.mu);
  for (size_t i = 1; i < h.shown.size(); ++i) EXPECT_GT(h.shown[i], h.shown[i - 1]);
  EXPECT_EQ(std::count(h.shown.begin(), h.shown.end(), f85.ptsUs), 0);
}

TEST(PreviewCompositor, FirstFrameShowsAtOnceUnderAFrozenClockThenWaits) {
  Harness h("mkv_h264_bf_3s.mkv");
  h.Open();
  h.Seek(1'000'000, 1);
  // Seeking: the clock stands at 0 (as the player's is while seeking).
  h.Pump([](int64_t) { return int64_t{0}; }, 600);
  {
    std::lock_guard<std::mutex> l(h.mu);
    ASSERT_EQ(h.shown.size(), 1u);
    EXPECT_NEAR(static_cast<double>(h.firstPts), 1'000'000.0, 1500.0);
  }
  {
    std::lock_guard<std::mutex> vl(h.view->mu);
    ASSERT_EQ(h.view->presentAt.size(), 1u);
    EXPECT_EQ(h.view->presentAt[0], 0);  // as soon as possible
  }
  // A paused exact seek: the clock stands at the target itself, so the next
  // frame is within two vsyncs of it. Until the player saw the first frame
  // (and paused), nothing else may be presented: the target frame is what
  // the paused preview shows, not the one after it.
  {
    std::lock_guard<std::mutex> l(h.mu);
    h.firstPts = -1;
    h.shown.clear();
  }
  h.Seek(2'000'000, 2);
  ASSERT_TRUE(h.PumpUntilFirst(2'000'000, 2000));
  std::this_thread::sleep_for(std::chrono::milliseconds(100));  // render thread idle
  h.r->Close();
  std::lock_guard<std::mutex> l(h.mu);
  ASSERT_EQ(h.shown.size(), 1u);
  EXPECT_NEAR(static_cast<double>(h.shown[0]), 2'000'000.0, 1500.0);
  std::lock_guard<std::mutex> vl(h.view->mu);
  EXPECT_EQ(h.view->presentAt.size(), 2u) << "presented after the target frame";
}

TEST(PreviewCompositor, LateFramesAreDroppedNotShown) {
  Harness h("mkv_h264_bf_10s.mkv");
  h.Open();
  h.Seek(0, 1);
  // After 300 ms the clock jumps a second ahead (a stall elsewhere): the
  // frames of that second are late and dropped, never shown.
  const int64_t t0 = SteadyNowNs();
  h.Pump(
      [&](int64_t now) {
        const int64_t e = (now - t0) / 1000;
        return e < 300'000 ? e : e + 1'000'000;
      },
      1000);
  h.r->Close();
  const CompositorReadouts ro = h.r->readouts();
  EXPECT_GT(ro.dropped, 0) << "presented " << ro.presented << " preroll " << ro.prerollSkipped
                           << " shown " << h.shown.size();
  std::lock_guard<std::mutex> l(h.mu);
  for (size_t i = 1; i < h.shown.size(); ++i) EXPECT_GT(h.shown[i], h.shown[i - 1]);
  // Nothing from the skipped second (roughly 0.35 .. 1.3 s) was shown late.
  const auto skipped = std::count_if(h.shown.begin(), h.shown.end(), [](int64_t p) {
    return p > 450'000 && p < 1'250'000;
  });
  EXPECT_EQ(skipped, 0);
}

// A CPU decoder (FFmpeg) keeps every decoded frame until it is taken out: the
// feed stops once a few frames are waiting, whether in the renderer's queue
// or still inside the decoder. (Unbounded, 4K playback on a 3 GB phone was
// killed by the low-memory killer.)
TEST(PreviewCompositor, DecodedFramesStayBoundedInsideTheDecoder) {
  Harness h("mkv_h264_bf_10s.mkv");
  h.Open();
  h.Seek(0, 1);
  const int64_t t0 = SteadyNowNs();
  h.Pump([&](int64_t now) { return (now - t0) / 1000; }, 1000);
  h.r->Close();
  EXPECT_LE(h.counts->maxInside.load(), 12) << "fed " << h.counts->fed.load() << " taken "
                                            << h.counts->taken.load();
}

TEST(PreviewCompositor, SilentDecoderIsReportedForTheSoftwareSwitch) {
  Harness h("mkv_h264_bf_3s.mkv", /*silent=*/true, /*silenceNs=*/200'000'000);
  h.Open();
  h.Seek(0, 1);
  h.Pump([](int64_t) { return int64_t{0}; }, 2000);
  std::lock_guard<std::mutex> l(h.mu);
  ASSERT_EQ(h.failures.size(), 1u);
  EXPECT_EQ(h.failures[0].errorCode, kErrCodecUnsupported);
  EXPECT_TRUE(h.shown.empty());
}

TEST(PreviewCompositor, AFlushNeverShowsAFrameFromBeforeIt) {
  Harness h("mkv_h264_bf_10s.mkv");
  h.Open();
  h.Seek(0, 1);
  const int64_t t0 = SteadyNowNs();
  h.Pump([&](int64_t now) { return (now - t0) / 1000; }, 300);
  size_t before = 0;
  {
    std::lock_guard<std::mutex> l(h.mu);
    before = h.shown.size();
  }
  ASSERT_GT(before, 0u);
  // Seek to 8 s: whatever was decoded or handed to the render thread is gone.
  h.Seek(8'000'000, 2);
  const int64_t t1 = SteadyNowNs();
  h.Pump([&](int64_t now) { return 8'000'000 + (now - t1) / 1000; }, 300);
  h.r->Close();
  std::lock_guard<std::mutex> l(h.mu);
  ASSERT_GT(h.shown.size(), before);
  EXPECT_NEAR(static_cast<double>(h.shown[before]), 8'000'000.0, 1500.0);
  for (size_t i = before; i < h.shown.size(); ++i) EXPECT_GE(h.shown[i], 8'000'000 - 1500);
}

TEST(PreviewCompositor, CloseGivesTheViewBackBeforeItReturns) {
  Harness h("mkv_h264_bf_3s.mkv");
  h.Open();
  h.Seek(0, 1);
  h.Pump([](int64_t) { return int64_t{0}; }, 200);
  EXPECT_EQ(h.view->closes.load(), 0);
  h.r->Close();
  // The next producer (a platform decoder, the next compositor) may connect now.
  EXPECT_EQ(h.view->closes.load(), 1);
  // Nothing renders after the close.
  const int frames = h.view->frames;
  h.r->Drain(0, SteadyNowNs(), 16'666'667);
  EXPECT_EQ(h.view->frames, frames);
}

TEST(PreviewCompositor, CloseGivesTheDecoderSlotBackToThePool) {
  using sherpa_onnx::codec::CodecArbiter;
  using sherpa_onnx::codec::CodecCaps;
  using sherpa_onnx::codec::CodecCatalog;
  using sherpa_onnx::codec::CodecRuntime;
  using sherpa_onnx::codec::ResourceClass;
  namespace codec = sherpa_onnx::codec;
  auto inUse = []() {
    int n = 0;
    for (auto c : {ResourceClass::HwVideoDecodeCpu, ResourceClass::HwVideoDecodeDisplay,
                   ResourceClass::SwVideoDecode}) {
      n += CodecArbiter::Instance().InUse(c);
    }
    return n;
  };
  CodecRuntime::Instance().ResetForTest();
  CodecCaps::Instance().Init(2LL * 1024 * 1024 * 1024);
  {
    // A catalog row for the clip's codec, so the compositor selects through the arbiter.
    codec::Provider p;
    p.media = codec::Media::Video;
    p.dir = codec::Direction::Decode;
    p.codec = "h264";
    p.tier = codec::Tier::Hardware;
    p.origin = codec::Origin::Platform;
    p.name = "test.hw";
    p.caps.maxW = 4096;
    p.caps.maxH = 4096;
    CodecCatalog::Instance().Register(p);
  }
  {
    Harness h("mkv_h264_bf_3s.mkv");
    h.Open();
    EXPECT_GT(inUse(), 0) << "the compositor holds a decoder slot while open";
    // The view detaches: the preview closes the compositor; the slot is free again.
    h.r->Close();
    EXPECT_EQ(inUse(), 0);
  }
  CodecRuntime::Instance().ResetForTest();
}

// X-7: a preview of a clip alone holds its decoder in the decoder budget (the
// plans of other compositions counted nothing for it) until it closes.
TEST(PreviewCompositor, AnOpenPreviewOfOneClipHoldsItsDecoderInTheBudget) {
  auto& budget = compose::DecoderBudget::Instance();
  budget.ResetForTest();
  budget.SetHardwareCapacity(nullptr);
  budget.SetDevice(8LL << 30, 8);
  {
    Harness h("mkv_h264_bf_3s.mkv");
    h.Open();
    EXPECT_EQ(budget.Totals().decoders(), 1);
    h.r->Close();
    EXPECT_EQ(budget.Totals().decoders(), 0);
  }
  budget.ResetForTest();
}

TEST(PreviewCompositor, PresentsOnTheVsyncGrid) {
  Harness h("mkv_h264_bf_3s.mkv", false, 0, /*withVsync=*/true);
  const int64_t period = 16'666'667;
  const int64_t phase = SteadyNowNs();
  h.vsync->OnVsync(phase, period);
  h.Open();
  h.Seek(0, 1);
  const int64_t t0 = SteadyNowNs();
  h.Pump([&](int64_t now) { return (now - t0) / 1000; }, 500);
  h.r->Close();
  std::lock_guard<std::mutex> l(h.view->mu);
  ASSERT_GT(h.view->presentAt.size(), 5u);
  // After the first (as soon as possible): half a period before a vsync.
  for (size_t i = 1; i < h.view->presentAt.size(); ++i) {
    const int64_t at = h.view->presentAt[i] + period / 2 - phase;
    EXPECT_EQ(((at % period) + period) % period, 0) << i;
  }
}

// A frame is released up to two vsyncs before its time. A view that shows the
// newest frame when it composes gets it shortly before that time; a view that
// presents at the time gets it at once (held back, it missed its vsync).
TEST(PreviewCompositor, OnlyAViewThatShowsTheNewestFrameWaitsForTheFramesTime) {
  for (const bool atTime : {false, true}) {
    SCOPED_TRACE(atTime ? "presents at the time" : "shows the newest frame");
    Harness h("mkv_h264_bf_3s.mkv");
    h.view->presentsAtTime = atTime;
    h.Open();
    h.Seek(0, 1);
    const int64_t t0 = SteadyNowNs();
    h.Pump([&](int64_t now) { return (now - t0) / 1000; }, 700);
    h.r->Close();
    std::lock_guard<std::mutex> l(h.view->mu);
    int early = 0, frames = 0;
    for (size_t i = 0; i < h.view->presentAt.size(); ++i) {
      if (h.view->presentAt[i] <= 0) continue;  // the first frame: at once
      ++frames;
      if (h.view->presentAt[i] - h.view->submittedNs[i] > 8'000'000) ++early;
    }
    ASSERT_GT(frames, 10);
    if (atTime) {
      EXPECT_GT(early, frames / 2) << "frames were held back for a view that presents at the time";
    } else {
      EXPECT_LE(early, 1) << "frames reached a TextureView-like view long before their time";
    }
  }
}

// A view that presents at the time needs each frame decided on time: the
// compositor keeps the pump at the busy pace there, the others at its default.
TEST(PreviewCompositor, AViewThatPresentsAtTheTimeKeepsTheBusyPumpPace) {
  for (const bool atTime : {false, true}) {
    Harness h("mkv_h264_bf_3s.mkv");
    h.view->presentsAtTime = atTime;
    h.Open();
    EXPECT_EQ(h.r->PlayingPumpIntervalUs(), atTime ? 5'000 : 0);
  }
}

TEST(PreviewCompositorCapture, ReadsBackTheLastPresentedCanvas) {
  Harness h("mkv_h264_bf_3s.mkv");
  h.Open();
  CompositorRenderer::Capture cap;
  EXPECT_EQ(h.r->CaptureLast(&cap, 1'000'000).errorCode, kErrPreviewInvalidState);
  h.Seek(1'000'000, 1);
  h.Pump([](int64_t) { return int64_t{0}; }, 400);
  ASSERT_TRUE(h.r->CaptureLast(&cap, 2'000'000).ok);
  EXPECT_EQ(cap.frameIndex, 30);
  EXPECT_NEAR(static_cast<double>(cap.ptsUs), 1'000'000.0, 1500.0);
  EXPECT_EQ(cap.width, h.entry->packets()->track().codedWidth);
  EXPECT_EQ(cap.rgba.size(), static_cast<size_t>(cap.width) * cap.height * 4);
}

TEST(VsyncGrid, NearestVsyncAndPresentTime) {
  VsyncGrid g;
  EXPECT_EQ(g.PresentTimeFor(123), 123);  // no vsync yet
  g.OnVsync(1'000'000'000, 10'000'000);
  EXPECT_EQ(g.VsyncNear(1'004'000'000), 1'000'000'000);
  EXPECT_EQ(g.VsyncNear(1'006'000'000), 1'010'000'000);
  EXPECT_EQ(g.VsyncNear(1'034'000'000), 1'030'000'000);
  EXPECT_EQ(g.VsyncNear(996'000'000), 1'000'000'000);
  EXPECT_EQ(g.VsyncNear(994'000'000), 990'000'000);
  // Half a period before the vsync: taken there, not one earlier.
  EXPECT_EQ(g.PresentTimeFor(1'026'000'000), 1'025'000'000);
  EXPECT_EQ(g.PresentTimeFor(1'024'000'000), 1'015'000'000);
  g.OnVsync(1'040'000'000, 0);  // keeps the period
  EXPECT_EQ(g.periodNs(), 10'000'000);
}

TEST(RendererChoice, ParseAndExplicitModes) {
  using M = RendererMode;
  EXPECT_EQ(ParseRendererMode("compositor"), M::Compositor);
  EXPECT_EQ(ParseRendererMode("platform"), M::Platform);
  EXPECT_EQ(ParseRendererMode(""), M::Auto);
  EXPECT_EQ(ParseRendererMode("bogus"), M::Auto);
  EXPECT_EQ(ParseRendererMode("legacy"), M::Auto);
  EXPECT_STREQ(RendererModeName(M::Platform), "platform");
  EXPECT_STREQ(RendererModeName(M::Compositor), "compositor");
  EXPECT_STREQ(RendererModeName(M::Auto), "auto");
  // No GPU: always the platform renderer.
  EXPECT_EQ(ResolveRendererMode(M::Compositor, false), M::Platform);
  EXPECT_EQ(ResolveRendererMode(M::Auto, false, true), M::Platform);
  // An explicit choice stands.
  EXPECT_EQ(ResolveRendererMode(M::Platform, true), M::Platform);
  EXPECT_EQ(ResolveRendererMode(M::Platform, true, true), M::Platform);
  EXPECT_EQ(ResolveRendererMode(M::Compositor, true), M::Compositor);
}

// `auto` is the platform renderer for a plain clip, the compositor as soon as
// one compositor-only feature is in use.
TEST(RendererChoice, AutoIsThePlatformRendererForAPlainClip) {
  using M = RendererMode;
  EXPECT_EQ(ResolveRendererMode(M::Auto, true), M::Platform);
  EXPECT_FALSE(AutoKeepsCompositor(false, false, false));
  EXPECT_FALSE(AutoKeepsCompositor(false, false, false, false));
  EXPECT_EQ(ResolveRendererMode(M::Auto, true, AutoKeepsCompositor(false, false, false)),
            M::Platform);
  // Each compositor-only feature alone.
  EXPECT_EQ(ResolveRendererMode(M::Auto, true, AutoKeepsCompositor(true, false, false)),
            M::Compositor);  // canvas / fit / crop
  EXPECT_EQ(ResolveRendererMode(M::Auto, true, AutoKeepsCompositor(false, true, false)),
            M::Compositor);  // texts
  EXPECT_EQ(ResolveRendererMode(M::Auto, true, AutoKeepsCompositor(false, false, true)),
            M::Compositor);  // HDR / Log clip
  EXPECT_EQ(ResolveRendererMode(M::Auto, true, AutoKeepsCompositor(false, false, false, true)),
            M::Compositor);  // keepHdr
  EXPECT_EQ(ResolveRendererMode(M::Auto, true, AutoKeepsCompositor(false, false, false, false, true)),
            M::Compositor);  // a mirrored clip the platform renderer cannot mirror
  EXPECT_EQ(ResolveRendererMode(M::Auto, true, false, true), M::Compositor);  // composition
}

// The same through the player's own options: what it reads to choose.
TEST(PreviewPlayerRenderer, EachCompositorOnlyOptionKeepsAutoOnTheCompositor) {
  auto opened = VideoRegistry::Instance().CreateOfflineFromFile(Fixture("mkv_h264_bf_3s.mkv"));
  ASSERT_TRUE(opened.ok());
  auto make = [&](const std::function<void(PreviewPlayerOptions&)>& set) {
    PreviewPlayerOptions o;
    o.audioDecision = AudioDecision::Absent;
    set(o);
    auto p = std::make_shared<PreviewPlayer>("vprev_auto_rule", opened.value, o);
    const bool only = p->CompositorOnlyFeature();
    return only;
  };
  EXPECT_FALSE(make([](PreviewPlayerOptions&) {}));
  EXPECT_TRUE(make([](PreviewPlayerOptions& o) { o.textsJson = "[{}]"; }));
  EXPECT_TRUE(make([](PreviewPlayerOptions& o) { o.keepHdr = true; }));
  EXPECT_TRUE(make([](PreviewPlayerOptions& o) { o.framing.numbers = {1920, 1080, 0, 0, 0, 0}; }));
  VideoRegistry::Instance().Release(opened.value->id());
}

namespace {

/** A compositor for the player-level tests: silent decoder unless `softwareOnly`, or no GPU. */
std::unique_ptr<IVideoRenderer> MakeTestCompositor(std::shared_ptr<VideoEntry> entry,
                                                   std::shared_ptr<ViewLog> view,
                                                   bool softwareOnly, bool noGpu,
                                                   bool uploadFirst) {
  CompositorOptions o;
  o.ownerKey = "vprev_g6_player";
  o.timeline = entry->timeline();
  o.softwareOnly = softwareOnly;
  o.silenceTimeoutNs = 200'000'000;
  o.makePlatform = [softwareOnly, noGpu,
                    uploadFirst]() -> Result<std::unique_ptr<compose::GpuExportPlatform>> {
    Result<std::unique_ptr<compose::GpuExportPlatform>> p;
    if (noGpu) {
      p.status = Status::Fail(kErrGpuUnavailable, "no GPU in this test");
      return p;
    }
    p.value = std::make_unique<FakePlatform>(/*silent=*/!softwareOnly && !uploadFirst);
    return p;
  };
  o.makePresenter = [view](compose::GpuDevice* d) -> Result<std::unique_ptr<PreviewPresenter>> {
    Result<std::unique_ptr<PreviewPresenter>> p;
    p.value = std::make_unique<FakePresenter>(d, view);
    return p;
  };
  return std::make_unique<CompositorRenderer>(std::move(o));
}

struct PlayerRun {
  std::shared_ptr<VideoEntry> entry;
  std::shared_ptr<PreviewPlayer> player;
  std::shared_ptr<ViewLog> view = std::make_shared<ViewLog>();
  std::atomic<int> made{0};
  std::atomic<int> platform{0};

  PlayerRun(RendererMode mode, bool noGpu, bool uploadFirst = false) {
    auto opened = VideoRegistry::Instance().CreateOfflineFromFile(Fixture("mkv_h264_bf_3s.mkv"));
    EXPECT_TRUE(opened.ok());
    entry = opened.value;
    PreviewPlayerOptions opts;
    opts.audioDecision = AudioDecision::Absent;
    opts.renderer = mode;
    player = std::make_shared<PreviewPlayer>("vprev_g6_player", entry, opts);
    EXPECT_TRUE(player->Post({PreviewInputKind::Prepare}, 0).status.ok);
    EXPECT_TRUE(player->Post({PreviewInputKind::Prepared}, 0).status.ok);
    auto e = entry;
    auto v = view;
    Status st = player->AttachCompositor(
        [this, e, v, noGpu, uploadFirst](bool softwareOnly) {
          ++made;
          return MakeTestCompositor(e, v, softwareOnly, noGpu, uploadFirst);
        },
        [this]() {
          ++platform;
          return Status::Ok();
        });
    EXPECT_TRUE(st.ok) << st.errorMessage;
    player->Post({PreviewInputKind::Play}, 0);
  }
  ~PlayerRun() {
    player->DetachVideoRenderer();
    player->StopPump();
    player->Post({PreviewInputKind::Release}, 0);
    player.reset();
    VideoRegistry::Instance().Release(entry->id());
  }
  void RunFor(int ms) {
    const int64_t end = SteadyNowNs() + int64_t{ms} * 1'000'000;
    while (SteadyNowNs() < end) {
      player->PumpOnce();
      std::this_thread::sleep_for(std::chrono::milliseconds(3));
    }
  }
};

}  // namespace

// The player's compositor failure paths (HandleCompositorFailure): a decoder
// that never emits switches the compositor once to software decoders, at the
// position the preview is at, and the picture comes.
TEST(PreviewPlayerCompositor, SilentDecoderSwitchesOnceToSoftware) {
  PlayerRun run(RendererMode::Compositor, /*noGpu=*/false);
  run.RunFor(1500);
  EXPECT_EQ(run.made.load(), 2);
  EXPECT_EQ(run.platform.load(), 0);
  {
    std::lock_guard<std::mutex> l(run.view->mu);
    EXPECT_GT(run.view->frames, 5);
  }
  const std::string snap = run.player->SnapshotJson();
  EXPECT_NE(snap.find("\"kind\":\"compositor\""), std::string::npos) << snap;
  EXPECT_NE(snap.find("\"fellBack\":true"), std::string::npos) << snap;
  EXPECT_EQ(run.player->state().state, PreviewState::Playing);
}

// Auto: a compositor that cannot start on the GPU hands the view to the
// platform renderer, once; an explicit `compositor` reports the failure.
TEST(PreviewPlayerCompositor, AutoHandsOverToPlatformWhenTheGpuFails) {
  {
    PlayerRun run(RendererMode::Auto, /*noGpu=*/true);
    run.RunFor(500);
    EXPECT_EQ(run.made.load(), 1);
    EXPECT_EQ(run.platform.load(), 1);
  }
  {
    PlayerRun run(RendererMode::Compositor, /*noGpu=*/true);
    run.RunFor(500);
    EXPECT_EQ(run.made.load(), 1);
    EXPECT_EQ(run.platform.load(), 0);
    EXPECT_EQ(run.player->state().state, PreviewState::Error);
  }
}

// The upload path (FFmpeg, a hardware decoder whose colour the SurfaceTexture
// cannot carry) stays on the compositor in `auto`: `auto` is the compositor
// only for compositor-only features, which the platform renderer cannot draw.
TEST(PreviewPlayerCompositor, TheUploadPathStaysOnTheCompositor) {
  for (RendererMode mode : {RendererMode::Auto, RendererMode::Compositor}) {
    PlayerRun run(mode, /*noGpu=*/false, /*uploadFirst=*/true);
    run.RunFor(800);
    EXPECT_EQ(run.made.load(), 1);
    EXPECT_EQ(run.platform.load(), 0);
    std::lock_guard<std::mutex> l(run.view->mu);
    EXPECT_GT(run.view->frames, 5);
  }
}

// Loop / replay after the end: the flush after end of stream reopens the
// decoder (a flush is not enough on some decoders), and the clip plays again.
TEST(PreviewCompositor, PlaysAgainAfterTheEnd) {
  Harness h("mkv_h264_bf_3s.mkv");
  h.Open();
  h.Seek(2'700'000, 1);
  const int64_t t0 = SteadyNowNs();
  h.Pump([&](int64_t now) { return 2'700'000 + (now - t0) / 1000; }, 2000);
  {
    std::lock_guard<std::mutex> l(h.mu);
    ASSERT_EQ(h.eos, 1);
    h.shown.clear();
    h.firstPts = -1;
    h.eos = 0;
  }
  h.Seek(0, 2);
  const int64_t t1 = SteadyNowNs();
  h.Pump([&](int64_t now) { return (now - t1) / 1000; }, 400);
  h.r->Close();
  std::lock_guard<std::mutex> l(h.mu);
  ASSERT_TRUE(h.failures.empty()) << h.failures[0].errorMessage;
  ASSERT_GT(h.shown.size(), 3u);
  EXPECT_LE(h.shown.front(), 1500);
  for (size_t i = 1; i < h.shown.size(); ++i) EXPECT_GT(h.shown[i], h.shown[i - 1]);
}

// E23: the player knows the size of its picture before any view attached: the
// clip's upright size, or the canvas of its framing; it is in the snapshot.
TEST(PreviewPlayerCompositor, VideoSizeIsTheUprightClipOrTheCanvas) {
  auto opened = VideoRegistry::Instance().CreateOfflineFromFile(Fixture("h264_rot90_wide.mp4"));
  ASSERT_TRUE(opened.ok());
  auto entry = opened.value;
  int w = 0;
  int h = 0;
  {
    PreviewPlayerOptions opts;
    opts.audioDecision = AudioDecision::Absent;
    PreviewPlayer plain("vprev_e23_plain", entry, opts);
    ASSERT_TRUE(plain.VideoSize(&w, &h));
    EXPECT_EQ(w, 16) << "32x16 coded, rotated 90";
    EXPECT_EQ(h, 32);
    const std::string snap = plain.SnapshotJson();
    EXPECT_NE(snap.find("\"videoSize\":{\"width\":16,\"height\":32}"), std::string::npos)
        << snap;
  }
  {
    PreviewPlayerOptions opts;
    opts.audioDecision = AudioDecision::Absent;
    opts.framing.numbers = {1080, 1350, 1, 20, 2, 0.5, 0.5, 1, 0};
    PreviewPlayer framed("vprev_e23_framed", entry, opts);
    ASSERT_TRUE(framed.VideoSize(&w, &h));
    EXPECT_EQ(w, 1080);
    EXPECT_EQ(h, 1350);
    EXPECT_NE(framed.SnapshotJson().find("\"videoSize\":{\"width\":1080,\"height\":1350}"),
              std::string::npos);
    // A bad wire array does not break the player: the clip's size.
    EXPECT_TRUE(ValidatePreviewFraming(framed.options().framing).ok);
    opts.framing.numbers = {1080};
    EXPECT_FALSE(ValidatePreviewFraming(opts.framing).ok);
    PreviewPlayer bad("vprev_e23_bad", entry, opts);
    ASSERT_TRUE(bad.VideoSize(&w, &h));
    EXPECT_EQ(w, 16);
    EXPECT_EQ(h, 32);
  }
  VideoRegistry::Instance().Release(entry->id());
}

#if defined(__APPLE__)
// E25: an HDR preview (keep-HDR resolved for an HDR display) composes the HLG
// signal on the 10-bit canvas and presents it; the same clip in SDR (the
// default) is the export's tone-mapped still, pixel for pixel.
TEST(PreviewCompositorHdr, AKeepHdrPreviewPresentsFromATenBitCanvas) {
  if (!compose::HasGpuExportPlatform()) GTEST_SKIP() << "no GPU platform";
  if (!std::ifstream(Fixture("hdr_hlg10.mp4")).good()) GTEST_SKIP();
  RegisterBundledVideoSwDecoders();
  RegisterDecoderFactory(
      []() { return std::unique_ptr<DecoderBackend>(new FfmpegVideoDecoder()); });
  struct ResetFactory {
    ~ResetFactory() { ResetDecoderFactoryForTest(); }
  } resetFactory;
  const int64_t t = 200'000;
  {
    compose::OutputRequest keep;
    keep.range = compose::DynamicRange::KeepHdr;
    keep.format = compose::HdrFormat::Hlg;
    Harness h("hdr_hlg10.mp4", false, 0, false, /*realGpu=*/true, false, nullptr, {}, keep);
    h.Open();
    h.Seek(t, 1);
    ASSERT_TRUE(h.PumpUntilFirst(t, 3000)) << h.r->readouts().openError;
    {
      std::lock_guard<std::mutex> l(h.mu);
      ASSERT_TRUE(h.failures.empty()) << h.failures[0].errorMessage;
    }
    {
      std::lock_guard<std::mutex> l(h.view->mu);
      EXPECT_GE(h.view->frames, 1);
    }
    const CompositorReadouts ro = h.r->readouts();
    EXPECT_EQ(ro.dynamicRange, "hlg");
    // The canvas is not RGBA8: a capture (an 8-bit comparison) is refused.
    CompositorRenderer::Capture cap;
    const Status cs = h.r->CaptureLast(&cap, 3'000'000);
    EXPECT_EQ(cs.errorCode, kErrPreviewInvalidState);
    EXPECT_NE(cs.errorMessage.find("dynamicRange 'sdr'"), std::string::npos) << cs.errorMessage;
    h.r->Close();
  }
  // SDR (default): the preview's picture is the export's tone-mapped frame.
  Harness h("hdr_hlg10.mp4", false, 0, false, /*realGpu=*/true);
  h.Open();
  h.Seek(t, 1);
  ASSERT_TRUE(h.PumpUntilFirst(t, 3000));
  EXPECT_EQ(h.r->readouts().dynamicRange, "sdr");
  CompositorRenderer::Capture cap;
  ASSERT_TRUE(h.r->CaptureLast(&cap, 3'000'000).ok);
  h.r->Close();
  VideoExportOptions opts;
  std::string img;
  ASSERT_TRUE(RenderGpuExportStill(h.entry->id(), t, opts, &img).ok);
  auto& reg = sherpa_onnx::image::ImageRegistry::Instance();
  sherpa_onnx::image::ImageFrameInfo info;
  ASSERT_TRUE(reg.GetFrameInfo(img, 0, info));
  EXPECT_EQ(cap.frameIndex, info.sourceFrameIndex);
  int w = 0, hh = 0;
  const uint8_t* rgb = reg.GetFrameRgbPtr(img, 0, &w, &hh);
  ASSERT_NE(rgb, nullptr);
  ASSERT_EQ(w, cap.width);
  ASSERT_EQ(hh, cap.height);
  int maxErr = 0;
  for (int i = 0; i < w * hh; ++i) {
    for (int k = 0; k < 3; ++k) {
      maxErr = std::max(maxErr, std::abs(static_cast<int>(cap.rgba[i * 4 + k]) - rgb[i * 3 + k]));
    }
  }
  EXPECT_LE(maxErr, 1);
  reg.Release(img);
}

// The player asks its compositor for HDR only with keepHdr, an HDR clip and a
// platform whose caps say the display and the surface can show it.
TEST(PreviewCompositorHdr, ThePlayerRequestsHdrOnlyWhereTheCapsAllowIt) {
  if (!std::ifstream(Fixture("hdr_hlg10.mp4")).good()) GTEST_SKIP();
  auto opened = VideoRegistry::Instance().CreateOfflineFromFile(Fixture("hdr_hlg10.mp4"));
  ASSERT_TRUE(opened.ok()) << opened.status.errorMessage;
  struct ResetCaps {
    ~ResetCaps() { SetPreviewHdrCapsProvider(nullptr); }
  } resetCaps;
  PreviewPlayerOptions opts;
  opts.audioDecision = AudioDecision::Absent;
  opts.keepHdr = true;
  {
    PreviewPlayer p("vprev_e25_nocaps", opened.value, opts);
    const auto b = p.compositorBase();
    EXPECT_EQ(b.outputRequest.range, compose::DynamicRange::Sdr);
    EXPECT_EQ(b.surfaceTransfer, 1);
    EXPECT_FALSE(b.dynamicRangeReason.empty());
  }
  SetPreviewHdrCapsProvider([] {
    PreviewHdrCaps c;
    c.displayHdr = c.hlgSurface = c.pqSurface = true;
    return c;
  });
  {
    PreviewPlayer p("vprev_e25_caps", opened.value, opts);
    const auto b = p.compositorBase();
    EXPECT_EQ(b.outputRequest.range, compose::DynamicRange::KeepHdr);
    EXPECT_EQ(b.outputRequest.format, compose::HdrFormat::Hlg);
    EXPECT_EQ(b.surfaceTransfer, 18);
    EXPECT_EQ(p.DynamicRange().resolved, "hlg");
  }
  opts.keepHdr = false;
  {
    PreviewPlayer p("vprev_e25_sdr", opened.value, opts);
    EXPECT_EQ(p.compositorBase().outputRequest.range, compose::DynamicRange::Sdr);
  }
  VideoRegistry::Instance().Release(opened.value->id());
}

// The parity gate of G6: what the preview shows at time t is the export's
// frame at t. The preview seeks exactly to t (paused), shows its first frame,
// and its canvas is read back; `exportVideoFrame` renders the still at t. The
// same source frame (hard gate), then the same pixels within tolerance.
TEST(PreviewCompositorParity, PreviewFrameAtTIsTheExportFrameAtT) {
  if (!compose::HasGpuExportPlatform()) GTEST_SKIP() << "no GPU platform";
  // Real decoders for real clips (FFmpeg through the upload, both sides).
  RegisterBundledVideoSwDecoders();
  RegisterDecoderFactory(
      []() { return std::unique_ptr<DecoderBackend>(new FfmpegVideoDecoder()); });
  struct ResetFactory {
    ~ResetFactory() { ResetDecoderFactoryForTest(); }
  } resetFactory;
  struct Case {
    const char* clip;
    int64_t tUs;
  };
  // Plain, B-frames mid-GOP, a time between two frames, rotated 90 degrees, HEVC.
  for (const Case c : {Case{"mkv_h264_bf_3s.mkv", 0}, Case{"mkv_h264_bf_3s.mkv", 1'250'000},
                       Case{"mkv_h264_bf_3s.mkv", 2'016'000}, Case{"h264_rot90.mp4", 250'000},
                       Case{"hevc_basic.mp4", 400'000}}) {
    SCOPED_TRACE(std::string(c.clip) + " t=" + std::to_string(c.tUs));
    Harness h(c.clip, false, 0, false, /*realGpu=*/true);
    h.Open();
    h.Seek(c.tUs, 1);
    // A paused exact seek: the clock at the target until the first frame shows.
    ASSERT_TRUE(h.PumpUntilFirst(c.tUs, 3000));
    CompositorRenderer::Capture cap;
    {
      Status cs = h.r->CaptureLast(&cap, 3'000'000);
      ASSERT_TRUE(cs.ok) << cs.errorMessage << " / " << h.r->readouts().openError << " / failures " << h.failures.size()
                         << (h.failures.empty() ? "" : " " + h.failures[0].errorMessage);
    }
    const std::string path = h.r->readouts().decodePath;
    // The preview's decoder slot goes back first (one software decoder at a time here).
    h.r->Close();

    VideoExportOptions opts;
    std::string img;
    Status st = RenderGpuExportStill(h.entry->id(), c.tUs, opts, &img);
    ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
    auto& reg = sherpa_onnx::image::ImageRegistry::Instance();
    sherpa_onnx::image::ImageFrameInfo info;
    ASSERT_TRUE(reg.GetFrameInfo(img, 0, info));
    // Frame identity: the same source frame.
    EXPECT_EQ(cap.frameIndex, info.sourceFrameIndex);
    int w = 0, hh = 0;
    const uint8_t* rgb = reg.GetFrameRgbPtr(img, 0, &w, &hh);
    ASSERT_NE(rgb, nullptr);
    ASSERT_EQ(w, cap.width);
    ASSERT_EQ(hh, cap.height);
    double se = 0;
    int maxErr = 0;
    for (size_t i = 0, n = static_cast<size_t>(w) * hh; i < n; ++i) {
      for (int k = 0; k < 3; ++k) {
        const int d = std::abs(int(cap.rgba[i * 4 + k]) - int(rgb[i * 3 + k]));
        maxErr = std::max(maxErr, d);
        se += double(d) * d;
      }
    }
    const double mse = se / (static_cast<double>(w) * hh * 3);
    const double psnr = mse <= 0 ? 99.0 : 10 * std::log10(255.0 * 255.0 / mse);
    EXPECT_LE(maxErr, 1);
    EXPECT_GE(psnr, 50.0);
    std::printf("parity %s t=%lld frame %lld/%lld psnr %.2f max %d (%s)\n", c.clip,
                static_cast<long long>(c.tUs), static_cast<long long>(cap.frameIndex),
                static_cast<long long>(info.sourceFrameIndex), psnr, maxErr,
                path.c_str());
    reg.Release(img);
  }
}

// A plain clip frame goes to the view in one pass (Y and CbCr planes straight
// onto the view): the view shows the pixels the three passes show, and a
// capture still reads the canvas, drawn on demand from the frame kept for it.
TEST(PreviewCompositorParity, AOnePassViewIsTheCanvasShownAsItIs) {
  if (!compose::HasGpuExportPlatform()) GTEST_SKIP() << "no GPU platform";
  RegisterBundledVideoSwDecoders();
  RegisterDecoderFactory(
      []() { return std::unique_ptr<DecoderBackend>(new FfmpegVideoDecoder()); });
  struct ResetFactory {
    ~ResetFactory() { ResetDecoderFactoryForTest(); }
  } resetFactory;
  // RGBA8, and BGRA8 as the iOS layer of an SDR picture has it.
  for (const auto& [tUs, format] :
       {std::pair{int64_t{0}, compose::TextureFormat::Rgba8},
        std::pair{int64_t{1'250'000}, compose::TextureFormat::Rgba8},
        std::pair{int64_t{1'250'000}, compose::TextureFormat::Bgra8}}) {
    SCOPED_TRACE("t=" + std::to_string(tUs) +
                 (format == compose::TextureFormat::Bgra8 ? " bgra8" : " rgba8"));
    Harness h("mkv_h264_bf_3s.mkv", false, 0, false, /*realGpu=*/true);
    const auto& track = h.entry->packets()->track();
    // The view at the canvas size: the three passes end in a 1:1 copy.
    h.view->width = track.codedWidth;
    h.view->height = track.codedHeight;
    h.view->readView = true;
    h.view->viewFormat = format;
    h.Open();
    h.Seek(tUs, 1);
    ASSERT_TRUE(h.PumpUntilFirst(tUs, 3000));
    CompositorRenderer::Capture cap;
    {
      Status cs = h.r->CaptureLast(&cap, 3'000'000);
      ASSERT_TRUE(cs.ok) << cs.errorMessage;
    }
    h.r->Close();
    std::vector<uint8_t> view;
    {
      std::lock_guard<std::mutex> l(h.view->mu);
      view = h.view->lastView;
    }
    ASSERT_EQ(cap.width, h.view->width);
    ASSERT_EQ(cap.height, h.view->height);
    ASSERT_EQ(view.size(), cap.rgba.size());
    int maxErr = 0;
    const bool bgra = format == compose::TextureFormat::Bgra8;
    for (size_t i = 0; i < view.size(); ++i) {
      if (i % 4 == 3) continue;
      // BGRA8 reads back as B, G, R, A.
      const size_t c = bgra && i % 4 != 1 ? (i % 4 == 0 ? i + 2 : i - 2) : i;
      maxErr = std::max(maxErr, std::abs(int(view[c]) - int(cap.rgba[i])));
    }
    EXPECT_EQ(maxErr, 0) << "the one-pass view differs from the canvas";
  }
}

// E23: a framed preview is the framed export. Every canvas preset, fit and
// background on the rotated fixtures (0 / 90 / 180 / 270): the preview's
// canvas has the export's size and the same pixels.
TEST(PreviewCompositorParity, FramedPreviewFrameIsTheFramedExportFrame) {
  if (!compose::HasGpuExportPlatform()) GTEST_SKIP() << "no GPU platform";
  RegisterBundledVideoSwDecoders();
  RegisterDecoderFactory(
      []() { return std::unique_ptr<DecoderBackend>(new FfmpegVideoDecoder()); });
  struct ResetFactory {
    ~ResetFactory() { ResetDecoderFactoryForTest(); }
  } resetFactory;
  struct Canvas {
    int w, h;
  };
  int cases = 0;
  for (int rot : {0, 90, 180, 270}) {
    const std::string clip = "h264_rot" + std::to_string(rot) + "_wide.mp4";
    for (const Canvas c : {Canvas{1080, 1920}, Canvas{1080, 1080}, Canvas{1080, 1350},
                           Canvas{1920, 1080}}) {
      for (int variant = 0; variant < 3; ++variant) {
        // 0: fill; 1: fit on a colour; 2: fit on a blur, zoomed in.
        const double fit = variant == 0 ? 1 : 2;
        const double bg = variant == 2 ? 1 : 2;
        compose::FramingWire framing;
        framing.numbers = {double(c.w), double(c.h), bg, variant == 2 ? 24.0 : 0.0, fit, 0.4, 0.6,
                           variant == 2 ? 1.5 : 1.0, variant == 2 ? 1.0 : 0.0};
        // X-16: the colour crosses as the caller's string (#e64d1a = 230, 77, 26).
        framing.canvasColor = variant == 2 ? "" : "#e64d1a";
        SCOPED_TRACE(clip + " " + std::to_string(c.w) + "x" + std::to_string(c.h) + " variant " +
                     std::to_string(variant));
        Harness h(clip.c_str(), false, 0, false, /*realGpu=*/true, false, nullptr, framing);
        h.Open();
        constexpr int64_t kT = 200'000;
        h.Seek(kT, 1);
        ASSERT_TRUE(h.PumpUntilFirst(kT, 3000));
        CompositorRenderer::Capture cap;
        Status cs = h.r->CaptureLast(&cap, 3'000'000);
        ASSERT_TRUE(cs.ok) << cs.errorMessage;
        h.r->Close();

        // The preview's canvas is the export's canvas (maxSide 0: the preview's size).
        VideoExportOptions opts;
        opts.framing = framing;
        int ew = 0;
        int eh = 0;
        ASSERT_TRUE(ComputeExportOutputSize(h.entry->id(), 0, framing, &ew, &eh).ok);
        EXPECT_EQ(cap.width, ew);
        EXPECT_EQ(cap.height, eh);
        EXPECT_EQ(ew, c.w & ~1);
        EXPECT_EQ(eh, c.h & ~1);
        std::string img;
        Status st = RenderGpuExportStill(h.entry->id(), kT, opts, &img);
        ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
        auto& reg = sherpa_onnx::image::ImageRegistry::Instance();
        sherpa_onnx::image::ImageFrameInfo info;
        ASSERT_TRUE(reg.GetFrameInfo(img, 0, info));
        EXPECT_EQ(cap.frameIndex, info.sourceFrameIndex);
        int w = 0, hh = 0;
        const uint8_t* rgb = reg.GetFrameRgbPtr(img, 0, &w, &hh);
        ASSERT_NE(rgb, nullptr);
        ASSERT_EQ(w, cap.width);
        ASSERT_EQ(hh, cap.height);
        int maxErr = 0;
        for (size_t i = 0, n = static_cast<size_t>(w) * hh; i < n; ++i) {
          for (int k = 0; k < 3; ++k) {
            maxErr = std::max(maxErr, std::abs(int(cap.rgba[i * 4 + k]) - int(rgb[i * 3 + k])));
          }
        }
        EXPECT_LE(maxErr, 1);
        if (variant == 1) {
          // Fit on a colour: the corner is a bar of the canvas colour, in the
          // preview and in the still.
          const int want[3] = {0xe6, 0x4d, 0x1a};
          for (int k = 0; k < 3; ++k) {
            EXPECT_NEAR(cap.rgba[k], want[k], 3) << "preview corner channel " << k;
            EXPECT_NEAR(rgb[k], want[k], 3) << "still corner channel " << k;
          }
        }
        reg.Release(img);
        ++cases;
      }
    }
  }
  EXPECT_EQ(cases, 48);
}
#endif

// --- E5: the preview of a composition ---------------------------------------------
//
// Segments, blanks and seams on the output timeline: the compositor decodes the
// export's frame sequence (a DecodeAhead over the plan), shows every output frame
// in order, blanks included, and the player's seeks, steps and loop work in output
// time. Over the recording GPU device and the real FFmpeg decoder.

namespace {

ExportRange Seg(int64_t fromUs, int64_t toUs) {
  ExportRange r;
  r.fromUs = fromUs;
  r.toUs = toUs;
  return r;
}

ExportRange Gap(int64_t us) { return ExportRange::Blank(us); }

std::shared_ptr<PreviewCompositionSpec> MakeSpec(std::vector<ExportRange> segments) {
  auto s = std::make_shared<PreviewCompositionSpec>();
  s->segments = std::move(segments);
  return s;
}

/** The output frames' times of a composition, from frame `first`. */
std::vector<int64_t> OutputTimes(const compose::Composition& c, int64_t first = 0) {
  std::vector<int64_t> v;
  for (int64_t k = first; k < c.frameCount(); ++k) {
    compose::OutputFrame f;
    EXPECT_TRUE(c.FrameAt(k, &f).ok);
    v.push_back(f.outPtsUs);
  }
  return v;
}

/** Drives a sequence like the player's pump: drain against a clock `speed` times slower than real time. */
template <class H>
void PumpSequence(H& h, int64_t startUs, int speed, int64_t forMs) {
  const int64_t t0 = SteadyNowNs();
  const int64_t end = t0 + forMs * 1'000'000;
  while (SteadyNowNs() < end) {
    const int64_t now = SteadyNowNs();
    h.r->Drain(startUs + (now - t0) / 1000 / speed, now, 16'666'667);
    {
      std::lock_guard<std::mutex> l(h.mu);
      if (h.eos > 0 || !h.failures.empty()) return;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
}

}  // namespace

// Segments with a backwards (non-contiguous) seam and a blank: every output
// frame is shown once, in output order, at its output time.
TEST(PreviewComposition, ShowsEverySegmentFrameAndBlankFrameInOutputOrder) {
  auto spec = MakeSpec({Seg(500'000, 700'000), Gap(200'000), Seg(2'000'000, 2'200'000),
                        Seg(1'000'000, 1'200'000)});
  Harness h("mkv_h264_bf_3s.mkv", false, 0, false, false, false, spec);
  auto timing = BuildPreviewTiming(*h.entry, *spec);
  ASSERT_TRUE(timing.ok()) << timing.status.errorMessage;
  const std::vector<int64_t> expected = OutputTimes(timing.value);
  ASSERT_EQ(expected.size(), 24u);  // 6 + 6 + 6 + 6 frames at 30 fps
  EXPECT_EQ(timing.value.durationUs(), 800'000);
  h.Open();
  ASSERT_TRUE(h.r->IsSequenceRenderer());
  ASSERT_TRUE(h.r->StartSequence(0, 1, false).ok);
  PumpSequence(h, 0, 4, 12'000);
  h.r->Close();
  std::lock_guard<std::mutex> l(h.mu);
  ASSERT_TRUE(h.failures.empty()) << h.failures[0].errorMessage;
  EXPECT_EQ(h.eos, 1);
  EXPECT_EQ(h.shown, expected);
  const CompositorReadouts ro = h.r->readouts();
  EXPECT_EQ(ro.dropped, 0);
  EXPECT_EQ(ro.presented, 24);
  EXPECT_EQ(h.firstPts, 0);
}

// A seek into a blank, into the middle of a later segment (with the frames
// before it decoded and never shown) and past the end.
TEST(PreviewComposition, SeeksOnTheOutputTimelineIntoBlanksSegmentsAndPastTheEnd) {
  auto spec = MakeSpec({Seg(500'000, 700'000), Gap(200'000), Seg(2'000'000, 2'200'000)});
  Harness h("mkv_h264_bf_3s.mkv", false, 0, false, false, false, spec);
  auto timing = BuildPreviewTiming(*h.entry, *spec);
  ASSERT_TRUE(timing.ok());
  const compose::Composition& c = timing.value;
  h.Open();
  struct Case {
    int64_t t;
    uint64_t gen;
  };
  // The frame nearest to t first, the rest in order to the end.
  for (const Case& cs : {Case{300'000, 1}, Case{500'000, 2}, Case{15'000'000, 3}, Case{0, 4}}) {
    compose::OutputFrame first;
    ASSERT_TRUE(c.FrameNear(cs.t, &first).ok);
    const std::vector<int64_t> expected = OutputTimes(c, first.index);
    {
      std::lock_guard<std::mutex> l(h.mu);
      h.shown.clear();
      h.firstPts = -1;
      h.eos = 0;
    }
    h.r->Flush(cs.gen);
    ASSERT_TRUE(h.r->StartSequence(cs.t, cs.gen, false).ok);
    PumpSequence(h, first.outPtsUs, 4, 8'000);
    std::lock_guard<std::mutex> l(h.mu);
    ASSERT_TRUE(h.failures.empty()) << h.failures[0].errorMessage;
    EXPECT_EQ(h.eos, 1) << "seek to " << cs.t;
    EXPECT_EQ(h.firstPts, first.outPtsUs) << "seek to " << cs.t;
    EXPECT_EQ(h.shown, expected) << "seek to " << cs.t;
  }
  EXPECT_EQ(h.r->readouts().dropped, 0);
}

// A composition of blanks only needs no decoder frames: the frames are the output grid.
TEST(PreviewComposition, BlanksOnlyPlaysTheOutputGrid) {
  auto spec = MakeSpec({Gap(300'000)});
  Harness h("mkv_h264_bf_3s.mkv", false, 0, false, false, false, spec);
  auto timing = BuildPreviewTiming(*h.entry, *spec);
  ASSERT_TRUE(timing.ok());
  h.Open();
  ASSERT_TRUE(h.r->StartSequence(0, 1, false).ok);
  PumpSequence(h, 0, 4, 6'000);
  h.r->Close();
  std::lock_guard<std::mutex> l(h.mu);
  ASSERT_TRUE(h.failures.empty());
  EXPECT_EQ(h.eos, 1);
  EXPECT_EQ(h.shown, OutputTimes(timing.value));
}

// `updateComposition`: the same frames with other overlays are not a timing
// change; other segments are, and the picture then restarts at the new frames.
TEST(PreviewComposition, UpdateReportsWhetherTheFramesChanged) {
  auto spec = MakeSpec({Seg(500'000, 700'000), Gap(200'000)});
  Harness h("mkv_h264_bf_3s.mkv", false, 0, false, false, false, spec);
  h.Open();
  bool changed = true;
  ASSERT_TRUE(h.r->UpdateComposition(MakeSpec({Seg(500'000, 700'000), Gap(200'000)}), &changed).ok);
  EXPECT_FALSE(changed);
  ASSERT_TRUE(h.r->UpdateComposition(MakeSpec({Seg(500'000, 700'000), Gap(300'000)}), &changed).ok);
  EXPECT_TRUE(changed);
  ASSERT_TRUE(h.r->UpdateComposition(MakeSpec({Seg(600'000, 800'000), Gap(300'000)}), &changed).ok);
  EXPECT_TRUE(changed);
  // A soft restart on the new frames: shown from the clock's position, in order.
  auto now = BuildPreviewTiming(*h.entry, *MakeSpec({Seg(600'000, 800'000), Gap(300'000)}));
  ASSERT_TRUE(now.ok());
  ASSERT_TRUE(h.r->StartSequence(0, 5, false).ok);
  PumpSequence(h, 0, 4, 8'000);
  h.r->Close();
  std::lock_guard<std::mutex> l(h.mu);
  ASSERT_TRUE(h.failures.empty());
  EXPECT_EQ(h.shown, OutputTimes(now.value));
}

// The player on a composition: the duration, seeks and steps are on the output
// timeline (a seek past the end clamps to it; stepping crosses the blank).
TEST(PreviewPlayerComposition, DurationSeeksAndStepsAreOnTheOutputTimeline) {
  if (!compose::HasGpuExportPlatform()) GTEST_SKIP() << "no GPU platform on this host";
  auto opened = VideoRegistry::Instance().CreateOfflineFromFile(Fixture("mkv_h264_bf_3s.mkv"));
  ASSERT_TRUE(opened.ok());
  PreviewPlayerOptions popts;
  popts.audioDecision = AudioDecision::Absent;
  popts.controller.audioOff = true;
  auto player = PreviewRegistry::Instance().Create(opened.value, popts);
  PreviewInput prep;
  prep.kind = PreviewInputKind::Prepare;
  player->Post(prep, 0);
  PreviewInput prepared;
  prepared.kind = PreviewInputKind::Prepared;
  player->Post(prepared, 0);
  auto spec = MakeSpec({Seg(500'000, 700'000), Gap(200'000), Seg(2'000'000, 2'200'000)});
  spec->audio = CompositionAudio::None;
  ASSERT_TRUE(player->SetComposition(spec).ok);
  EXPECT_EQ(player->compositionDurationUs(), 600'000);
  EXPECT_EQ(player->state().seekableEndUs, 600'000);
  EXPECT_NE(player->SnapshotJson().find("\"durationUs\":600000"), std::string::npos);
  // Past the end: clamped to the output length.
  PreviewInput seek;
  seek.kind = PreviewInputKind::Seek;
  seek.tUs = 9'000'000;
  auto r = player->Post(seek, 0);
  ASSERT_TRUE(r.status.ok);
  EXPECT_EQ(player->state().positionUs, 600'000);
  // Steps over output frames: from frame 5 (the last of the first segment) the
  // next frame is the blank's first (200 ms), then back.
  auto timing = BuildPreviewTiming(*opened.value, *spec);
  ASSERT_TRUE(timing.ok());
  compose::OutputFrame f5, f6;
  ASSERT_TRUE(timing.value.FrameAt(5, &f5).ok);
  ASSERT_TRUE(timing.value.FrameAt(6, &f6).ok);
  EXPECT_TRUE(f6.blank);
  EXPECT_EQ(f6.outPtsUs, 200'000);
  seek.tUs = f5.outPtsUs;
  player->Post(seek, 0);
  PreviewInput step;
  step.kind = PreviewInputKind::StepFrame;
  step.stepDir = 1;
  player->Post(step, player->state().positionUs);
  EXPECT_EQ(player->state().positionUs, f6.outPtsUs);
  step.stepDir = -1;
  player->Post(step, player->state().positionUs);
  EXPECT_EQ(player->state().positionUs, f5.outPtsUs);
  // Before the first frame there is nothing to step to.
  seek.tUs = 0;
  player->Post(seek, 0);
  const int64_t at = player->state().positionUs;
  player->Post(step, at);
  EXPECT_EQ(player->state().positionUs, at);
  PreviewRegistry::Instance().Release(player->id());
  VideoRegistry::Instance().Release(opened.value->id());
}

// The snapshot and the events carry timeline values in microseconds: the
// position, duration and seekable range of the snapshot, the position of
// stateChanged / progress, and a clamped seek's requested and actual times.
TEST(PreviewPlayerComposition, TheSnapshotAndTheEventsCarryMicroseconds) {
  if (!compose::HasGpuExportPlatform()) GTEST_SKIP() << "no GPU platform on this host";
  auto opened = VideoRegistry::Instance().CreateOfflineFromFile(Fixture("mkv_h264_bf_3s.mkv"));
  ASSERT_TRUE(opened.ok());
  std::mutex mu;
  std::vector<std::pair<std::string, std::string>> events;
  PreviewRegistry::Instance().SetEventSink(
      [&](const std::string& type, const std::string&, const std::string& json) {
        std::lock_guard<std::mutex> l(mu);
        events.emplace_back(type, json);
      });
  PreviewPlayerOptions popts;
  popts.audioDecision = AudioDecision::Absent;
  popts.controller.audioOff = true;
  auto player = PreviewRegistry::Instance().Create(opened.value, popts);
  player->Post({PreviewInputKind::Prepare}, 0);
  player->Post({PreviewInputKind::Prepared}, 0);
  auto spec = MakeSpec({Seg(500'000, 700'000), Gap(200'000), Seg(2'000'000, 2'200'000)});
  spec->audio = CompositionAudio::None;
  ASSERT_TRUE(player->SetComposition(spec).ok);
  PreviewInput seek;
  seek.kind = PreviewInputKind::Seek;
  seek.tUs = 450'000;
  ASSERT_TRUE(player->Post(seek, 0).status.ok);
  const std::string snap = player->SnapshotJson();
  EXPECT_NE(snap.find("\"positionUs\":450000"), std::string::npos) << snap;
  EXPECT_NE(snap.find("\"durationUs\":600000"), std::string::npos) << snap;
  EXPECT_NE(snap.find("\"seekableRange\":{\"startUs\":0,\"endUs\":600000}"), std::string::npos)
      << snap;
  EXPECT_NE(snap.find("\"liveEdgeUs\":null"), std::string::npos) << snap;
  EXPECT_NE(snap.find("\"composition\":{\"durationUs\":600000"), std::string::npos) << snap;
  for (const char* old : {"positionMs", "durationMs", "startMs", "endMs", "liveEdgeMs"}) {
    EXPECT_EQ(snap.find(old), std::string::npos) << old << " in " << snap;
  }
  // A seek past the end is clamped to the output length.
  seek.tUs = 9'000'000;
  ASSERT_TRUE(player->Post(seek, 0).status.ok);
  PreviewRegistry::Instance().SetEventSink(nullptr);
  bool sawProgress = false;
  bool sawState = false;
  bool sawClamp = false;
  {
    std::lock_guard<std::mutex> l(mu);
    for (const auto& [type, json] : events) {
      for (const char* old : {"positionMs", "requestedMs", "actualMs", "startMs", "liveEdgeMs"}) {
        EXPECT_EQ(json.find(old), std::string::npos) << type << ": " << json;
      }
      if (type == "progress" && json.find("\"positionUs\":450000") != std::string::npos &&
          json.find("\"seekableRange\":{\"startUs\":0,\"endUs\":600000}") != std::string::npos) {
        sawProgress = true;
      }
      if (type == "stateChanged" && json.find("\"positionUs\":") != std::string::npos) {
        sawState = true;
      }
      if (type == "seekClamped" && json.find("\"requestedUs\":9000000") != std::string::npos &&
          json.find("\"actualUs\":600000") != std::string::npos) {
        sawClamp = true;
      }
    }
  }
  EXPECT_TRUE(sawProgress);
  EXPECT_TRUE(sawState);
  EXPECT_TRUE(sawClamp);
  PreviewRegistry::Instance().Release(player->id());
  VideoRegistry::Instance().Release(opened.value->id());
}

// A step goes from the frame shown at the position (paused past a frame's
// middle, that is still the frame that started before it), not from the
// nearest frame: a step forward skipped a frame, a step back did not move.
TEST(PreviewPlayerComposition, AStepFromThePositionInsideAFrameGoesToItsNeighbour) {
  if (!compose::HasGpuExportPlatform()) GTEST_SKIP() << "no GPU platform on this host";
  auto opened = VideoRegistry::Instance().CreateOfflineFromFile(Fixture("mkv_h264_bf_3s.mkv"));
  ASSERT_TRUE(opened.ok());
  PreviewPlayerOptions popts;
  popts.audioDecision = AudioDecision::Absent;
  popts.controller.audioOff = true;
  auto player = PreviewRegistry::Instance().Create(opened.value, popts);
  player->Post({PreviewInputKind::Prepare}, 0);
  player->Post({PreviewInputKind::Prepared}, 0);
  auto spec = MakeSpec({Seg(500'000, 900'000)});
  spec->audio = CompositionAudio::None;
  ASSERT_TRUE(player->SetComposition(spec).ok);
  auto timing = BuildPreviewTiming(*opened.value, *spec);
  ASSERT_TRUE(timing.ok());
  compose::OutputFrame f2, f3, f4;
  ASSERT_TRUE(timing.value.FrameAt(2, &f2).ok);
  ASSERT_TRUE(timing.value.FrameAt(3, &f3).ok);
  ASSERT_TRUE(timing.value.FrameAt(4, &f4).ok);
  const int64_t inside3 = f3.outPtsUs + (f4.outPtsUs - f3.outPtsUs) * 6 / 10;
  PreviewInput step;
  step.kind = PreviewInputKind::StepFrame;
  step.stepDir = 1;
  player->Post(step, inside3);
  EXPECT_EQ(player->state().positionUs, f4.outPtsUs) << "forward from inside frame 3";
  step.stepDir = -1;
  player->Post(step, inside3);
  EXPECT_EQ(player->state().positionUs, f2.outPtsUs) << "back from inside frame 3";
  PreviewRegistry::Instance().Release(player->id());
  VideoRegistry::Instance().Release(opened.value->id());
}

// A composition cannot go to the platform renderer: the Auto rule, the explicit
// request and the hand-overs all end in the compositor (or an error).
TEST(RendererChoice, AnHdrOrLogClipStaysOnTheCompositor) {
  // E25: only the compositor tone maps; the platform renderers would show the
  // HDR signal as SDR (the A03 decodes Main10 with FFmpeg, the upload path).
  EXPECT_TRUE(AutoKeepsCompositor(false, false, true));
  EXPECT_TRUE(AutoKeepsCompositor(true, false, false));
  EXPECT_TRUE(AutoKeepsCompositor(false, true, false));
  EXPECT_FALSE(AutoKeepsCompositor(false, false, false));
  if (!std::ifstream("test/fixtures/videobuffer/hdr_hlg10.mp4").good()) GTEST_SKIP();
  auto opened = VideoRegistry::Instance().CreateOfflineFromFile("test/fixtures/videobuffer/hdr_hlg10.mp4");
  ASSERT_TRUE(opened.ok()) << opened.status.errorMessage;
  const VideoTrackInfo& t = opened.value->packets()->track();
  EXPECT_TRUE(compose::IsHdrSource(compose::SourceColorForTrack(t, t.range)));
  VideoRegistry::Instance().Release(opened.value->id());
}

TEST(RendererChoice, ACompositionIsAlwaysTheCompositor) {
  for (RendererMode req : {RendererMode::Auto, RendererMode::Compositor, RendererMode::Platform}) {
    EXPECT_EQ(ResolveRendererMode(req, true, false, true), RendererMode::Compositor);
  }
  // Without a GPU nothing composites: the player reports an error instead.
  EXPECT_EQ(ResolveRendererMode(RendererMode::Auto, false, false, true), RendererMode::Platform);
}

// --- E5 / S1: the sound's time over a long run ---------------------------------------
//
// The audio feeder's block times (what the platform output is given with every
// write) must stay on the frame count however the blocks are cut: adding each
// block's truncated length lost up to a microsecond per block, 62 ppm at 512
// frames and 48 kHz, which is 37 ms after ten minutes of playback.

namespace {

/** A mixer-like provider: frame i holds the value i (exact in a float up to 2^24, wrapped). */
class CountingProvider : public IPcmProvider {
 public:
  explicit CountingProvider(int64_t totalFrames = -1, int rate = 48000)
      : total_(totalFrames), rate_(rate) {}
  int sampleRate() const override { return rate_; }
  int channels() const override { return 2; }
  void Seek(int64_t tUs) override { next_ = tUs * rate_ / 1000000; }
  int Render(float* out, int frames, int64_t* ptsUs) override {
    if (ptsUs) *ptsUs = next_ * 1000000LL / rate_;
    int n = frames;
    if (total_ >= 0) n = static_cast<int>(std::max<int64_t>(0, std::min<int64_t>(frames, total_ - next_)));
    for (int i = 0; i < n; ++i) {
      const float v = static_cast<float>((next_ + i) & 0xFFFFFF);
      out[i * 2] = v;
      out[i * 2 + 1] = -v;
    }
    next_ += n;
    return n;
  }

 private:
  int64_t total_;
  int rate_;
  int64_t next_ = 0;
};

/** An output that takes the writes in odd sizes (as a real one does) and notes their times. */
class RecordingOutput : public IAudioRenderer {
 public:
  Status Open(int, int) override { return Status::Ok(); }
  void Start() override {}
  void Pause() override {}
  void Flush(uint64_t) override {}
  void SetVolume(float) override {}
  int64_t queuedFrames() const override { return 0; }
  int Write(const float* data, int frames, int64_t ptsUs) override {
    const int n = std::min(frames, take_);
    take_ = take_ == 211 ? 509 : (take_ == 509 ? 128 : 211);  // partial, unequal writes
    for (int i = 0; i < n; ++i) {
      samples_.push_back(data[i * 2]);
    }
    if (n > 0) {
      const int64_t expected = written_ * 1000000LL / 48000;
      maxErrUs_ = std::max<int64_t>(maxErrUs_, std::abs(ptsUs - expected));
    }
    written_ += n;
    return n;
  }
  void Close() override {}

  int64_t written_ = 0;
  int64_t maxErrUs_ = 0;
  std::vector<float> samples_;

 private:
  int take_ = 211;
};

}  // namespace

TEST(AudioFeederDrift, BlockTimesStayOnTheFrameCountOverTenMinutes) {
  auto provider = std::make_shared<CountingProvider>();
  RecordingOutput out;
  AudioFeeder feeder(nullptr, &out, provider);
  AudioTrackInfo none;
  ASSERT_TRUE(feeder.Configure(none).ok);
  feeder.Start(0, 1);
  const int64_t total = 600LL * 48000;
  // Ten minutes of audio, streamed (the samples are checked as they arrive).
  int64_t checked = 0;  // index in samples_
  int64_t dropped = 0;  // frames erased from the front
  while (out.written_ < total) {
    feeder.Pump();
    for (; checked < static_cast<int64_t>(out.samples_.size()); ++checked) {
      ASSERT_EQ(out.samples_[checked], static_cast<float>((dropped + checked) & 0xFFFFFF))
          << "frame " << dropped + checked;
    }
    if (out.samples_.size() > 1'000'000) {
      out.samples_.erase(out.samples_.begin(), out.samples_.begin() + 900'000);
      checked -= 900'000;
      dropped += 900'000;
    }
  }
  // Every write's time is its frame count at 48 kHz (well under a microsecond of rounding).
  EXPECT_LE(out.maxErrUs_, 1) << "block times drifted by " << out.maxErrUs_ << " us";
}

TEST(AudioFeederDuration, ASoundIsCutOrPaddedToTheLengthOfThePicture) {
  for (const int64_t providerFrames : {int64_t{30'000}, int64_t{200'000}}) {
    auto provider = std::make_shared<CountingProvider>(providerFrames);
    RecordingOutput out;
    AudioFeeder feeder(nullptr, &out, provider);
    AudioTrackInfo none;
    ASSERT_TRUE(feeder.Configure(none).ok);
    int eos = 0;
    feeder.onEos = [&](uint64_t) { ++eos; };
    feeder.SetDurationUs(2'000'000);  // 96000 frames
    feeder.Start(0, 1);
    for (int i = 0; i < 100000 && eos == 0; ++i) feeder.Pump();
    EXPECT_EQ(eos, 1);
    ASSERT_EQ(out.written_, 96'000) << "provider " << providerFrames;
    // The provider's frames as they are, then silence (a short sound) or nothing more (a long one).
    for (int64_t i = 0; i < out.written_; ++i) {
      const float want = i < providerFrames ? static_cast<float>(i & 0xFFFFFF) : 0.f;
      ASSERT_EQ(out.samples_[static_cast<size_t>(i)], want) << "frame " << i;
    }
    EXPECT_LE(out.maxErrUs_, 1);
  }
}

// No click at a seam: the sound the feeder writes live for a composition (the
// clip's track cut like the picture, a backwards seam and a blank in it) is,
// sample for sample, the offline render of the same plan. A hard cut in the
// content is the export's too; the live path adds nothing to it.
namespace {

/** Keeps every sample written to it (any channel count). */
class PcmCapture : public IAudioRenderer {
 public:
  Status Open(int, int channels) override {
    channels_ = channels;
    return Status::Ok();
  }
  void Start() override {}
  void Pause() override {}
  void Flush(uint64_t) override {}
  void SetVolume(float) override {}
  int64_t queuedFrames() const override { return 0; }
  int Write(const float* data, int frames, int64_t) override {
    const int n = std::min(frames, take_);
    take_ = take_ == 333 ? 480 : 333;
    samples_.insert(samples_.end(), data, data + static_cast<size_t>(n) * channels_);
    return n;
  }
  void Close() override {}
  int channels_ = 2;
  std::vector<float> samples_;

 private:
  int take_ = 333;
};

}  // namespace

TEST(PreviewComposition, TheLiveSoundAcrossSeamsIsTheOfflineRenderOfTheSamePlan) {
  auto opened = VideoRegistry::Instance().CreateOfflineFromFile(Fixture("av_clicks_aac.mp4"));
  ASSERT_TRUE(opened.ok()) << opened.status.errorMessage;
  auto entry = opened.value;
  ASSERT_NE(entry->audioTrack(), nullptr);
  auto spec = MakeSpec({Seg(1'000'000, 1'500'000), Gap(300'000), Seg(200'000, 700'000)});
  auto timing = BuildPreviewTiming(*entry, *spec);
  ASSERT_TRUE(timing.ok()) << timing.status.errorMessage;
  const int rate = entry->audioTrack()->sampleRate;
  const mix::MixPlan plan = mix::TrackMixPlan(timing.value.plan(), entry->id(), rate,
                                              std::clamp(entry->audioTrack()->channels, 1, 2));
  auto created = mix::AudioMixer::Create(plan, "", nullptr);
  ASSERT_TRUE(created.ok()) << created.status.errorMessage;
  auto mixer = created.value;
  const int channels = mixer->channels();
  const int64_t frames = timing.value.durationUs() * rate / 1000000;

  // Live: the feeder cuts it to the picture's length.
  PcmCapture out;
  AudioFeeder feeder(nullptr, &out, mix::bridge::MakePreviewProvider(mixer));
  AudioTrackInfo none;
  ASSERT_TRUE(feeder.Configure(none).ok);
  feeder.SetDurationUs(timing.value.durationUs());
  int eos = 0;
  feeder.onEos = [&](uint64_t) { ++eos; };
  feeder.Start(0, 1);
  for (int i = 0; i < 200000 && eos == 0; ++i) feeder.Pump();
  ASSERT_EQ(eos, 1);
  ASSERT_EQ(static_cast<int64_t>(out.samples_.size()), frames * channels);

  // Offline: the plan rendered in one go.
  std::vector<float> offline(static_cast<size_t>(frames) * channels);
  mix::RenderMix(*mixer->plan(), 0, static_cast<int>(frames), offline.data());
  size_t firstDiff = offline.size();
  for (size_t i = 0; i < offline.size(); ++i) {
    if (out.samples_[i] != offline[i]) {
      firstDiff = i;
      break;
    }
  }
  EXPECT_EQ(firstDiff, offline.size()) << "live and offline differ at frame " << firstDiff / channels;

  // The blank is silent and the pieces are not (so the test would notice an empty plan).
  const int64_t blankFrom = timing.value.plan().pieces[1].outStartUs * rate / 1000000;
  const int64_t blankTo = timing.value.plan().pieces[2].outStartUs * rate / 1000000;
  double inBlank = 0;
  double inPieces = 0;
  for (int64_t f = 0; f < frames; ++f) {
    const double v = std::abs(offline[static_cast<size_t>(f) * channels]);
    (f >= blankFrom && f < blankTo ? inBlank : inPieces) += v;
  }
  EXPECT_EQ(inBlank, 0.0);
  EXPECT_GT(inPieces, 0.0);
  VideoRegistry::Instance().Release(entry->id());
}

// --- S1: the audio master clock against the output over a long run ------------------
//
// A simulated output that starts late (its buffers) and whose sample clock runs
// off the monotonic clock by tens of ppm, reporting `(framePosition, nanoTime)`
// like AudioTrack. The clock the picture is timed from must be what the output
// plays, over ten minutes: within one frame of it at every step.
namespace {

struct SimulatedOutput {
  int rate = 48000;
  /** The output plays its first frame this long after the play command. */
  double startupSec = 0.12;
  /** Its sample clock against the monotonic clock (+ = fast). */
  double ppm = -80;

  int64_t FramesPlayedAt(double sec) const {
    const double t = sec - startupSec;
    return t <= 0 ? 0 : static_cast<int64_t>(t * rate * (1.0 + ppm * 1e-6));
  }
  /** Media time heard at host time `sec` (the segment starts at media 0). */
  double HeardUs(double sec) const {
    return static_cast<double>(FramesPlayedAt(sec)) * 1e6 / rate;
  }
};

/** Largest |clock - heard| over `seconds` of playback, in µs. */
double WorstClockErrorUs(double seconds, const SimulatedOutput& out, double stepSec = 0.005) {
  AudioClockEstimator est;
  est.sampleRate = out.rate;
  est.rate = 1;
  est.ResetSegment(0, 0, 0);
  double worst = 0;
  int64_t clockUs = 0;
  for (double t = stepSec; t < seconds; t += stepSec) {
    const int64_t nowNs = static_cast<int64_t>(t * 1e9);
    const int64_t fp = out.FramesPlayedAt(t);
    // The output reports its position every pump; the mix is written ahead of it.
    est.OnTimestamp(fp, nowNs);
    est.framesWritten = fp + out.rate / 2;
    bool snapped = false;
    clockUs = est.ApplyGuards(est.Media(nowNs), nowNs, &snapped);
    if (t > 1.0) worst = std::max(worst, std::abs(static_cast<double>(clockUs) - out.HeardUs(t)));
  }
  return worst;
}

}  // namespace

// The clock of a composition's preview follows the output's own timestamps, at the
// pump rates the preview runs at (the refactor's `clock_test` covers the clock itself).
TEST(AudioClockDrift, ACompositionClockFollowsTheOutputOverTenMinutes) {
  const SimulatedOutput out;
  const double oneFrameUs = 1e6 / 30;
  EXPECT_LT(WorstClockErrorUs(600, out), oneFrameUs);
  // A pump slower than the 5 ms step must not make it lag.
  EXPECT_LT(WorstClockErrorUs(600, out, 0.008), oneFrameUs);
  EXPECT_LT(WorstClockErrorUs(600, out, 0.007), oneFrameUs);
}


// --- E24: layers in a composition preview -------------------------------------------
//
// Further sources decode in sessions of their own (LayerSources): every output
// frame is shown once with every layer's frame, a 24 fps and a 60 fps layer
// over a 30 fps clip (a frame shown twice is decoded once), late frames
// dropped without losing a layer's frame, and on Apple the preview's picture
// at t is the export's still at t.

namespace {

struct LayerSpec {
  std::shared_ptr<PreviewCompositionSpec> spec;
  std::vector<std::string> ids;
  std::shared_ptr<VideoEntry> main;
};

/** A composition of the dark clip's first second with two video layers (24 and 60 fps). */
LayerSpec MakeLayerSpec(int64_t untilUs = 1'000'000) {
  // The host's decoders are software only: a budget that holds the three.
  compose::DecoderBudget::Instance().ResetForTest();
  compose::DecoderBudget::Instance().SetDevice(8LL << 30, 8);
  compose::DecoderBudget::Instance().SetHardwareCapacity([](const compose::DecodeStream&) {
    compose::HardwareDecodeCapacity c;
    c.present = true;
    c.instances = 8;
    c.fps = 1000;
    return c;
  });
  LayerSpec ls;
  auto& reg = VideoRegistry::Instance();
  auto main = reg.CreateOfflineFromFile("test/fixtures/layers/layer_dark_160x90_30.mp4");
  auto a = reg.CreateOfflineFromFile("test/fixtures/layers/layer_bright_120x90_24.mp4");
  auto b = reg.CreateOfflineFromFile("test/fixtures/layers/layer_mid_96x96_60.mp4");
  EXPECT_TRUE(main.ok() && a.ok() && b.ok());
  ls.main = main.value;
  ls.ids = {main.value->id(), a.value->id(), b.value->id()};
  ls.spec = std::make_shared<PreviewCompositionSpec>();
  ls.spec->segments = {Seg(0, untilUs)};
  ls.spec->audio = CompositionAudio::None;
  ls.spec->compositionJson =
      "{\"sources\":[{\"video\":\"" + a.value->id() + "\"},{\"video\":\"" + b.value->id() +
      "\"}],\"layers\":[{\"source\":1,\"fromUs\":0,\"toUs\":" + std::to_string(untilUs) +
      ",\"cx\":0.7,\"cy\":0.3,\"w\":0.4,\"shape\":\"circle\",\"border\":{\"width\":0.02,"
      "\"color\":\"#ff0000\"}},{\"source\":2,\"fromUs\":100000,\"toUs\":" +
      std::to_string(untilUs) + ",\"cx\":0.3,\"cy\":0.6,\"w\":0.3,\"rotation\":15,\"opacity\":0.7}]}";
  auto loaded = std::make_shared<LoadedComposition>();
  Status st = LoadComposition(ls.spec->compositionJson, ls.main, ls.main->id(), loaded.get());
  EXPECT_TRUE(st.ok) << st.errorMessage;
  ls.spec->loaded = loaded;
  return ls;
}

void ReleaseLayerSpec(LayerSpec* ls) {
  for (const auto& id : ls->ids) VideoRegistry::Instance().Release(id);
  compose::DecoderBudget::Instance().ResetForTest();
}

}  // namespace

TEST(PreviewLayers, EveryOutputFrameWithEveryLayerInOrder) {
  LayerSpec ls = MakeLayerSpec();
  {
    Harness h("../layers/layer_dark_160x90_30.mp4", false, 0, false, false, false, ls.spec);
    auto timing = BuildPreviewTiming(*h.entry, *ls.spec);
    ASSERT_TRUE(timing.ok()) << timing.status.errorMessage;
    const std::vector<int64_t> expected = OutputTimes(timing.value);
    ASSERT_EQ(expected.size(), 30u);
    h.Open();
    ASSERT_TRUE(h.r->StartSequence(0, 1, false).ok);
    PumpSequence(h, 0, 4, 12'000);
    const CompositorReadouts ro = h.r->readouts();
    h.r->Close();
    std::lock_guard<std::mutex> l(h.mu);
    ASSERT_TRUE(h.failures.empty()) << h.failures[0].errorMessage;
    EXPECT_EQ(h.eos, 1);
    EXPECT_EQ(h.shown, expected);
    EXPECT_EQ(ro.dropped, 0);
    EXPECT_NE(ro.sourceDecoders.find("1:"), std::string::npos) << ro.sourceDecoders;
    EXPECT_NE(ro.sourceDecoders.find("2:"), std::string::npos) << ro.sourceDecoders;
  }
  ReleaseLayerSpec(&ls);
}

// The duration the display layer's samples carry is the clip's own frame duration.
TEST(LateFrameCounter, FrameUsFollowsTheClipsFrameRate) {
  VideoTrackInfo t;
  t.nominalFps = {60, 1};
  EXPECT_EQ(LateFrameCounter::FrameUs(t), 16'666);
  t.nominalFps = {30000, 1001};
  EXPECT_EQ(LateFrameCounter::FrameUs(t), 33'366);
  t.nominalFps = {0, 0};
  EXPECT_EQ(LateFrameCounter::FrameUs(t), 33'333);
}

TEST(PreviewLayers, LateFramesAreDroppedWithoutLosingALayersFrame) {
  LayerSpec ls = MakeLayerSpec(2'000'000);
  {
    Harness h("../layers/layer_dark_160x90_30.mp4", false, 0, false, false, false, ls.spec);
    h.Open();
    ASSERT_TRUE(h.r->StartSequence(0, 1, false).ok);
    // The clock jumps to 1 s after the first frame: the frames before it are late.
    const int64_t t0 = SteadyNowNs();
    const int64_t end = t0 + 8'000'000'000LL;
    bool first = false;
    while (SteadyNowNs() < end) {
      const int64_t now = SteadyNowNs();
      {
        std::lock_guard<std::mutex> l(h.mu);
        first = h.firstPts >= 0;
      }
      h.r->Drain(first ? 1'000'000 + (now - t0) / 1000 : 0, now, 16'666'667);
      {
        std::lock_guard<std::mutex> l(h.mu);
        if (h.eos > 0 || !h.failures.empty()) break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    const CompositorReadouts ro = h.r->readouts();
    // A seek back after the drops: the layers' frames start over from there.
    {
      std::lock_guard<std::mutex> l(h.mu);
      h.shown.clear();
      h.firstPts = -1;
      h.eos = 0;
    }
    h.r->Flush(2);
    ASSERT_TRUE(h.r->StartSequence(500'000, 2, false).ok);
    PumpSequence(h, 500'000, 4, 12'000);
    h.r->Close();
    std::lock_guard<std::mutex> l(h.mu);
    ASSERT_TRUE(h.failures.empty()) << h.failures[0].errorMessage;
    EXPECT_GT(ro.dropped, 0) << "the fast clock drops frames";
    EXPECT_EQ(h.eos, 1);
    ASSERT_FALSE(h.shown.empty());
    EXPECT_NEAR(static_cast<double>(h.shown.front()), 500'000.0, 34'000.0);
    for (size_t i = 1; i < h.shown.size(); ++i) EXPECT_GT(h.shown[i], h.shown[i - 1]);
  }
  ReleaseLayerSpec(&ls);
}

#if defined(__APPLE__)
TEST(PreviewLayers, PreviewFrameAtTIsTheExportStillAtT) {
  if (!compose::HasGpuExportPlatform()) GTEST_SKIP() << "no GPU platform";
  RegisterBundledVideoSwDecoders();
  RegisterDecoderFactory(
      []() { return std::unique_ptr<DecoderBackend>(new FfmpegVideoDecoder()); });
  struct ResetFactory {
    ~ResetFactory() { ResetDecoderFactoryForTest(); }
  } resetFactory;
  LayerSpec ls = MakeLayerSpec();
  // E23 in the composition: a square canvas, the clip fitted on a colour
  // (X-16: the caller's string, #1a66e6 = 26, 102, 230).
  ls.spec->framing.numbers = {200, 200, 2, 0, 2, 0.5, 0.5, 1, 0};
  ls.spec->framing.canvasColor = "#1a66e6";
  for (int64_t t : {0LL, 400'000LL, 700'000LL}) {
    SCOPED_TRACE("t=" + std::to_string(t));
    Harness h("../layers/layer_dark_160x90_30.mp4", false, 0, false, /*realGpu=*/true, false,
              ls.spec);
    h.Open();
    h.r->Flush(1);
    ASSERT_TRUE(h.r->StartSequence(t, 1, false).ok);
    const int64_t until = SteadyNowNs() + 3'000'000'000LL;
    while (SteadyNowNs() < until) {
      h.r->Drain(t, SteadyNowNs(), 16'666'667);
      std::lock_guard<std::mutex> l(h.mu);
      if (h.firstPts >= 0 || !h.failures.empty()) break;
    }
    CompositorRenderer::Capture cap;
    Status cs = h.r->CaptureLast(&cap, 3'000'000);
    ASSERT_TRUE(cs.ok) << cs.errorMessage << " " << h.r->readouts().openError;
    h.r->Close();
    VideoExportOptions opts;
    opts.segments = ls.spec->segments;
    opts.framing = ls.spec->framing;
    opts.compositionJson = ls.spec->compositionJson;
    std::string img;
    Status st = RenderGpuExportStill(ls.main->id(), t, opts, &img);
    ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
    auto& reg = sherpa_onnx::image::ImageRegistry::Instance();
    int w = 0, hh = 0;
    const uint8_t* rgb = reg.GetFrameRgbPtr(img, 0, &w, &hh);
    ASSERT_NE(rgb, nullptr);
    ASSERT_EQ(w, cap.width);
    ASSERT_EQ(hh, cap.height);
    EXPECT_EQ(w, 200);
    int maxErr = 0;
    for (size_t i = 0, n = static_cast<size_t>(w) * hh; i < n; ++i) {
      for (int k = 0; k < 3; ++k) {
        maxErr = std::max(maxErr, std::abs(int(cap.rgba[i * 4 + k]) - int(rgb[i * 3 + k])));
      }
    }
    EXPECT_LE(maxErr, 1);
    // The 160x90 clip fitted on the square: the corner is a bar of the colour.
    const int want[3] = {0x1a, 0x66, 0xe6};
    for (int k = 0; k < 3; ++k) EXPECT_NEAR(cap.rgba[k], want[k], 3) << "corner channel " << k;
    reg.Release(img);
  }
  ReleaseLayerSpec(&ls);
}
#endif

namespace {

/**
 * The dark clip's first second and a 20 s blank, with one 0.1 s video layer at
 * 0.4 s (output frames 12..14) showing its source from `sourceInUs`.
 */
std::shared_ptr<PreviewCompositionSpec> ShortLayerSpec(const LayerSpec& ls, int64_t sourceInUs) {
  auto spec = std::make_shared<PreviewCompositionSpec>();
  spec->segments = {Seg(0, 1'000'000), Gap(20'000'000)};
  spec->audio = CompositionAudio::None;
  spec->compositionJson = "{\"sources\":[{\"video\":\"" + ls.ids[1] +
                          "\"}],\"layers\":[{\"source\":1,\"fromUs\":400000,\"toUs\":500000,"
                          "\"sourceInUs\":" + std::to_string(sourceInUs) +
                          ",\"cx\":0.5,\"cy\":0.5,\"w\":0.4}]}";
  auto loaded = std::make_shared<LoadedComposition>();
  Status st = LoadComposition(spec->compositionJson, ls.main, ls.main->id(), loaded.get());
  EXPECT_TRUE(st.ok) << st.errorMessage;
  spec->loaded = loaded;
  return spec;
}

}  // namespace

// X-12: a short layer that shows other frames of its source in the same
// output frames is a change of the frames (the decode-ahead's order), also
// when those frames fall between the ones a sample of the output looks at.
TEST(PreviewLayers, AShortLayerShowingOtherSourceFramesIsATimingChange) {
  LayerSpec ls = MakeLayerSpec();
  {
    auto a = ShortLayerSpec(ls, 0);
    auto b = ShortLayerSpec(ls, 200'000);
    auto ta = BuildPreviewTiming(*ls.main, *a);
    ASSERT_TRUE(ta.ok()) << ta.status.errorMessage;
    ASSERT_GT(ta.value.frameCount(), 600);
    Harness h("../layers/layer_dark_160x90_30.mp4", false, 0, false, false, false, a);
    h.Open();
    bool changed = false;
    ASSERT_TRUE(h.r->UpdateComposition(b, &changed).ok);
    EXPECT_TRUE(changed) << "output frames 12..14 show other frames of the layer";
    h.r->Close();
  }
  ReleaseLayerSpec(&ls);
}

// X-12: `captureFrame` of a composition reports the source frame it shows
// (its pts on the clip and its index), not the output time.
TEST(PreviewComposition, ACaptureReportsTheSourceFrameNotTheOutputTime) {
  auto spec = MakeSpec({Seg(1'000'000, 1'500'000)});
  Harness h("mkv_h264_bf_3s.mkv", false, 0, false, false, false, spec);
  auto timing = BuildPreviewTiming(*h.entry, *spec);
  ASSERT_TRUE(timing.ok());
  compose::OutputFrame want;
  ASSERT_TRUE(timing.value.FrameNear(200'000, &want).ok);
  ASSERT_FALSE(want.blank);
  SampleEntry src;
  ASSERT_TRUE(h.entry->timeline()->Get(want.sourceFrame, &src).ok);
  h.Open();
  ASSERT_TRUE(h.r->StartSequence(200'000, 1, false).ok);
  ASSERT_TRUE(h.PumpUntilFirstSequence(200'000, 5000));
  CompositorRenderer::Capture cap;
  Status cs = h.r->CaptureLast(&cap, 3'000'000);
  ASSERT_TRUE(cs.ok) << cs.errorMessage;
  h.r->Close();
  EXPECT_EQ(cap.ptsUs, src.ptsUs) << "the source frame's pts (output time " << want.outPtsUs << ")";
  EXPECT_EQ(cap.frameIndex, want.sourceFrame);
}

// Over the decoder budget a composition is refused by `SetComposition` (with
// the limit), not later by the view; under it, it is taken.
TEST(PreviewLayers, OverTheBudgetSetCompositionRefusesWithTheLimit) {
  if (!compose::HasGpuExportPlatform()) GTEST_SKIP() << "no GPU platform";
  LayerSpec ls = MakeLayerSpec();
  auto spec = std::make_shared<PreviewCompositionSpec>(*ls.spec);
  spec->loaded.reset();  // loaded by SetComposition from the JSON
  {
    compose::DecoderBudget::Instance().ResetForTest();
    compose::DecoderBudget::Instance().SetHardwareCapacity(nullptr);
    compose::DecoderBudget::Instance().SetDevice(8LL << 30, 4);  // one software decoder
    PreviewPlayerOptions opts;
    opts.audioDecision = AudioDecision::Absent;
    PreviewPlayer p("vprev_e24_budget", ls.main, opts);
    const Status st = p.SetComposition(spec);
    ASSERT_FALSE(st.ok);
    EXPECT_EQ(st.errorCode, kErrDecoderBudget);
    EXPECT_NE(st.errorMessage.find("decodes 2 videos at once"), std::string::npos)
        << st.errorMessage;
  }
  {
    compose::DecoderBudget::Instance().SetDevice(8LL << 30, 16);  // four software decoders
    PreviewPlayerOptions opts;
    opts.audioDecision = AudioDecision::Absent;
    PreviewPlayer p("vprev_e24_budget_ok", ls.main, opts);
    const Status st = p.SetComposition(spec);
    EXPECT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
  }
  compose::DecoderBudget::Instance().ResetForTest();
  ReleaseLayerSpec(&ls);
}

// An update of a composition at the limit: what the player's own preview holds
// is handed over (not counted), another preview's reservation is.
TEST(PreviewLayers, AnUpdateAtTheLimitReplacesThePlayersOwnDecoders) {
  if (!compose::HasGpuExportPlatform()) GTEST_SKIP() << "no GPU platform";
  LayerSpec ls = MakeLayerSpec();
  compose::DecoderBudget::Instance().ResetForTest();
  compose::DecoderBudget::Instance().SetHardwareCapacity(nullptr);
  compose::DecoderBudget::Instance().SetDevice(8LL << 30, 12);  // three software decoders
  auto timing = BuildPreviewTiming(*ls.main, *ls.spec);
  ASSERT_TRUE(timing.ok()) << timing.status.errorMessage;
  const auto uses = LayerSources::Uses(*ls.spec->loaded, timing.value);
  ASSERT_EQ(uses.size(), 3u);
  compose::DecoderPlan held;
  ASSERT_TRUE(compose::DecoderBudget::Instance().Plan(uses, &held).ok);
  auto spec = std::make_shared<PreviewCompositionSpec>(*ls.spec);
  spec->loaded.reset();
  {
    // The player's composition holds all three; the update replaces it.
    compose::DecoderBudget::Instance().Reserve(LayerSources::ReservationKey("vprev_e24_upd"), held);
    PreviewPlayerOptions opts;
    opts.audioDecision = AudioDecision::Absent;
    PreviewPlayer p("vprev_e24_upd", ls.main, opts);
    const Status st = p.SetComposition(spec);
    EXPECT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
    compose::DecoderBudget::Instance().Release(LayerSources::ReservationKey("vprev_e24_upd"));
  }
  {
    // Another player's preview holds them: no room.
    compose::DecoderBudget::Instance().Reserve(LayerSources::ReservationKey("vprev_e24_other"), held);
    PreviewPlayerOptions opts;
    opts.audioDecision = AudioDecision::Absent;
    PreviewPlayer p("vprev_e24_upd2", ls.main, opts);
    const Status st = p.SetComposition(spec);
    EXPECT_FALSE(st.ok);
    EXPECT_EQ(st.errorCode, kErrDecoderBudget);
    compose::DecoderBudget::Instance().Release(LayerSources::ReservationKey("vprev_e24_other"));
  }
  compose::DecoderBudget::Instance().ResetForTest();
  ReleaseLayerSpec(&ls);
}

// --- E5 follow-up: the sound equals the export's, overlays, composition parity ------------

namespace {

/** The export's track sound for `plan` before it is encoded (VideoExportSession's `TrackMixSource`). */
std::shared_ptr<mix::CompiledMix> ExportTrackMix(const mix::MixPlan& mp) {
  mix::SourceStore store(mp.sampleRate, mp.channels, VideoRegistry::Instance().cacheDir());
  store.SetExactVideoRanges(true);
  const auto needs = mix::SourceNeeds(mp);
  std::vector<mix::SourcePtr> sources;
  for (const auto& n : needs) {
    auto src = store.Acquire(n, nullptr);
    EXPECT_TRUE(src.ok()) << src.status.errorMessage;
    sources.push_back(std::move(src.value));
  }
  auto compiled = std::make_shared<mix::CompiledMix>();
  EXPECT_TRUE(mix::CompileMix(mp, sources, compiled.get()).ok);
  return compiled;
}

}  // namespace

// The player's own track plan (PreviewPlayer::SetComposition: TrackMixPlan on the
// snapped plan, exact ranges, a live mixer) renders the very samples the export
// encodes for the same composition (segments with a seam and a blank).
TEST(PreviewComposition, ThePlayersTrackSoundIsTheExportsTrackSoundSampleForSample) {
  if (!compose::HasGpuExportPlatform()) GTEST_SKIP() << "no GPU platform on this host";
  auto opened = VideoRegistry::Instance().CreateOfflineFromFile(Fixture("av_clicks_aac.mp4"));
  ASSERT_TRUE(opened.ok()) << opened.status.errorMessage;
  auto entry = opened.value;
  PreviewPlayerOptions popts;
  auto player = PreviewRegistry::Instance().Create(entry, popts);
  PreviewInput prep;
  prep.kind = PreviewInputKind::Prepare;
  player->Post(prep, 0);
  PreviewInput prepared;
  prepared.kind = PreviewInputKind::Prepared;
  player->Post(prepared, 0);
  auto spec = MakeSpec({Seg(1'000'000, 1'500'000), Gap(300'000), Seg(200'000, 700'000),
                        Seg(1'700'000, 2'000'000)});
  ASSERT_TRUE(player->SetComposition(spec).ok);
  auto mixer = mix::bridge::MixerOfProvider(player->audioProvider());
  ASSERT_NE(mixer, nullptr);
  auto live = mixer->plan();
  ASSERT_NE(live, nullptr);

  // The export's side: the same snapped plan through the export's code.
  auto timing = BuildPreviewTiming(*entry, *spec);
  ASSERT_TRUE(timing.ok());
  const int rate = entry->audioTrack()->sampleRate;
  const mix::MixPlan mp = mix::TrackMixPlan(timing.value.plan(), entry->id(), rate,
                                            std::clamp(entry->audioTrack()->channels, 1, 2));
  auto exported = ExportTrackMix(mp);
  ASSERT_EQ(live->frames, exported->frames);
  ASSERT_EQ(live->channels, exported->channels);
  const int n = static_cast<int>(live->frames);
  std::vector<float> a(static_cast<size_t>(n) * live->channels);
  std::vector<float> b(a.size());
  mix::RenderMix(*live, 0, n, a.data());
  mix::RenderMix(*exported, 0, n, b.data());
  size_t diff = a.size();
  double energy = 0;
  for (size_t i = 0; i < a.size(); ++i) {
    energy += std::abs(a[i]);
    if (a[i] != b[i] && diff == a.size()) diff = i;
  }
  EXPECT_EQ(diff, a.size()) << "differs at frame " << diff / live->channels;
  EXPECT_GT(energy, 0.0);
  PreviewRegistry::Instance().Release(player->id());
  VideoRegistry::Instance().Release(entry->id());
}

#if defined(__APPLE__)

namespace {

/** A solid 24-bit BMP file of `w` x `h` (an overlay image). */
std::string WriteSolidBmp(const char* name, int w, int h, uint8_t r, uint8_t g, uint8_t b) {
  const std::string path = std::string("/tmp/") + name;
  const int row = (w * 3 + 3) & ~3;
  const uint32_t size = 54 + row * h;
  std::vector<uint8_t> f(size, 0);
  auto put32 = [&](size_t at, uint32_t v) {
    for (int i = 0; i < 4; ++i) f[at + i] = (v >> (8 * i)) & 0xFF;
  };
  f[0] = 'B';
  f[1] = 'M';
  put32(2, size);
  put32(10, 54);
  put32(14, 40);
  put32(18, w);
  put32(22, h);
  f[26] = 1;
  f[28] = 24;
  put32(34, row * h);
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      uint8_t* p = &f[54 + y * row + x * 3];
      p[0] = b;
      p[1] = g;
      p[2] = r;
    }
  }
  FILE* fp = std::fopen(path.c_str(), "wb");
  std::fwrite(f.data(), 1, f.size(), fp);
  std::fclose(fp);
  return path;
}

double MeanChannel(const CompositorRenderer::Capture& c, int ch) {
  double s = 0;
  const size_t n = static_cast<size_t>(c.width) * c.height;
  for (size_t i = 0; i < n; ++i) s += c.rgba[i * 4 + ch];
  return s / static_cast<double>(n);
}

ExportOverlaySpec FullOverlay(const std::string& path, int64_t fromUs, int64_t toUs) {
  ExportOverlaySpec o;
  o.imagePath = path;
  o.fromUs = fromUs;
  o.toUs = toUs;
  o.x = 0;
  o.y = 0;
  o.w = 1;
  o.h = 1;
  return o;
}

}  // namespace

// An overlay in a composition preview is drawn over the picture and over a blank,
// and `UpdateComposition` swaps it for another one (and takes it away) in place.
TEST(PreviewComposition, AnOverlayIsDrawnAndSwappedInPlace) {
  if (!compose::HasGpuExportPlatform()) GTEST_SKIP() << "no GPU platform";
  RegisterBundledVideoSwDecoders();
  RegisterDecoderFactory(
      []() { return std::unique_ptr<DecoderBackend>(new FfmpegVideoDecoder()); });
  struct ResetFactory {
    ~ResetFactory() { ResetDecoderFactoryForTest(); }
  } resetFactory;
  const std::string red = WriteSolidBmp("p5_overlay_red.bmp", 8, 8, 255, 0, 0);
  const std::string blue = WriteSolidBmp("p5_overlay_blue.bmp", 8, 8, 0, 0, 255);
  auto withOverlay = [&](const std::string& img) {
    auto s = MakeSpec({Seg(500'000, 800'000), Gap(300'000)});
    s->overlays.push_back(FullOverlay(img, 0, 2'000'000));
    return s;
  };
  auto spec = withOverlay(red);
  Harness h("mkv_h264_bf_3s.mkv", false, 0, false, /*realGpu=*/true, false, spec);
  h.Open();
  uint64_t gen = 1;
  // `at`: the output time of the frame whose canvas is read back.
  auto shownAt = [&](int64_t at, CompositorRenderer::Capture* cap) {
    {
      std::lock_guard<std::mutex> l(h.mu);
      h.firstPts = -1;
    }
    h.r->Flush(++gen);
    ASSERT_TRUE(h.r->StartSequence(at, gen, false).ok);
    const int64_t end = SteadyNowNs() + 4'000'000'000LL;
    for (;;) {
      h.r->Drain(at, SteadyNowNs(), 16'666'667);
      std::lock_guard<std::mutex> l(h.mu);
      if (h.firstPts >= 0) break;
      ASSERT_LT(SteadyNowNs(), end) << "no frame";
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    ASSERT_TRUE(h.r->CaptureLast(cap, 3'000'000).ok);
  };
  CompositorRenderer::Capture cap;
  // Over the picture: red.
  shownAt(100'000, &cap);
  EXPECT_GT(MeanChannel(cap, 0), 240);
  EXPECT_LT(MeanChannel(cap, 2), 15);
  // Over the blank (output 0.3 s on): red on black, still red.
  shownAt(400'000, &cap);
  EXPECT_GT(MeanChannel(cap, 0), 240);
  // Swapped while the renderer runs: blue; the frames are the same.
  bool changed = true;
  ASSERT_TRUE(h.r->UpdateComposition(withOverlay(blue), &changed).ok);
  EXPECT_FALSE(changed);
  shownAt(100'000, &cap);
  EXPECT_GT(MeanChannel(cap, 2), 240);
  EXPECT_LT(MeanChannel(cap, 0), 15);
  // Taken away: the picture itself (not red, not blue).
  auto none = MakeSpec({Seg(500'000, 800'000), Gap(300'000)});
  ASSERT_TRUE(h.r->UpdateComposition(none, &changed).ok);
  EXPECT_FALSE(changed);
  shownAt(100'000, &cap);
  EXPECT_LT(MeanChannel(cap, 0) + MeanChannel(cap, 2), 2 * 240.0);
  h.r->Close();
}

// The composition's preview frame is the export's frame: inside a segment, in a
// blank, on an overlay and right after the seam (RenderGpuExportStill of the same
// description).
TEST(PreviewCompositorParity, ACompositionFrameIsTheExportFrameAtThatOutputTime) {
  if (!compose::HasGpuExportPlatform()) GTEST_SKIP() << "no GPU platform";
  RegisterBundledVideoSwDecoders();
  RegisterDecoderFactory(
      []() { return std::unique_ptr<DecoderBackend>(new FfmpegVideoDecoder()); });
  struct ResetFactory {
    ~ResetFactory() { ResetDecoderFactoryForTest(); }
  } resetFactory;
  const std::string red = WriteSolidBmp("p5_parity_overlay.bmp", 8, 8, 200, 40, 40);
  ExportOverlaySpec ov = FullOverlay(red, 200'000, 700'000);
  ov.x = 0.5;
  ov.y = 0.1;
  ov.w = 0.4;
  ov.h = 0.3;
  ov.opacity = 0.8;
  auto spec = MakeSpec({Seg(1'000'000, 1'300'000), Gap(200'000), Seg(2'000'000, 2'300'000),
                        Seg(500'000, 800'000)});
  spec->overlays.push_back(ov);
  // inside a segment, on the overlay in a segment, in the blank on the overlay, right
  // after the seam, after the backwards seam.
  for (const int64_t t : {int64_t{50'000}, int64_t{250'000}, int64_t{400'000}, int64_t{533'000},
                          int64_t{800'000}}) {
    SCOPED_TRACE("t=" + std::to_string(t));
    Harness h("mkv_h264_bf_3s.mkv", false, 0, false, /*realGpu=*/true, false, spec);
    h.Open();
    ASSERT_TRUE(h.r->StartSequence(t, 1, false).ok);
    const int64_t end = SteadyNowNs() + 5'000'000'000LL;
    for (;;) {
      h.r->Drain(t, SteadyNowNs(), 16'666'667);
      {
        std::lock_guard<std::mutex> l(h.mu);
        if (h.firstPts >= 0) break;
      }
      ASSERT_LT(SteadyNowNs(), end) << "no frame";
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    CompositorRenderer::Capture cap;
    ASSERT_TRUE(h.r->CaptureLast(&cap, 3'000'000).ok);
    h.r->Close();
    VideoExportOptions opts;
    opts.segments = spec->segments;
    opts.overlays = spec->overlays;
    std::string img;
    Status st = RenderGpuExportStill(h.entry->id(), t, opts, &img);
    ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
    auto& reg = sherpa_onnx::image::ImageRegistry::Instance();
    int w = 0, hh = 0;
    const uint8_t* rgb = reg.GetFrameRgbPtr(img, 0, &w, &hh);
    ASSERT_NE(rgb, nullptr);
    ASSERT_EQ(w, cap.width);
    ASSERT_EQ(hh, cap.height);
    double se = 0;
    int maxErr = 0;
    for (size_t i = 0, n = static_cast<size_t>(w) * hh; i < n; ++i) {
      for (int k = 0; k < 3; ++k) {
        const int d = std::abs(int(cap.rgba[i * 4 + k]) - int(rgb[i * 3 + k]));
        maxErr = std::max(maxErr, d);
        se += double(d) * d;
      }
    }
    const double mse = se / (static_cast<double>(w) * hh * 3);
    const double psnr = mse <= 0 ? 99.0 : 10 * std::log10(255.0 * 255.0 / mse);
    EXPECT_LE(maxErr, 1);
    EXPECT_GE(psnr, 50.0);
    std::printf("composition parity t=%lld psnr %.2f max %d\n", static_cast<long long>(t), psnr,
                maxErr);
    reg.Release(img);
  }
}

#endif  // __APPLE__

// `updateComposition` keeps the sound: the player's track mixer stays the same
// object (no new provider, so no flush or restart of the feed) and its plan is
// swapped live to the new frames.
TEST(PreviewComposition, UpdatingTheCompositionSwapsTheTrackPlanInPlace) {
  if (!compose::HasGpuExportPlatform()) GTEST_SKIP() << "no GPU platform on this host";
  auto opened = VideoRegistry::Instance().CreateOfflineFromFile(Fixture("av_clicks_aac.mp4"));
  ASSERT_TRUE(opened.ok());
  auto entry = opened.value;
  auto player = PreviewRegistry::Instance().Create(entry, PreviewPlayerOptions());
  PreviewInput prep;
  prep.kind = PreviewInputKind::Prepare;
  player->Post(prep, 0);
  PreviewInput prepared;
  prepared.kind = PreviewInputKind::Prepared;
  player->Post(prepared, 0);
  ASSERT_TRUE(player->SetComposition(MakeSpec({Seg(500'000, 1'000'000), Gap(300'000)})).ok);
  auto provider = player->audioProvider();
  auto mixer = mix::bridge::MixerOfProvider(provider);
  ASSERT_NE(mixer, nullptr);
  const int64_t before = mixer->plan()->frames;
  ASSERT_TRUE(
      player->SetComposition(MakeSpec({Seg(500'000, 1'000'000), Gap(600'000), Seg(0, 400'000)})).ok);
  EXPECT_EQ(player->audioProvider(), provider);
  EXPECT_EQ(mix::bridge::MixerOfProvider(player->audioProvider()), mixer);
  EXPECT_GT(mixer->plan()->frames, before);
  EXPECT_EQ(mixer->plan()->frames * 1'000'000 / mixer->sampleRate(),
            player->compositionDurationUs());
  PreviewRegistry::Instance().Release(player->id());
  VideoRegistry::Instance().Release(entry->id());
}

namespace {
/** An output that takes everything and notes its starts and the end of its stream. */
class EndCountingOutput : public IAudioRenderer {
 public:
  Status Open(int, int) override { return Status::Ok(); }
  void Start() override { ++starts; }
  void Pause() override {}
  void EndOfStream() override { ++ends; }
  void Flush(uint64_t) override { written = 0; }
  void SetVolume(float) override {}
  int64_t queuedFrames() const override { return 0; }
  int64_t FramesWritten() override { return written; }
  int Write(const float*, int frames, int64_t) override {
    written += frames;
    return frames;
  }
  void Close() override {}
  std::atomic<int> starts{0};
  std::atomic<int> ends{0};
  int64_t written = 0;
};

/**
 * A view whose picture never ends: it shows the first frame of every sequence
 * start on the next drain and reports no end, so the run ends with its sound
 * alone. Without any video renderer the preview ends as soon as the sound is
 * written (there is no picture to wait for).
 */
class EndlessPicture : public IVideoRenderer {
 public:
  Status Configure(const VideoTrackInfo&) override { return Status::Ok(); }
  Status Submit(const EncodedPacket&, bool, uint64_t) override { return Status::Ok(); }
  bool ReadyForMore() const override { return true; }
  void Flush(uint64_t) override {}
  void SignalEos(uint64_t) override {}
  void Drain(int64_t, int64_t, int64_t) override {
    if (!pending_) return;
    pending_ = false;
    if (onFirstFrameShown) onFirstFrameShown(gen_, tUs_);
  }
  VideoRenderStats stats() const override { return {}; }
  void Close() override {}
  bool IsSequenceRenderer() const override { return true; }
  Status StartSequence(int64_t tUs, uint64_t gen, bool soft) override {
    if (!soft) {
      pending_ = true;
      gen_ = gen;
      tUs_ = tUs;
    }
    return Status::Ok();
  }

 private:
  bool pending_ = false;
  uint64_t gen_ = 0;
  int64_t tUs_ = 0;
};
}  // namespace

// The composition's sound reaches its end and the output's stream ends (once);
// `updateComposition` with a longer plan then restarts the sound: the output starts
// again, plays the new tail and ends again.
TEST(PreviewComposition, ANewPlanAfterTheEndOfTheSoundRestartsTheOutput) {
  if (!compose::HasGpuExportPlatform()) GTEST_SKIP() << "no GPU platform on this host";
  auto opened = VideoRegistry::Instance().CreateOfflineFromFile(Fixture("av_clicks_aac.mp4"));
  ASSERT_TRUE(opened.ok());
  auto entry = opened.value;
  auto player = PreviewRegistry::Instance().Create(entry, PreviewPlayerOptions());
  PreviewInput prep;
  prep.kind = PreviewInputKind::Prepare;
  player->Post(prep, 0);
  PreviewInput prepared;
  prepared.kind = PreviewInputKind::Prepared;
  player->Post(prepared, 0);
  auto out = std::make_unique<EndCountingOutput>();
  EndCountingOutput* o = out.get();
  player->TakeAudioRenderer(std::move(out));
  player->TakeVideoRenderer(std::make_unique<EndlessPicture>());
  { auto st = player->SetComposition(MakeSpec({Seg(500'000, 800'000)})); ASSERT_TRUE(st.ok) << st.errorMessage; }
  PreviewInput play;
  play.kind = PreviewInputKind::Play;
  player->Post(play, player->state().positionUs);
  for (int i = 0; i < 80 && o->ends.load() == 0; ++i) player->PumpOnce();
  EXPECT_EQ(o->ends.load(), 1);
  for (int i = 0; i < 30; ++i) player->PumpOnce();
  EXPECT_EQ(o->ends.load(), 1) << "once per run";

  ASSERT_TRUE(player->SetComposition(MakeSpec({Seg(500'000, 800'000), Seg(1'000'000, 1'600'000)})).ok);
  for (int i = 0; i < 600 && o->ends.load() < 2; ++i) player->PumpOnce();
  EXPECT_EQ(o->ends.load(), 2);
  EXPECT_GT(o->written, 0);
  PreviewRegistry::Instance().Release(player->id());
  VideoRegistry::Instance().Release(entry->id());
}

// `updateComposition` while playing changes the length of the picture: the sound,
// cut or padded to it, follows (it stayed cut at the old length, so a longer
// composition played its new tail silent and a shorter one ended late).
TEST(PreviewComposition, AnUpdateWhilePlayingCutsTheSoundAtTheNewLength) {
  if (!compose::HasGpuExportPlatform()) GTEST_SKIP() << "no GPU platform on this host";
  auto opened = VideoRegistry::Instance().CreateOfflineFromFile(Fixture("av_clicks_aac.mp4"));
  ASSERT_TRUE(opened.ok());
  auto entry = opened.value;
  auto player = PreviewRegistry::Instance().Create(entry, PreviewPlayerOptions());
  PreviewInput prep;
  prep.kind = PreviewInputKind::Prepare;
  player->Post(prep, 0);
  PreviewInput prepared;
  prepared.kind = PreviewInputKind::Prepared;
  player->Post(prepared, 0);
  auto out = std::make_unique<EndCountingOutput>();
  EndCountingOutput* o = out.get();
  player->TakeAudioRenderer(std::move(out));
  player->TakeVideoRenderer(std::make_unique<EndlessPicture>());
  {
    auto st = player->SetComposition(MakeSpec({Seg(500'000, 800'000)}));  // 300 ms
    ASSERT_TRUE(st.ok) << st.errorMessage;
  }
  PreviewInput play;
  play.kind = PreviewInputKind::Play;
  player->Post(play, player->state().positionUs);
  for (int i = 0; i < 3; ++i) player->PumpOnce();
  ASSERT_EQ(o->ends.load(), 0);
  ASSERT_TRUE(
      player->SetComposition(MakeSpec({Seg(500'000, 800'000), Seg(1'000'000, 1'800'000)})).ok);
  for (int i = 0; i < 800 && o->ends.load() == 0; ++i) player->PumpOnce();
  EXPECT_EQ(o->ends.load(), 1);
  // 1.1 s of sound at 44.1 or 48 kHz (written counts since the last flush).
  EXPECT_GT(o->written, 44100 * 9 / 10) << "the sound stopped at the old 300 ms";
  PreviewRegistry::Instance().Release(player->id());
  VideoRegistry::Instance().Release(entry->id());
}

// Without a view an audio composition still ends: the end of its sound is the end.
TEST(PreviewComposition, WithoutAViewTheCompositionEndsWithItsSound) {
  if (!compose::HasGpuExportPlatform()) GTEST_SKIP() << "no GPU platform on this host";
  auto opened = VideoRegistry::Instance().CreateOfflineFromFile(Fixture("av_clicks_aac.mp4"));
  ASSERT_TRUE(opened.ok());
  auto entry = opened.value;
  auto player = PreviewRegistry::Instance().Create(entry, PreviewPlayerOptions());
  PreviewInput prep;
  prep.kind = PreviewInputKind::Prepare;
  player->Post(prep, 0);
  PreviewInput prepared;
  prepared.kind = PreviewInputKind::Prepared;
  player->Post(prepared, 0);
  player->TakeAudioRenderer(std::make_unique<EndCountingOutput>());
  { auto st = player->SetComposition(MakeSpec({Seg(500'000, 800'000)})); ASSERT_TRUE(st.ok) << st.errorMessage; }
  PreviewInput play;
  play.kind = PreviewInputKind::Play;
  player->Post(play, player->state().positionUs);
  for (int i = 0; i < 200 && player->state().state != PreviewState::Ended; ++i) player->PumpOnce();
  EXPECT_EQ(player->state().state, PreviewState::Ended);
  PreviewRegistry::Instance().Release(player->id());
  VideoRegistry::Instance().Release(entry->id());
}

namespace {
/**
 * An output that plays in real time behind what it was given (up to 250 ms ahead,
 * like a platform track): it reports `PlayedOut` only once that is heard, and notes
 * what was still unplayed when it was paused.
 */
class LaggingOutput : public IAudioRenderer {
 public:
  Status Open(int rate, int) override {
    std::lock_guard<std::mutex> l(mu_);
    rate_ = rate;
    return Status::Ok();
  }
  void Start() override {
    std::lock_guard<std::mutex> l(mu_);
    Advance();
    playing_ = true;
  }
  void Pause() override {
    std::lock_guard<std::mutex> l(mu_);
    Advance();
    if (playing_) unplayedAtPause = written_ - head_;
    playing_ = false;
  }
  void Flush(uint64_t) override {
    std::lock_guard<std::mutex> l(mu_);
    written_ = head_ = 0;
  }
  void SetVolume(float) override {}
  int64_t queuedFrames() const override { return 0; }
  int Write(const float*, int frames, int64_t) override {
    std::lock_guard<std::mutex> l(mu_);
    Advance();
    if (written_ - head_ + frames > rate_ / 4) return 0;
    written_ += frames;
    return frames;
  }
  void Close() override {}
  int64_t FramesWritten() override {
    std::lock_guard<std::mutex> l(mu_);
    return written_;
  }
  int64_t HeadPosition() override {
    std::lock_guard<std::mutex> l(mu_);
    Advance();
    return head_;
  }
  bool PlayedOut() override {
    std::lock_guard<std::mutex> l(mu_);
    Advance();
    return head_ >= written_;
  }
  std::atomic<int64_t> unplayedAtPause{-1};

 private:
  void Advance() {
    const int64_t now = SteadyNowNs();
    if (playing_ && lastNs_ != 0) {
      carry_ += (now - lastNs_) * rate_;
      head_ = std::min(written_, head_ + carry_ / 1'000'000'000LL);
      carry_ %= 1'000'000'000LL;
    }
    lastNs_ = now;
  }
  std::mutex mu_;
  bool playing_ = false;
  int rate_ = 48000;
  int64_t written_ = 0;
  int64_t head_ = 0;
  int64_t lastNs_ = 0;
  int64_t carry_ = 0;
};

/** A composition view whose picture is over once its first frame is shown. */
class ShortPicture : public IVideoRenderer {
 public:
  Status Configure(const VideoTrackInfo&) override { return Status::Ok(); }
  Status Submit(const EncodedPacket&, bool, uint64_t) override { return Status::Ok(); }
  bool ReadyForMore() const override { return true; }
  void Flush(uint64_t) override {}
  void SignalEos(uint64_t) override {}
  void Drain(int64_t, int64_t, int64_t) override {
    if (!pending_) return;
    pending_ = false;
    if (onFirstFrameShown) onFirstFrameShown(gen_, tUs_);
    if (onEos) onEos(gen_);
  }
  VideoRenderStats stats() const override { return {}; }
  void Close() override {}
  bool IsSequenceRenderer() const override { return true; }
  Status StartSequence(int64_t tUs, uint64_t gen, bool soft) override {
    if (!soft) {
      pending_ = true;
      gen_ = gen;
      tUs_ = tUs;
    }
    return Status::Ok();
  }

 private:
  bool pending_ = false;
  uint64_t gen_ = 0;
  int64_t tUs_ = 0;
};

struct CompositionEnd {
  bool ended = false;
  int64_t tookMs = 0;
  int64_t written = 0;
  int64_t unplayedAtPause = -1;
};

/** Plays a 300 ms composition into a lagging output until it ends. */
CompositionEnd PlayCompositionToTheEnd(bool withView) {
  CompositionEnd r;
  auto opened = VideoRegistry::Instance().CreateOfflineFromFile(Fixture("av_clicks_aac.mp4"));
  if (!opened.ok()) return r;
  auto entry = opened.value;
  auto player = PreviewRegistry::Instance().Create(entry, PreviewPlayerOptions());
  PreviewInput prep;
  prep.kind = PreviewInputKind::Prepare;
  player->Post(prep, 0);
  PreviewInput prepared;
  prepared.kind = PreviewInputKind::Prepared;
  player->Post(prepared, 0);
  auto out = std::make_unique<LaggingOutput>();
  LaggingOutput* o = out.get();
  player->TakeAudioRenderer(std::move(out));
  if (withView) player->TakeVideoRenderer(std::make_unique<ShortPicture>());
  if (player->SetComposition(MakeSpec({Seg(500'000, 800'000)})).ok) {
    PreviewInput play;
    play.kind = PreviewInputKind::Play;
    const int64_t t0 = SteadyNowNs();
    player->Post(play, player->state().positionUs);
    const int64_t deadline = t0 + 5'000'000'000LL;
    while (player->state().state != PreviewState::Ended && SteadyNowNs() < deadline) {
      player->PumpOnce();
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    r.tookMs = (SteadyNowNs() - t0) / 1'000'000;
    r.ended = player->state().state == PreviewState::Ended;
    // Ended pauses the output (on the pump).
    for (int i = 0; i < 50 && o->unplayedAtPause.load() < 0; ++i) {
      player->PumpOnce();
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    r.written = o->FramesWritten();
    r.unplayedAtPause = o->unplayedAtPause.load();
  }
  PreviewRegistry::Instance().Release(player->id());
  VideoRegistry::Instance().Release(entry->id());
  return r;
}
}  // namespace

namespace {
/** A platform renderer that takes every packet (no picture). */
class NullPicture : public IVideoRenderer {
 public:
  Status Configure(const VideoTrackInfo&) override { return Status::Ok(); }
  Status Submit(const EncodedPacket&, bool, uint64_t) override { return Status::Ok(); }
  bool ReadyForMore() const override { return true; }
  void Flush(uint64_t) override {}
  void SignalEos(uint64_t) override {}
  VideoRenderStats stats() const override { return {}; }
  void Close() override {}
};
}  // namespace

// The platform readout names the decoder the view chose (iOS: the codec plan's
// provider); it was always empty because nothing filled it.
TEST(PreviewPlayerPlatform, TheRendererReadoutNamesThePlatformDecoder) {
  auto opened = VideoRegistry::Instance().CreateOfflineFromFile(Fixture("av_clicks_aac.mp4"));
  ASSERT_TRUE(opened.ok());
  auto entry = opened.value;
  auto player = PreviewRegistry::Instance().Create(entry, PreviewPlayerOptions());
  player->TakeVideoRenderer(std::make_unique<NullPicture>(), "vt.sw");
  std::string snap = player->SnapshotJson();
  EXPECT_NE(snap.find("\"kind\":\"platform\""), std::string::npos) << snap;
  EXPECT_NE(snap.find("\"decoders\":[{\"provider\":\"vt.sw\",\"path\":\"display-layer\"}]"),
            std::string::npos)
      << snap;
  // A detached view has no renderer readout; the next renderer names its own decoder.
  player->DetachVideoRenderer();
  EXPECT_NE(player->SnapshotJson().find("\"renderer\":null"), std::string::npos);
  player->TakeVideoRenderer(std::make_unique<NullPicture>());
  snap = player->SnapshotJson();
  EXPECT_NE(snap.find("\"decoders\":[]"), std::string::npos) << snap;
  PreviewRegistry::Instance().Release(player->id());
  VideoRegistry::Instance().Release(entry->id());
}

// A composition whose picture ended before its sound (the frame is shown, then the
// view reports the end) ends once the output played the sound it still buffers, not
// when the feeder wrote the last of it.
TEST(PreviewComposition, APictureThatEndsFirstWaitsForTheBufferedSound) {
  if (!compose::HasGpuExportPlatform()) GTEST_SKIP() << "no GPU platform on this host";
  const CompositionEnd r = PlayCompositionToTheEnd(true);
  ASSERT_TRUE(r.ended) << "took " << r.tookMs << " ms";
  EXPECT_GT(r.written, 0);
  EXPECT_EQ(r.unplayedAtPause, 0) << "frames still buffered when the output was paused";
  EXPECT_GE(r.tookMs, 250) << "300 ms of sound cannot be heard sooner";
}

// Without a view the end of a composition's sound is its end: also after the output
// played what it holds.
TEST(PreviewComposition, WithoutAViewTheEndWaitsForTheBufferedSound) {
  if (!compose::HasGpuExportPlatform()) GTEST_SKIP() << "no GPU platform on this host";
  const CompositionEnd r = PlayCompositionToTheEnd(false);
  ASSERT_TRUE(r.ended) << "took " << r.tookMs << " ms";
  EXPECT_GT(r.written, 0);
  EXPECT_EQ(r.unplayedAtPause, 0) << "frames still buffered when the output was paused";
  EXPECT_GE(r.tookMs, 250) << "300 ms of sound cannot be heard sooner";
}

// The parity preset of the example (clap clip: [2,4) s, 0.5 s blank, [0,2) s, [6,8) s):
// a seek into the first piece shows the frame nearest to the target, not one of a later piece.
TEST(PreviewComposition, ASeekIntoTheFirstPieceOfTheParityPresetShowsThatFrame) {
  auto spec = MakeSpec({Seg(2'000'000, 4'000'000), Gap(500'000), Seg(0, 2'000'000),
                        Seg(6'000'000, 8'000'000)});
  Harness h("clap_sync_10s.mp4", false, 0, false, false, false, spec);
  auto timing = BuildPreviewTiming(*h.entry, *spec);
  ASSERT_TRUE(timing.ok()) << timing.status.errorMessage;
  h.Open();
  uint64_t gen = 0;
  for (const int64_t t : {int64_t{1'000'000}, int64_t{1'900'000}, int64_t{4'550'000}}) {
    compose::OutputFrame want;
    ASSERT_TRUE(timing.value.FrameNear(t, &want).ok);
    {
      std::lock_guard<std::mutex> l(h.mu);
      h.firstPts = -1;
    }
    h.r->Flush(++gen);
    ASSERT_TRUE(h.r->StartSequence(t, gen, false).ok);
    const int64_t end = SteadyNowNs() + 6'000'000'000LL;
    for (;;) {
      h.r->Drain(t, SteadyNowNs(), 16'666'667);
      {
        std::lock_guard<std::mutex> l(h.mu);
        if (h.firstPts >= 0) break;
      }
      ASSERT_LT(SteadyNowNs(), end) << "no frame for t=" << t;
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    std::lock_guard<std::mutex> l(h.mu);
    EXPECT_EQ(h.firstPts, want.outPtsUs) << "t=" << t;
  }
  h.r->Close();
}

// --- The player's composition updates and the decoder's lost session --------
// X-1: an update while the view's compositor still opens is applied once it
// opened (it was refused, after the player had taken the new timing). X-2: the
// player's lock is not held while it waits for the render thread. X-4: a
// decoder whose session is gone (VideoToolbox after the background) is opened
// again and the picture goes on.

namespace {

/** Holds a compositor's open until `Open` (a first decoder probe that takes long). */
struct OpenGate {
  std::mutex mu;
  std::condition_variable cv;
  bool open = false;
  void Wait() {
    std::unique_lock<std::mutex> l(mu);
    cv.wait_for(l, std::chrono::seconds(10), [&] { return open; });
  }
  void Open() {
    std::lock_guard<std::mutex> l(mu);
    open = true;
    cv.notify_all();
  }
};

struct RunOptions {
  RendererMode mode = RendererMode::Compositor;
  std::shared_ptr<OpenGate> gate;
  std::shared_ptr<SessionLoss> loss;
  bool noGpu = false;
};

/** A player on a view with the fake GPU (FFmpeg + plane upload), made the way the platforms make it. */
struct ViewRun {
  std::shared_ptr<VideoEntry> entry;
  std::shared_ptr<PreviewPlayer> player;
  std::shared_ptr<ViewLog> view = std::make_shared<ViewLog>();
  RunOptions ro;

  explicit ViewRun(RunOptions o, const char* clip = "mkv_h264_bf_3s.mkv") : ro(std::move(o)) {
    auto opened = VideoRegistry::Instance().CreateOfflineFromFile(Fixture(clip));
    EXPECT_TRUE(opened.ok());
    entry = opened.value;
    PreviewPlayerOptions opts;
    opts.audioDecision = AudioDecision::Absent;
    opts.controller.audioOff = true;
    opts.renderer = ro.mode;
    player = std::make_shared<PreviewPlayer>("vprev_view_run", entry, opts);
    EXPECT_TRUE(player->Post({PreviewInputKind::Prepare}, 0).status.ok);
    EXPECT_TRUE(player->Post({PreviewInputKind::Prepared}, 0).status.ok);
  }
  Status Attach() {
    auto v = view;
    RunOptions o = ro;
    PreviewPlayer* p = player.get();
    return player->AttachCompositor(
        [p, v, o](bool softwareOnly) -> std::unique_ptr<IVideoRenderer> {
          const PreviewPlayer::CompositorBase base = p->compositorBase();
          CompositorOptions co;
          co.ownerKey = base.ownerKey;
          co.timeline = base.timeline;
          co.softwareOnly = softwareOnly;
          co.silenceTimeoutNs = 500'000'000;
          if (base.composition) {
            co.composition = base.composition();
            co.entry = base.entry;
          }
          co.makePlatform = [o]() -> Result<std::unique_ptr<compose::GpuExportPlatform>> {
            Result<std::unique_ptr<compose::GpuExportPlatform>> r;
            if (o.gate) o.gate->Wait();
            if (o.noGpu) {
              r.status = Status::Fail(kErrGpuUnavailable, "no GPU in this test");
              return r;
            }
            auto fp = std::make_unique<FakePlatform>(false);
            fp->SetLoss(o.loss);
            r.value = std::move(fp);
            return r;
          };
          co.makePresenter = [v](compose::GpuDevice* d) -> Result<std::unique_ptr<PreviewPresenter>> {
            Result<std::unique_ptr<PreviewPresenter>> r;
            r.value = std::make_unique<FakePresenter>(d, v);
            return r;
          };
          return std::make_unique<CompositorRenderer>(std::move(co));
        },
        []() { return Status::Ok(); });
  }
  int Frames() {
    std::lock_guard<std::mutex> l(view->mu);
    return view->frames;
  }
  template <class Cond>
  bool WaitFor(Cond cond, int ms) {
    const int64_t end = SteadyNowNs() + int64_t{ms} * 1'000'000;
    while (!cond() && SteadyNowNs() < end) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    return cond();
  }
  ~ViewRun() {
    player->DetachVideoRenderer();
    player->StopPump();
    player->Post({PreviewInputKind::Release}, 0);
    player.reset();
    VideoRegistry::Instance().Release(entry->id());
  }
};

std::shared_ptr<PreviewCompositionSpec> Silent(std::shared_ptr<PreviewCompositionSpec> s) {
  s->audio = CompositionAudio::None;
  return s;
}

/** The image buffer id of a `captureFrame` JSON (empty when none). */
std::string CapturedImage(const std::string& json) {
  const std::string key = "\"imageBufferId\":\"";
  const size_t at = json.find(key);
  if (at == std::string::npos) return "";
  const size_t from = at + key.size();
  return json.substr(from, json.find('"', from) - from);
}

}  // namespace

TEST(PreviewPlayerComposition, AnUpdateWhileTheViewStillOpensIsAppliedOnceItOpened) {
  if (!compose::HasGpuExportPlatform()) GTEST_SKIP() << "no GPU platform on this host";
  RunOptions o;
  o.gate = std::make_shared<OpenGate>();
  ViewRun run(o);
  ASSERT_TRUE(run.player->SetComposition(Silent(MakeSpec({Seg(0, 1'000'000)}))).ok);
  ASSERT_TRUE(run.Attach().ok);
  // The compositor is opening (held at the gate) when the update comes.
  std::thread opener([g = o.gate] {
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    g->Open();
  });
  const Status st =
      run.player->SetComposition(Silent(MakeSpec({Seg(0, 1'000'000), Seg(2'000'000, 2'500'000)})));
  opener.join();
  ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
  EXPECT_EQ(run.player->compositionDurationUs(), 1'500'000);
  run.player->Post({PreviewInputKind::Play}, run.player->state().positionUs);
  EXPECT_TRUE(run.WaitFor([&] { return run.player->state().state == PreviewState::Ended; }, 8000))
      << PreviewStateName(run.player->state().state) << " at " << run.player->state().positionUs;
  EXPECT_GE(run.Frames(), 40) << "the picture played the new composition (45 frames)";
}

// The same update with video layers: before the open nothing has published its
// layer sources, so the update stops the layers' feed; the picture must still
// start (it waited for its first frame forever when the frames had not changed).
TEST(PreviewPlayerComposition, AnUpdateWithLayersWhileTheViewStillOpensShowsThePicture) {
  if (!compose::HasGpuExportPlatform()) GTEST_SKIP() << "no GPU platform on this host";
  LayerSpec ls = MakeLayerSpec();
  {
    RunOptions o;
    o.gate = std::make_shared<OpenGate>();
    ViewRun run(o, "../layers/layer_dark_160x90_30.mp4");
    auto spec = std::make_shared<PreviewCompositionSpec>(*ls.spec);
    spec->loaded.reset();  // loaded by SetComposition from the JSON
    ASSERT_TRUE(run.player->SetComposition(spec).ok);
    ASSERT_TRUE(run.Attach().ok);
    std::thread opener([g = o.gate] {
      std::this_thread::sleep_for(std::chrono::milliseconds(300));
      g->Open();
    });
    // The same composition again (an overlay-only change), while the compositor opens.
    const Status st = run.player->SetComposition(spec);
    opener.join();
    ASSERT_TRUE(st.ok) << st.errorCode << " " << st.errorMessage;
    EXPECT_TRUE(run.WaitFor([&] { return run.Frames() >= 1; }, 5000)) << "no picture";
    EXPECT_TRUE(run.WaitFor(
        [&] { return run.player->state().state != PreviewState::Seeking; }, 5000))
        << PreviewStateName(run.player->state().state);
    run.player->Post({PreviewInputKind::Play}, run.player->state().positionUs);
    EXPECT_TRUE(run.WaitFor([&] { return run.player->state().state == PreviewState::Ended; }, 10000))
        << PreviewStateName(run.player->state().state) << " at " << run.player->state().positionUs;
  }
  ReleaseLayerSpec(&ls);
}

TEST(PreviewPlayerComposition, AnUpdateAfterTheViewFailedToOpenIsRefusedAndChangesNothing) {
  if (!compose::HasGpuExportPlatform()) GTEST_SKIP() << "no GPU platform on this host";
  RunOptions o;
  o.noGpu = true;
  ViewRun run(o);
  ASSERT_TRUE(run.player->SetComposition(Silent(MakeSpec({Seg(0, 1'000'000)}))).ok);
  ASSERT_TRUE(run.Attach().ok);
  ASSERT_TRUE(run.WaitFor([&] { return run.player->state().state == PreviewState::Error; }, 4000))
      << PreviewStateName(run.player->state().state);
  const Status st =
      run.player->SetComposition(Silent(MakeSpec({Seg(0, 1'000'000), Seg(2'000'000, 2'500'000)})));
  EXPECT_FALSE(st.ok);
  EXPECT_EQ(st.errorCode, kErrPreviewInvalidState) << st.errorMessage;
  EXPECT_EQ(run.player->compositionDurationUs(), 1'000'000) << "nothing taken from the refused update";
}

TEST(PreviewPlayerComposition, ThePlayerLockIsFreeWhileItWaitsForABusyRenderThread) {
  if (!compose::HasGpuExportPlatform()) GTEST_SKIP() << "no GPU platform on this host";
  ViewRun run(RunOptions{});
  ASSERT_TRUE(run.player->SetComposition(Silent(MakeSpec({Seg(0, 3'000'000)}))).ok);
  ASSERT_TRUE(run.Attach().ok);
  run.player->Post({PreviewInputKind::Play}, 0);
  ASSERT_TRUE(run.WaitFor([&] { return run.Frames() >= 5; }, 5000));
  run.view->presentDelayMs = 120;  // every present now holds the render thread
  std::atomic<bool> stop{false};
  std::atomic<int64_t> worstNs{0};
  std::thread probe([&] {
    while (!stop.load()) {
      const int64_t t0 = SteadyNowNs();
      (void)run.player->SnapshotJson();
      worstNs = std::max<int64_t>(worstNs.load(), SteadyNowNs() - t0);
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(150));
  const int64_t before = worstNs.load();
  // The same frames: an update in place (as an overlay change), then a capture.
  const Status st = run.player->SetComposition(Silent(MakeSpec({Seg(0, 3'000'000)})));
  const int64_t afterUpdate = worstNs.load();
  const std::string cap = run.player->CaptureFrameJson("");
  stop = true;
  probe.join();
  run.view->presentDelayMs = 0;
  ASSERT_TRUE(st.ok) << st.errorMessage;
  EXPECT_NE(CapturedImage(cap), "") << cap;
  EXPECT_LT(afterUpdate / 1'000'000, 60)
      << "updateComposition held the player lock (before it: " << before / 1'000'000 << " ms)";
  EXPECT_LT(worstNs.load() / 1'000'000, 60) << "captureFrame held the player lock";
  if (!CapturedImage(cap).empty()) {
    sherpa_onnx::image::ImageRegistry::Instance().Release(CapturedImage(cap));
  }
}

TEST(PreviewPlayerCompositor, ALostDecoderSessionIsOpenedAgainAndTheClipPlaysOn) {
  RunOptions o;
  o.loss = std::make_shared<SessionLoss>();
  o.loss->after = 25;
  ViewRun run(o);
  ASSERT_TRUE(run.Attach().ok);
  run.player->Post({PreviewInputKind::Play}, 0);
  EXPECT_TRUE(run.WaitFor([&] { return run.player->state().state == PreviewState::Ended; }, 10000))
      << PreviewStateName(run.player->state().state) << " at " << run.player->state().positionUs
      << ", frames " << run.Frames();
  EXPECT_GT(o.loss->refused.load(), 0) << "the session was lost";
  EXPECT_GE(o.loss->opens.load(), 2) << "the decoder was opened again";
  EXPECT_GE(run.Frames(), 60) << "the picture went on after the loss";
  const std::string snap = run.player->SnapshotJson();
  EXPECT_NE(snap.find("\"fellBack\":false"), std::string::npos) << "no software switch: " << snap;
}

TEST(PreviewPlayerComposition, ALostDecoderSessionIsOpenedAgainAndTheCompositionPlaysOn) {
  if (!compose::HasGpuExportPlatform()) GTEST_SKIP() << "no GPU platform on this host";
  RunOptions o;
  o.loss = std::make_shared<SessionLoss>();
  o.loss->after = 25;
  ViewRun run(o);
  ASSERT_TRUE(run.player->SetComposition(Silent(MakeSpec({Seg(0, 3'000'000)}))).ok);
  ASSERT_TRUE(run.Attach().ok);
  run.player->Post({PreviewInputKind::Play}, 0);
  EXPECT_TRUE(run.WaitFor([&] { return run.player->state().state == PreviewState::Ended; }, 10000))
      << PreviewStateName(run.player->state().state) << " at " << run.player->state().positionUs
      << ", frames " << run.Frames();
  EXPECT_GT(o.loss->refused.load(), 0);
  EXPECT_GE(o.loss->opens.load(), 2);
  EXPECT_GE(run.Frames(), 60);
  const std::string snap = run.player->SnapshotJson();
  EXPECT_NE(snap.find("\"fellBack\":false"), std::string::npos) << snap;
}

namespace {

/** A sound output that plays nothing: enough for the audible readout. */
class NullAudioOutput : public IAudioRenderer {
 public:
  Status Open(int, int) override { return Status::Ok(); }
  void Start() override {}
  void Pause() override {}
  void Flush(uint64_t) override {}
  void SetVolume(float v) override { volume = v; }
  int64_t queuedFrames() const override { return 0; }
  int Write(const float*, int frames, int64_t) override { return frames; }
  void Close() override {}
  float volume = 1.f;
};

}  // namespace

// What keeps a display awake (iOS): only a preview with a sound output, not
// muted, with volume. A clip without sound (no output) is never audible.
TEST(PreviewPlayerAudible, OnlyASoundOutputThatIsNotMutedIsAudible) {
  auto opened = VideoRegistry::Instance().CreateOfflineFromFile(Fixture("mkv_h264_bf_3s.mkv"));
  ASSERT_TRUE(opened.ok());
  PreviewPlayerOptions o;
  o.audioDecision = AudioDecision::Absent;
  PreviewPlayer p("vprev_audible", opened.value, o);
  std::vector<bool> seen;
  p.SetAudibleListener([&seen](bool a) { seen.push_back(a); });
  EXPECT_FALSE(p.AudiblePlayback());
  ASSERT_EQ(seen.size(), 1u);
  EXPECT_FALSE(seen[0]);
  p.SetMuted(true);  // no output: still not audible, no new event
  EXPECT_EQ(seen.size(), 1u);
  p.SetMuted(false);
  p.TakeAudioRenderer(std::make_unique<NullAudioOutput>());
  EXPECT_TRUE(p.AudiblePlayback());
  p.SetMuted(true);
  EXPECT_FALSE(p.AudiblePlayback());
  p.SetMuted(false);
  p.SetVolume(0.f);
  EXPECT_FALSE(p.AudiblePlayback());
  p.SetVolume(0.5f);
  EXPECT_TRUE(p.AudiblePlayback());
  EXPECT_EQ(seen, (std::vector<bool>{false, true, false, true, false, true}));
  p.SetAudibleListener(nullptr);
  p.SetMuted(true);
  EXPECT_EQ(seen.size(), 6u);
  VideoRegistry::Instance().Release(opened.value->id());
}
