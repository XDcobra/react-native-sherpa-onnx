// X-6: the bookkeeping of the iOS background export (continued-processing
// tasks and the export gate), as plain C++.
//
// Built with -DEXPORT_TASK_TRACKER_LEGACY the same tests run on a port of the
// bookkeeping VideoExportBackground.mm had before ExportTaskTracker (the
// first pending entry of any identifier, no completion on expiration, no
// replacement of an export's earlier entry); they fail there (the red log).

#include <atomic>
#include <functional>
#include <map>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#ifndef EXPORT_TASK_TRACKER_LEGACY
#include "encode/ExportTaskTracker.h"
using Tracker = sherpa_onnx::video::ExportTaskTracker;
#else
// The old logic, mapped onto the new interface.
class Tracker {
 public:
  using GateSink = std::function<void(bool)>;
  explicit Tracker(GateSink sink = nullptr) : sink_(std::move(sink)) {}
  void SetActive(bool a) {
    active_ = a;
    Notify();
  }
  uint64_t Begin(const std::string& op, const std::string&, bool gpu, uint64_t* replaced) {
    if (replaced) *replaced = 0;
    const uint64_t t = ++next_;
    entries_[op] = {t, gpu, false, false, false};  // the old entry is just overwritten
    Notify();
    return t;
  }
  uint64_t Launch(const std::string&) {  // identifier ignored
    for (auto& kv : entries_) {
      E& e = kv.second;
      if (!e.launched && !e.ended) {
        e.launched = true;
        if (e.gpu) ++gpu_;
        Notify();
        return e.token;
      }
    }
    return 0;
  }
  bool Expire(uint64_t token) {
    for (auto& kv : entries_) {
      if (kv.second.token == token) {
        if (kv.second.gpu) {
          --gpu_;
          kv.second.gpu = false;
        }
        Notify();
      }
    }
    return false;  // the old handler never completed the task
  }
  uint64_t End(const std::string& op) {
    auto it = entries_.find(op);
    if (it == entries_.end()) return 0;
    E e = it->second;
    entries_.erase(it);
    if (e.gpu) --gpu_;
    Notify();
    return e.launched ? e.token : 0;
  }
  uint64_t RunningTask(const std::string& op) const {
    auto it = entries_.find(op);
    return it != entries_.end() && it->second.launched ? it->second.token : 0;
  }
  int gpuTasks() const { return gpu_; }
  bool gateOpen() const { return active_ || gpu_ > 0; }

 private:
  struct E {
    uint64_t token;
    bool gpu, launched, ended, x;
  };
  void Notify() {
    if (sink_) sink_(active_ || gpu_ > 0);
  }
  GateSink sink_;
  bool active_ = true;
  int gpu_ = 0;
  uint64_t next_ = 0;
  std::map<std::string, E> entries_;
};
#endif

