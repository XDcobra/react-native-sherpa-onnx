// Host tests of the run tracker (common/SoRunTracker.h), template v2.5: the destroy / re-init quiesce
// cancels every cancellable offline run of an engine id, the cancel sticks (it cannot be wiped by a
// run that has not started), a destroy is never busy, a run without a cancel hook finishes on its
// lease and the re-init then waits for it or answers busy.
#include "SoRunTracker.h"
#include "init/SoEngineRegistry.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <future>
#include <memory>
#include <string>
#include <thread>

using sherpaonnx::SoEngineRegistry;
using sherpaonnx::SoRegistryStatus;
using sherpaonnx::so_run::RunGuard;
using sherpaonnx::so_run::Tracker;

namespace {
using ms = std::chrono::milliseconds;

struct Engine {
  bool loaded = false;
  void release() { loaded = false; }
};

/** A cancellable run like the diarization / TTS / OCR ones: registers first, leases, polls its flag. */
struct FakeRun {
  std::atomic<bool> started{false};
  std::atomic<bool> cancelled{false};
  std::atomic<bool> finished{false};
  std::string code;  // "" = leased and ran, "CANCELLED", or "NOT_FOUND"
};

void RunCancellable(Tracker& tracker, SoEngineRegistry<Engine>& registry, const std::string& id, FakeRun* out) {
  RunGuard run(tracker, id);  // before the lease
  SoRegistryStatus status = SoRegistryStatus::kOk;
  auto lease = registry.acquire(id, &status);
  if (!lease) {
    out->code = "NOT_FOUND";
    out->finished = true;
    return;
  }
  out->started = true;
  while (!run.IsStopped()) std::this_thread::sleep_for(ms(1));
  out->cancelled = true;
  out->code = "CANCELLED";
  out->finished = true;
}

template <class Pred>
bool WaitFor(Pred pred, ms timeout = ms(5000)) {
  const auto end = std::chrono::steady_clock::now() + timeout;
  while (std::chrono::steady_clock::now() < end) {
    if (pred()) return true;
    std::this_thread::sleep_for(ms(1));
  }
  return pred();
}
}  // namespace

TEST(RunTracker, StopAllCancelsEveryRunOfOneInstanceOnly) {
  Tracker tracker;
  RunGuard a1(tracker, "a");
  RunGuard a2(tracker, "a");
  RunGuard b(tracker, "b");
  EXPECT_EQ(tracker.Count("a"), 2u);
  tracker.StopAll("a");
  EXPECT_TRUE(a1.IsStopped());
  EXPECT_TRUE(a2.IsStopped());
  EXPECT_FALSE(b.IsStopped());
}

TEST(RunTracker, CancelOneDiarizationLeavesSiblingAndOtherInstanceRunning) {
  Tracker tracker;
  RunGuard running(tracker, "a", "first");
  RunGuard queued(tracker, "a", "second");
  RunGuard other(tracker, "b", "second");
  RunGuard unnamed(tracker, "a");
  std::promise<void> started;
  auto worker = std::async(std::launch::async, [&] {
    started.set_value();
    return WaitFor([&] { return running.IsStopped(); });
  });
  started.get_future().wait();
  tracker.StopOperation("a", "");
  tracker.StopOperation("a", "second");
  EXPECT_TRUE(queued.IsStopped());
  EXPECT_FALSE(other.IsStopped());
  EXPECT_FALSE(unnamed.IsStopped());
  EXPECT_FALSE(running.IsStopped());
  RunGuard next(tracker, "a", "third");
  tracker.StopOperation("a", "first");
  EXPECT_TRUE(worker.get());
  EXPECT_FALSE(next.IsStopped());
  tracker.StopAll("a");
  EXPECT_TRUE(next.IsStopped());
  EXPECT_FALSE(other.IsStopped());
}

TEST(RunTracker, AStopBeforeTheRunLooksIsNotWiped) {
  // The run registered (queued) and is cancelled before it starts polling: the flag is per run and
  // nothing at the start of the run clears it.
  Tracker tracker;
  RunGuard run(tracker, "a");
  tracker.StopAll("a");
  EXPECT_TRUE(run.IsStopped());
}

TEST(RunTracker, ARunEndsItsRegistrationAndALaterRunStartsClean) {
  Tracker tracker;
  {
    RunGuard first(tracker, "a");
    tracker.StopAll("a");
    EXPECT_TRUE(first.IsStopped());
  }
  EXPECT_EQ(tracker.Count("a"), 0u);
  RunGuard second(tracker, "a");
  EXPECT_FALSE(second.IsStopped());  // a cancel belongs to the runs registered when it came
}

TEST(RunTracker, ALinkedTokenIsCancelledByAStopAlsoOneThatCameFirst) {
  Tracker tracker;
  RunGuard stoppedFirst(tracker, "a");
  tracker.StopAll("a");
  auto late = std::make_shared<sherpaonnx::cancel::CancelToken>();
  stoppedFirst.Link(late);
  EXPECT_TRUE(late->IsCancelled());

  RunGuard running(tracker, "b");
  auto token = std::make_shared<sherpaonnx::cancel::CancelToken>();
  running.Link(token);
  EXPECT_FALSE(token->IsCancelled());
  tracker.StopAll("b");
  EXPECT_TRUE(token->IsCancelled());
}

