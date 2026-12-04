#include "decode/CodecCallbackQueue.h"
#include "preview/SurfaceCodecRenderer.h"

#include <atomic>
#include <chrono>
#include <deque>
#include <functional>
#include <memory>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

using namespace sherpa_onnx::video;
using namespace sherpa_onnx::video::preview;

using Kind = CodecCallbackQueue::Kind;

TEST(CodecCallbackQueueTest, InputsComeOutInOrderAndOnce) {
  CodecCallbackQueue q;
  q.OnInput(3);
  q.OnInput(1);
  q.OnInput(3);  // announced twice (a late callback): listed once
  EXPECT_EQ(q.TakeInput(0), 3);
  EXPECT_EQ(q.TakeInput(0), 1);
  EXPECT_EQ(q.TakeInput(0), -1);
}

TEST(CodecCallbackQueueTest, TheInputListenerRunsForEveryNewSlot) {
  CodecCallbackQueue q;
  std::atomic<int> woke{0};
  q.SetInputListener([&woke] { ++woke; });
  q.OnInput(2);
  q.OnInput(5);
  q.OnInput(2);  // a duplicate: listed once, no wake
  EXPECT_EQ(woke.load(), 2);
  q.SetInputListener(nullptr);
  q.OnInput(7);
  EXPECT_EQ(woke.load(), 2);
}

TEST(CodecCallbackQueueTest, OutputBeforeAnyInputOfTheRunIsDropped) {
  CodecCallbackQueue q;
  q.OnOutput(0, 1000, 0, 10);  // nothing was queued: a stale buffer
  CodecCallbackQueue::Output o;
  EXPECT_EQ(q.TakeOutput(0, &o), Kind::Empty);
  EXPECT_EQ(q.droppedStale(), 1);
  q.NoteQueued();
  q.OnOutput(2, 2000, 4, 0);
  ASSERT_EQ(q.TakeOutput(0, &o), Kind::Buffer);
  EXPECT_EQ(o.index, 2);
  EXPECT_EQ(o.ptsUs, 2000);
  EXPECT_EQ(o.flags, 4u);
}

TEST(CodecCallbackQueueTest, FormatChangeKeepsItsPlaceAmongBuffers) {
  CodecCallbackQueue q;
  q.NoteQueued();
  q.OnOutput(0, 0, 0, 1);
  q.OnFormatChanged();
  q.OnOutput(1, 33333, 0, 1);
  CodecCallbackQueue::Output o;
  ASSERT_EQ(q.TakeOutput(0, &o), Kind::Buffer);
  EXPECT_EQ(o.index, 0);
  EXPECT_EQ(q.TakeOutput(0, &o), Kind::FormatChanged);
  ASSERT_EQ(q.TakeOutput(0, &o), Kind::Buffer);
  EXPECT_EQ(o.index, 1);
}

TEST(CodecCallbackQueueTest, ClearDropsEverythingAnnouncedBefore) {
  CodecCallbackQueue q;
  q.NoteQueued();
  q.OnInput(0);
  q.OnOutput(5, 100, 0, 1);
  q.Clear();
  CodecCallbackQueue::Output o;
  EXPECT_EQ(q.TakeInput(0), -1);
  EXPECT_EQ(q.TakeOutput(0, &o), Kind::Empty);
  // A buffer announced after the flush and before any new input is stale.
  q.OnOutput(6, 200, 0, 1);
  EXPECT_EQ(q.TakeOutput(0, &o), Kind::Empty);
}

