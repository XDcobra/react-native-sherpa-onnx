#include "preview/SurfaceCodecRenderer.h"

#include <deque>
#include <memory>
#include <vector>

#include <gtest/gtest.h>

using namespace sherpa_onnx::video;
using namespace sherpa_onnx::video::preview;

namespace {

constexpr int64_t kMs = 1'000'000;
constexpr int64_t kFrameUs = 33333;
constexpr int kNever = 100000;  // a decoder that never emits

/**
 * A surface decoder that reorders: it emits nothing until `withhold` packets
 * went in, then one frame per further packet (in order). Its input holds
 * `slots` packets that were queued and not yet emitted and released.
 */
class ReorderPort : public SurfaceCodecPort {
 public:
  ReorderPort(int withhold, int slots) : withhold_(withhold), slots_(slots) {}

  const char* name() const override { return "fake.reorder.decoder"; }

  ssize_t DequeueInput(int64_t) override {
    if (queued_ - released_ >= slots_) return -1;
    return 0;
  }
  size_t InputCapacity(ssize_t) override { return 1 << 20; }
  bool QueueInput(ssize_t, const uint8_t*, size_t size, int64_t ptsUs,
                  uint32_t flags) override {
    if (flags & kPortEndOfStream) {
      eos_ = true;
      return true;
    }
    (void)size;
    ++queued_;
    pts_.push_back(ptsUs);
    return true;
  }
  OutKind DequeueOutput(int64_t, Output* out) override {
    if (withhold_ >= kNever) return OutKind::TryAgain;
    if (eos_ && emitted_ == static_cast<size_t>(queued_) && !eosSent_) {
      eosSent_ = true;
      out->index = 1000;
      out->flags = kPortEndOfStream;
      return OutKind::Buffer;
    }
    const int ready = queued_ - (withhold_ > 0 ? withhold_ - 1 : 0);
    if (static_cast<int>(emitted_) < ready || (eos_ && emitted_ < queued_)) {
      out->index = static_cast<ssize_t>(emitted_);
      out->ptsUs = pts_[emitted_];
      out->flags = 0;
      ++emitted_;
      return OutKind::Buffer;
    }
    return OutKind::TryAgain;
  }
  void ReleaseOutput(ssize_t, bool, int64_t) override { ++released_; }
  void Flush() override {}

  int queued() const { return queued_; }

 private:
  int withhold_;
  int slots_;
  int queued_ = 0;
  int released_ = 0;
  size_t emitted_ = 0;
  bool eos_ = false;
  bool eosSent_ = false;
  std::vector<int64_t> pts_;
};

struct Rig {
  SurfaceCodecRenderer renderer;
  ReorderPort* port = nullptr;
  int64_t nowNs = 10'000 * kMs;
  int failed = 0;
  int shown = 0;
  int64_t firstShownAtNs = -1;
  int64_t submitted = 0;
  int64_t feedStart = 0;

  Rig(int withhold, int slots) {
    renderer.SetClock([this] { return nowNs; });
    renderer.SetPortFactory(
        [this, withhold, slots](const VideoTrackInfo&, Status*)
            -> std::unique_ptr<SurfaceCodecPort> {
          auto p = std::make_unique<ReorderPort>(withhold, slots);
          port = p.get();
          return p;
        });
    renderer.onFailed = [this](Status) { ++failed; };
    renderer.onFrameShown = [this](uint64_t, int64_t) {
      if (shown == 0) firstShownAtNs = nowNs;
      ++shown;
    };
    VideoTrackInfo t;
    t.codec = VideoCodec::H264;
    t.codedWidth = 1280;
    t.codedHeight = 720;
    EXPECT_TRUE(renderer.Configure(t).ok);
    feedStart = nowNs;
  }

  /** One pump of the preview thread: offer up to `burst` packets, then drain. */
  void Tick(int burst, int64_t clockUs) {
    for (int i = 0; i < burst; ++i) {
      if (!renderer.ReadyForMore()) break;
      EncodedPacket pkt;
      pkt.ptsUs = submitted * kFrameUs;
      pkt.flags = submitted == 0 ? kSampleKey : 0;
      // Annex-B so the renderer passes it through untouched.
      pkt.payload = {0, 0, 0, 1, 0x65, 0x88, 0x84};
      auto st = renderer.Submit(pkt, true, 1);
      if (!st.ok) break;
      ++submitted;
    }
    renderer.Drain(clockUs, nowNs, 16'666'666);
    nowNs += 5 * kMs;
  }
};

}  // namespace

class PreviewReorderTest : public ::testing::TestWithParam<int> {};