TEST(RunTracker, AQueuedRunEndsAtOnceThroughItsHookAndNeverStarts) {
  Tracker tracker;
  RunGuard queued(tracker, "a", "op-1");
  std::atomic<int> hookCalls{0};
  queued.run()->SetQueuedStop([&] { ++hookCalls; });
  tracker.StopOperation("op-1");
  EXPECT_EQ(hookCalls.load(), 1);
  EXPECT_FALSE(queued.run()->TryStart());  // the hook already settled it
  tracker.StopAll("a");
  EXPECT_EQ(hookCalls.load(), 1);  // once

  RunGuard head(tracker, "a", "op-2");
  head.run()->SetQueuedStop([&] { ++hookCalls; });
  EXPECT_TRUE(head.run()->TryStart());  // reached the head: a later stop only sets its flag
  tracker.StopOperation("op-2");
  EXPECT_EQ(hookCalls.load(), 1);
  EXPECT_TRUE(head.IsStopped());
}

TEST(RunTracker, DestroyDuringARunCancelsItDeterministicallyAndIsNeverBusy) {
  Tracker tracker;
  SoEngineRegistry<Engine> registry;
  ASSERT_EQ(registry.reinit("a", [](Engine& e) { e.loaded = true; return true; }), SoRegistryStatus::kOk);
  FakeRun run;
  std::thread worker([&] { RunCancellable(tracker, registry, "a", &run); });
  ASSERT_TRUE(WaitFor([&] { return run.started.load(); }));
  // The destroy: quiesce cancels the runs of the id; it answers at once (deferred free).
  const SoRegistryStatus status = registry.remove("a", [&] { tracker.StopAll("a"); });
  EXPECT_EQ(status, SoRegistryStatus::kOk);
  worker.join();
  EXPECT_EQ(run.code, "CANCELLED");
  EXPECT_TRUE(run.cancelled.load());
}

TEST(RunTracker, AReinitCancelsTheRunsThenDrainsInsteadOfWaitingForThem) {
  Tracker tracker;
  SoEngineRegistry<Engine> registry;
  ASSERT_EQ(registry.reinit("a", [](Engine& e) { e.loaded = true; return true; }), SoRegistryStatus::kOk);
  FakeRun run;
  std::thread worker([&] { RunCancellable(tracker, registry, "a", &run); });
  ASSERT_TRUE(WaitFor([&] { return run.started.load(); }));
  const auto began = std::chrono::steady_clock::now();
  const SoRegistryStatus status = registry.reinit(
      "a", [](Engine& e) { e.loaded = true; return true; }, [&] { tracker.StopAll("a"); });
  const auto took = std::chrono::steady_clock::now() - began;
  EXPECT_EQ(status, SoRegistryStatus::kOk);
  EXPECT_LT(took, ms(2000));  // far below the 10 s drain: the run ended on the cancel
  worker.join();
  EXPECT_EQ(run.code, "CANCELLED");
}

TEST(RunTracker, ARunThatStartsAfterTheDestroyIsNotFoundNotCancelled) {
  Tracker tracker;
  SoEngineRegistry<Engine> registry;
  ASSERT_EQ(registry.reinit("a", [](Engine& e) { e.loaded = true; return true; }), SoRegistryStatus::kOk);
  ASSERT_EQ(registry.remove("a", [&] { tracker.StopAll("a"); }), SoRegistryStatus::kOk);
  FakeRun run;
  RunCancellable(tracker, registry, "a", &run);
  EXPECT_EQ(run.code, "NOT_FOUND");
}

TEST(RunTracker, ARunWithoutACancelHookFinishesOnItsLeaseAndTheReinitWaitsForIt) {
  Tracker tracker;
  SoEngineRegistry<Engine> registry;
  ASSERT_EQ(registry.reinit("a", [](Engine& e) { e.loaded = true; return true; }), SoRegistryStatus::kOk);
  std::atomic<bool> leased{false};
  std::atomic<bool> release{false};
  std::atomic<bool> ranToTheEnd{false};
  std::thread worker([&] {
    SoRegistryStatus status = SoRegistryStatus::kOk;
    auto lease = registry.acquire("a", &status);  // no RunGuard: nothing can cancel it
    leased = true;
    while (!release) std::this_thread::sleep_for(ms(1));
    ranToTheEnd = true;
  });
  ASSERT_TRUE(WaitFor([&] { return leased.load(); }));
  auto pending = std::async(std::launch::async, [&] {
    return registry.reinit("a", [](Engine& e) { e.loaded = true; return true; }, [&] { tracker.StopAll("a"); });
  });
  std::this_thread::sleep_for(ms(100));
  EXPECT_EQ(pending.wait_for(ms(0)), std::future_status::timeout);  // waits for the lease (drain)
  release = true;
  worker.join();
  EXPECT_EQ(pending.get(), SoRegistryStatus::kOk);
  EXPECT_TRUE(ranToTheEnd.load());
}