TEST(CodecCallbackQueueTest, WaitsForTheCallbackThread) {
  CodecCallbackQueue q;
  q.NoteQueued();
  std::thread cb([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    q.OnInput(7);
    q.OnOutput(1, 0, 0, 1);
  });
  EXPECT_EQ(q.TakeInput(2'000'000), 7);
  CodecCallbackQueue::Output o;
  EXPECT_EQ(q.TakeOutput(2'000'000, &o), Kind::Buffer);
  cb.join();
  const auto t0 = std::chrono::steady_clock::now();
  EXPECT_EQ(q.TakeInput(10'000), -1);
  EXPECT_GE(std::chrono::steady_clock::now() - t0, std::chrono::milliseconds(9));
}

TEST(CodecCallbackQueueTest, FatalErrorEndsTheWaits) {
  CodecCallbackQueue q;
  q.OnError(1101, /*fatal=*/false);
  EXPECT_FALSE(q.fatal());
  CodecCallbackQueue::Output o;
  EXPECT_EQ(q.TakeOutput(0, &o), Kind::Empty);
  std::thread cb([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    q.OnError(1100, /*fatal=*/true);
  });
  EXPECT_EQ(q.TakeOutput(5'000'000, &o), Kind::Error);
  EXPECT_EQ(q.TakeInput(5'000'000), -1);
  EXPECT_EQ(q.lastError(), 1100);
  cb.join();
}

namespace {

constexpr int64_t kMs = 1'000'000;
constexpr int64_t kFrameUs = 33333;

/**
 * A decoder in callback mode, as the Android port drives MediaCodec's
 * asynchronous mode: the codec posts its announcements to a callback thread
 * (`pending_`, delivered one step late), the port takes slots and buffers
 * from the queue, and a flush delivers what was posted before it, clears and
 * starts the codec again (which announces every input slot anew).
 */
class AsyncFakePort : public SurfaceCodecPort {
 public:
  explicit AsyncFakePort(int slots) : slots_(slots) { AnnounceAllInputs(); }

  const char* name() const override { return "fake.async.decoder"; }

  ssize_t DequeueInput(int64_t timeoutUs) override { return q_.TakeInput(timeoutUs); }
  size_t InputCapacity(ssize_t) override { return 1 << 20; }
  bool SetInputWake(std::function<void()> fn) override {
    q_.SetInputListener(std::move(fn));
    return true;
  }
  bool QueueInput(ssize_t slot, const uint8_t*, size_t size, int64_t ptsUs,
                  uint32_t flags) override {
    q_.NoteQueued();
    // The codec decodes it (one frame per packet, in order) and frees the slot.
    if (flags & kPortEndOfStream) {
      Post([this, slot] {
        q_.OnOutput(1000, 0, kPortEndOfStream, 0);
        q_.OnInput(static_cast<int32_t>(slot));
      });
    } else if (size > 0) {
      const int32_t out = nextOut_++ % 64;
      ptsOf_[out] = ptsUs;
      Post([this, slot, out, ptsUs] {
        q_.OnOutput(out, ptsUs, 0, 1);
        q_.OnInput(static_cast<int32_t>(slot));
      });
    } else {
      Post([this, slot] { q_.OnInput(static_cast<int32_t>(slot)); });
    }
    return true;
  }
  OutKind DequeueOutput(int64_t timeoutUs, Output* out) override {
    CodecCallbackQueue::Output o;
    switch (q_.TakeOutput(timeoutUs, &o)) {
      case Kind::Buffer:
        out->index = o.index;
        out->ptsUs = o.ptsUs;
        out->flags = o.flags;
        return OutKind::Buffer;
      case Kind::FormatChanged:
        return OutKind::FormatChanged;
      default:
        return OutKind::TryAgain;
    }
  }
  void ReleaseOutput(ssize_t index, bool render, int64_t) override {
    if (render) rendered_.push_back(ptsOf_[static_cast<int32_t>(index) % 64]);
  }
  void Flush() override {
    ++flushes_;
    // Callbacks posted before the flush reach the queue before it returns.
    Deliver();
    q_.Clear();
    AnnounceAllInputs();  // AMediaCodec_start after the flush
  }

  /** The callback thread runs what was posted until now. */
  void Deliver() {
    auto todo = std::move(pending_);
    pending_.clear();
    for (auto& f : todo) f();
  }

  int flushes_ = 0;
  std::vector<int64_t> rendered_;  // pts of the buffers sent to the surface

 private:
  void Post(std::function<void()> f) { pending_.push_back(std::move(f)); }
  void AnnounceAllInputs() {
    for (int i = 0; i < slots_; ++i) Post([this, i] { q_.OnInput(i); });
  }

  int slots_;
  int32_t nextOut_ = 0;
  int64_t ptsOf_[64] = {};
  CodecCallbackQueue q_;
  std::vector<std::function<void()>> pending_;
};

struct AsyncRig {
  SurfaceCodecRenderer renderer;
  AsyncFakePort* port = nullptr;
  int64_t nowNs = 10'000 * kMs;
  int shown = 0;
  int eos = 0;
  int failed = 0;
  int64_t next = 0;  // next packet index of the clip
  int64_t clipFrames;
  bool eosSignaled = false;

  explicit AsyncRig(int64_t frames) : clipFrames(frames) {
    renderer.SetClock([this] { return nowNs; });
    renderer.SetPortFactory([this](const VideoTrackInfo&, Status*)
                                -> std::unique_ptr<SurfaceCodecPort> {
      auto p = std::make_unique<AsyncFakePort>(4);
      port = p.get();
      return p;
    });
    renderer.onFrameShown = [this](uint64_t, int64_t) { ++shown; };
    renderer.onEos = [this](uint64_t) { ++eos; };
    renderer.onFailed = [this](Status) { ++failed; };
    VideoTrackInfo t;
    t.codec = VideoCodec::H264;
    t.codedWidth = 1280;
    t.codedHeight = 720;
    EXPECT_TRUE(renderer.Configure(t).ok);
  }

  /** Seek / loop: flush, then feed from `frame`. */
  void SeekTo(int64_t frame) {
    renderer.Flush(1);
    next = frame;
    eosSignaled = false;
  }

  /** One pump round: feed, drain; the callback thread runs in between. */
  void Tick(int64_t clockUs) {
    port->Deliver();
    for (int i = 0; i < 4 && next < clipFrames; ++i) {
      EncodedPacket pkt;
      pkt.ptsUs = next * kFrameUs;
      pkt.flags = next == 0 ? kSampleKey : 0;
      pkt.payload = {0, 0, 0, 1, 0x65, 0x88, 0x84};
      if (!renderer.Submit(pkt, true, 1).ok) break;
      ++next;
    }
    if (next >= clipFrames && !eosSignaled) {
      renderer.SignalEos(1);
      eosSignaled = true;
    }
    renderer.Drain(clockUs, nowNs, 16'666'666);
    nowNs += 5 * kMs;
  }
};

}  // namespace

// A clip plays to its end, loops with a flush (no new decoder), and plays the
// same frames again; the end of stream is reported once per pass.
TEST(PreviewAsyncCodecTest, LoopsWithAFlushAndShowsEveryFrameEachPass) {
  AsyncRig rig(12);
  AsyncFakePort* first = rig.port;
  for (int pass = 0; pass < 3; ++pass) {
    const int eosBefore = rig.eos;
    for (int i = 0; i < 400 && rig.eos == eosBefore; ++i) {
      rig.Tick(static_cast<int64_t>(rig.shown % 12) * kFrameUs);
    }
    ASSERT_EQ(rig.eos, eosBefore + 1) << "pass " << pass;
    rig.SeekTo(0);
  }
  EXPECT_EQ(rig.port, first) << "the loop re-created the decoder";
  EXPECT_EQ(first->flushes_, 3);
  ASSERT_EQ(rig.shown, 36);
  ASSERT_EQ(first->rendered_.size(), 36u);
  for (size_t i = 0; i < first->rendered_.size(); ++i) {
    EXPECT_EQ(first->rendered_[i], static_cast<int64_t>(i % 12) * kFrameUs) << "frame " << i;
  }
  EXPECT_EQ(rig.failed, 0);
}

// A seek while buffers of the old position are still on their way: none of
// them is shown after the flush, and the first frame shown is the target.
TEST(PreviewAsyncCodecTest, SeekShowsNoBufferOfTheOldPosition) {
  AsyncRig rig(100);
  for (int i = 0; i < 6; ++i) rig.Tick(static_cast<int64_t>(i) * kFrameUs);
  ASSERT_GT(rig.shown, 0);
  // Packets are in flight (posted, not delivered) when the seek flushes.
  rig.SeekTo(50);
  rig.port->rendered_.clear();
  for (int i = 0; i < 20; ++i) rig.Tick(50 * kFrameUs + i * 5000);
  const auto& r = rig.port->rendered_;
  ASSERT_FALSE(r.empty());
  EXPECT_EQ(r.front(), 50 * kFrameUs);
  for (int64_t pts : r) EXPECT_GE(pts, 50 * kFrameUs);
  EXPECT_EQ(rig.eos, 0);
}

// A late callback of a stale buffer (after the flush, before any new input)
// does not reach the renderer.
TEST(PreviewAsyncCodecTest, LateStaleBufferAfterFlushIsIgnored) {
  CodecCallbackQueue q;
  q.NoteQueued();
  q.OnOutput(3, 5 * kFrameUs, kPortEndOfStream, 0);
  q.Clear();
  // The stale end of stream would have looped the clip a second time.
  q.OnOutput(3, 5 * kFrameUs, kPortEndOfStream, 0);
  CodecCallbackQueue::Output o;
  EXPECT_EQ(q.TakeOutput(0, &o), Kind::Empty);
}

// A decoder in callback mode wakes the pump for a free input slot, and the
// renderer says so: the player then needs no poll after a round that fed.
TEST(PreviewInputWakeTest, ACallbackPortWakesThePumpAndTheRendererReportsIt) {
  AsyncRig rig(30);
  EXPECT_FALSE(rig.renderer.WakesPumpOnInput());
  std::atomic<int> woke{0};
  rig.renderer.SetPumpWake([&woke] { ++woke; });
  EXPECT_TRUE(rig.renderer.WakesPumpOnInput());
  rig.port->Deliver();
  EXPECT_GE(woke.load(), 4);  // every announced slot
  rig.renderer.Close();
  EXPECT_FALSE(rig.renderer.WakesPumpOnInput());
}