// The first frame has to come out of a decoder that withholds N packets, and
// the silence watchdog (2 s) must not call it broken meanwhile.
TEST_P(PreviewReorderTest, FirstFrameShownAndWatchdogStaysQuiet) {
  const int n = GetParam();
  Rig rig(n, n + 4);
  // 3 s of preview-thread time at the real 5 ms pump interval.
  for (int i = 0; i < 600; ++i) rig.Tick(8, rig.submitted * kFrameUs);
  EXPECT_EQ(rig.failed, 0);
  ASSERT_GT(rig.shown, 0) << "decoder withholding " << n
                          << " packets never showed a frame";
  EXPECT_GE(rig.port->queued(), n);
  // Fed until it emits: first frame well inside the watchdog window.
  EXPECT_LT(rig.firstShownAtNs - rig.feedStart, 500 * kMs);
}

INSTANTIATE_TEST_SUITE_P(Depth, PreviewReorderTest,
                         ::testing::Values(2, 4, 8, 16));

// Decoder that really is silent: takes every packet, never emits. It is
// reported once, after the packets it was offered and the timeout.
TEST(PreviewWatchdogTest, TrulySilentDecoderIsStillReported) {
  Rig rig(/*withhold=*/kNever, /*slots=*/kNever);
  for (int i = 0; i < 600; ++i) rig.Tick(8, 0);
  EXPECT_EQ(rig.shown, 0);
  EXPECT_EQ(rig.failed, 1);
}

// A decoder whose input fills up with no output at all is broken too.
TEST(PreviewWatchdogTest, DecoderWithFullInputAndNoOutputIsReported) {
  Rig rig(/*withhold=*/kNever, /*slots=*/6);
  for (int i = 0; i < 600; ++i) rig.Tick(8, 0);
  EXPECT_EQ(rig.shown, 0);
  EXPECT_EQ(rig.failed, 1);
}

// A tiny clip: fewer packets than the watchdog's minimum, then end of stream.
TEST(PreviewWatchdogTest, ShortClipThatNeverEmitsIsReportedAfterEos) {
  Rig rig(/*withhold=*/kNever, /*slots=*/kNever);
  for (int i = 0; i < 3; ++i) rig.Tick(1, 0);
  rig.renderer.SignalEos(1);
  for (int i = 0; i < 600; ++i) rig.Tick(0, 0);
  EXPECT_EQ(rig.failed, 1);
}

// The end-of-stream marker is not dropped when the decoder's input is full at
// that moment: Drain offers it again once a slot frees up.
TEST(PreviewEosTest, EosQueuedLateWhenInputWasFull) {
  Rig rig(/*withhold=*/1, /*slots=*/2);
  int eos = 0;
  rig.renderer.onEos = [&](uint64_t) { ++eos; };
  for (int i = 0; i < 2; ++i) {
    EncodedPacket pkt;
    pkt.ptsUs = i * kFrameUs;
    pkt.flags = i == 0 ? kSampleKey : 0;
    pkt.payload = {0, 0, 0, 1, 0x65, 0x88, 0x84};
    ASSERT_TRUE(rig.renderer.Submit(pkt, true, 1).ok);
  }
  rig.renderer.SignalEos(1);  // both input slots are taken: no room for EOS
  for (int i = 0; i < 200; ++i) rig.Tick(0, 2 * kFrameUs);
  EXPECT_EQ(eos, 1);
}

namespace {

/** One input slot with a small capacity; tells whether the slot is free again. */
class SmallInputPort : public SurfaceCodecPort {
 public:
  explicit SmallInputPort(size_t capacity) : capacity_(capacity) {}
  const char* name() const override { return "fake.smallinput.decoder"; }
  ssize_t DequeueInput(int64_t) override {
    if (slotTaken_) return -1;
    slotTaken_ = true;
    return 0;
  }
  size_t InputCapacity(ssize_t) override { return capacity_; }
  bool QueueInput(ssize_t, const uint8_t*, size_t size, int64_t,
                  uint32_t) override {
    if (size > capacity_) return false;  // the slot stays taken, like MediaCodec
    slotTaken_ = false;
    queuedBytes_ += size;
    return true;
  }
  OutKind DequeueOutput(int64_t, Output*) override { return OutKind::TryAgain; }
  void ReleaseOutput(ssize_t, bool, int64_t) override {}
  void Flush() override {}

  bool slotTaken_ = false;
  size_t queuedBytes_ = 0;

 private:
  size_t capacity_;
};

}  // namespace