namespace {

TEST(ExportTaskTracker, LaunchMatchesTheRequestedIdentifier) {
  Tracker t;
  uint64_t replaced = 0;
  const uint64_t a = t.Begin("opA", "app.export.a", false, &replaced);
  const uint64_t b = t.Begin("opB", "app.export.b", false, &replaced);
  // The system launches b's task first: it must not be handed to opA.
  EXPECT_EQ(t.Launch("app.export.b"), b);
  EXPECT_EQ(t.Launch("app.export.a"), a);
  EXPECT_EQ(t.RunningTask("opA"), a);
  EXPECT_EQ(t.RunningTask("opB"), b);
}

TEST(ExportTaskTracker, UnknownIdentifierFindsNoExport) {
  Tracker t;
  uint64_t replaced = 0;
  t.Begin("opA", "app.export.a", true, &replaced);
  EXPECT_EQ(t.Launch("app.export.other"), 0u);
  EXPECT_EQ(t.gpuTasks(), 0);
}

TEST(ExportTaskTracker, LaunchAfterTheExportEndedFindsNothing) {
  Tracker t;
  uint64_t replaced = 0;
  t.Begin("opA", "app.export.a", true, &replaced);
  EXPECT_EQ(t.End("opA"), 0u);  // never launched: nothing to complete
  EXPECT_EQ(t.Launch("app.export.a"), 0u);
  EXPECT_EQ(t.gpuTasks(), 0);
}

TEST(ExportTaskTracker, ExpirationCompletesTheTaskOnceAndClosesTheGate) {
  std::vector<bool> gate;
  Tracker t([&](bool open) { gate.push_back(open); });
  uint64_t replaced = 0;
  t.Begin("opA", "app.export.a", true, &replaced);
  const uint64_t task = t.Launch("app.export.a");
  ASSERT_NE(task, 0u);
  t.SetActive(false);
  EXPECT_TRUE(t.gateOpen());  // the GPU task holds it open
  EXPECT_TRUE(t.Expire(task));  // the caller completes the task
  EXPECT_FALSE(t.Expire(task));  // once
  EXPECT_EQ(t.gpuTasks(), 0);
  EXPECT_FALSE(t.gateOpen());
  EXPECT_FALSE(gate.back());
  // The export ends later: its task is already completed.
  EXPECT_EQ(t.End("opA"), 0u);
  EXPECT_EQ(t.gpuTasks(), 0);
}

TEST(ExportTaskTracker, EndCompletesARunningTaskAndReleasesItsGpu) {
  Tracker t;
  uint64_t replaced = 0;
  t.Begin("opA", "app.export.a", true, &replaced);
  const uint64_t task = t.Launch("app.export.a");
  EXPECT_EQ(t.gpuTasks(), 1);
  EXPECT_EQ(t.End("opA"), task);
  EXPECT_EQ(t.gpuTasks(), 0);
  EXPECT_FALSE(t.Expire(task));  // an expiration after the end does nothing
  EXPECT_EQ(t.gpuTasks(), 0);
}

TEST(ExportTaskTracker, ABeginOverARunningTaskDoesNotLeakItsGpuCount) {
  Tracker t;
  uint64_t replaced = 0;
  const uint64_t first = t.Begin("opA", "app.export.a", true, &replaced);
  ASSERT_EQ(t.Launch("app.export.a"), first);
  EXPECT_EQ(t.gpuTasks(), 1);
  const uint64_t second = t.Begin("opA", "app.export.a", true, &replaced);
  EXPECT_EQ(replaced, first);  // the caller completes the replaced task
  EXPECT_EQ(t.gpuTasks(), 0);
  ASSERT_EQ(t.Launch("app.export.a"), second);
  EXPECT_EQ(t.End("opA"), second);
  EXPECT_EQ(t.gpuTasks(), 0);
}

TEST(ExportTaskTracker, TheGateFollowsActiveAndGpuTasks) {
  Tracker t;
  uint64_t replaced = 0;
  EXPECT_TRUE(t.gateOpen());
  t.SetActive(false);
  EXPECT_FALSE(t.gateOpen());
  t.Begin("opA", "app.export.a", false, &replaced);  // a task without the GPU
  t.Launch("app.export.a");
  EXPECT_FALSE(t.gateOpen());
  t.Begin("opB", "app.export.b", true, &replaced);
  t.Launch("app.export.b");
  EXPECT_TRUE(t.gateOpen());
  t.End("opB");
  EXPECT_FALSE(t.gateOpen());
  t.SetActive(true);
  EXPECT_TRUE(t.gateOpen());
}

TEST(ExportTaskTracker, ConcurrentTransitionsKeepTheCountBalanced) {
#ifdef EXPORT_TASK_TRACKER_LEGACY
  GTEST_SKIP() << "the legacy port has no lock";
#else
  std::atomic<int> sinkLast{1};
  Tracker t([&](bool open) { sinkLast = open ? 1 : 0; });
  t.SetActive(false);
  constexpr int kExports = 8;
  constexpr int kRounds = 400;
  std::vector<std::thread> threads;
  for (int i = 0; i < kExports; ++i) {
    threads.emplace_back([&, i] {
      const std::string op = "op" + std::to_string(i);
      const std::string id = "app.export." + std::to_string(i);
      for (int r = 0; r < kRounds; ++r) {
        uint64_t replaced = 0;
        t.Begin(op, id, true, &replaced);
        const uint64_t task = t.Launch(id);
        // The system's expiration and the export's end race.
        std::thread expire([&, task] {
          if (task != 0) t.Expire(task);
        });
        t.End(op);
        expire.join();
      }
    });
  }
  for (auto& th : threads) th.join();
  EXPECT_EQ(t.gpuTasks(), 0);
  EXPECT_FALSE(t.gateOpen());
  EXPECT_EQ(sinkLast.load(), 0);  // the gate the sink saw is the last state
#endif
}

}  // namespace