// A packet larger than the input slot fails, and the slot it dequeued goes back
// to the decoder: the next, fitting packet still finds a free slot.
TEST(PreviewInputSlotTest, OversizedPacketReturnsItsSlot) {
  SurfaceCodecRenderer renderer;
  SmallInputPort* port = nullptr;
  renderer.SetPortFactory(
      [&port](const VideoTrackInfo&,
              Status*) -> std::unique_ptr<SurfaceCodecPort> {
        auto p = std::make_unique<SmallInputPort>(8);
        port = p.get();
        return p;
      });
  VideoTrackInfo t;
  t.codec = VideoCodec::H264;
  t.codedWidth = 640;
  t.codedHeight = 360;
  ASSERT_TRUE(renderer.Configure(t).ok);
  ASSERT_NE(port, nullptr);

  EncodedPacket big;
  big.flags = kSampleKey;
  big.payload = {0, 0, 0, 1, 0x65, 1, 2, 3, 4, 5, 6, 7, 8, 9};  // 14 > 8
  for (int i = 0; i < 3; ++i) {
    const auto st = renderer.Submit(big, true, 1);
    EXPECT_FALSE(st.ok);
    EXPECT_FALSE(port->slotTaken_) << "slot lost after oversized packet " << i;
  }
  EncodedPacket small;
  small.flags = kSampleKey;
  small.payload = {0, 0, 0, 1, 0x65, 0x88};
  EXPECT_TRUE(renderer.Submit(small, true, 1).ok);
  EXPECT_EQ(port->queuedBytes_, 6u);  // the returned slots queued 0 bytes
}

namespace {

/** A port that hands out its input buffer: length-prefixed samples are converted into it. */
class DirectInputPort : public SmallInputPort {
 public:
  DirectInputPort() : SmallInputPort(64) {}
  const char* name() const override { return "fake.directinput.decoder"; }
  uint8_t* InputBuffer(ssize_t, size_t* capacity) override {
    *capacity = buf_.size();
    return buf_.data();
  }
  bool QueueInputFilled(ssize_t, size_t size, int64_t, uint32_t) override {
    slotTaken_ = false;
    filled_.assign(buf_.begin(), buf_.begin() + size);
    ++filledCalls_;
    return true;
  }
  bool QueueInput(ssize_t slot, const uint8_t* d, size_t size, int64_t p, uint32_t f) override {
    ++copyCalls_;
    return SmallInputPort::QueueInput(slot, d, size, p, f);
  }
  std::vector<uint8_t> buf_ = std::vector<uint8_t>(64, 0);
  std::vector<uint8_t> filled_;
  int filledCalls_ = 0;
  int copyCalls_ = 0;
};

}  // namespace

// An AVCC sample goes into the decoder's input buffer once, as Annex-B (no
// intermediate vector, no second copy); an Annex-B sample is copied into it.
TEST(PreviewInputSlotTest, AnAvccSampleIsConvertedIntoTheInputBuffer) {
  SurfaceCodecRenderer renderer;
  DirectInputPort* port = nullptr;
  renderer.SetPortFactory([&port](const VideoTrackInfo&, Status*) -> std::unique_ptr<SurfaceCodecPort> {
    auto p = std::make_unique<DirectInputPort>();
    port = p.get();
    return p;
  });
  VideoTrackInfo t;
  t.codec = VideoCodec::H264;
  t.codedWidth = 640;
  t.codedHeight = 360;
  ASSERT_TRUE(renderer.Configure(t).ok);
  ASSERT_NE(port, nullptr);
  EncodedPacket avcc;
  avcc.flags = kSampleKey;
  avcc.payload = {0, 0, 0, 3, 0x65, 0x88, 0x84, 0, 0, 0, 2, 0x06, 0x05};
  ASSERT_TRUE(renderer.Submit(avcc, true, 1).ok);
  EXPECT_EQ(port->filled_, (std::vector<uint8_t>{0, 0, 0, 1, 0x65, 0x88, 0x84, 0, 0, 0, 1, 0x06, 0x05}));
  EncodedPacket annexb;
  annexb.payload = {0, 0, 0, 1, 0x41, 0x9a};
  ASSERT_TRUE(renderer.Submit(annexb, true, 1).ok);
  EXPECT_EQ(port->filled_, annexb.payload);
  EXPECT_EQ(port->filledCalls_, 2);
  EXPECT_EQ(port->copyCalls_, 0);
  // A sample that does not fit the buffer returns its slot.
  EncodedPacket big;
  big.payload.assign(100, 0x11);
  big.payload[3] = 1;
  EXPECT_FALSE(renderer.Submit(big, true, 1).ok);
  EXPECT_FALSE(port->slotTaken_);
}
