// Host tests of the start-versus-quiesce rule (common/SoStartReservations.h) on the real lease
// registry with fake engines and fake workers: a live pipeline start that reserves before it leases
// never survives a destroy or re-init that began after it (threaded), and a speaker identification
// pipeline that holds an extractor lease and a manager lease ends 'stopped' when either engine is
// destroyed or re-created.
#include "SoStartReservations.h"
#include "init/SoEngineRegistry.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

using sherpaonnx::SoEngineRegistry;
using sherpaonnx::SoPipelineTracker;
using sherpaonnx::SoRegistryStatus;
using sherpaonnx::SoStartReservations;

namespace {
using ms = std::chrono::milliseconds;

struct FakeEngine {
  static inline std::atomic<int> releases{0};
  bool loaded = false;
  bool load() {
    loaded = true;
    return true;
  }
  void release() {
    if (loaded) ++releases;
    loaded = false;
  }
  ~FakeEngine() { release(); }
};
struct FakeManager : FakeEngine {};

template <class Engine>
auto Load() {
  return [](Engine& e) { return e.load(); };
}

/**
 * A fake live worker that holds the leases it was given until it is stopped, like a pipeline
 * worker holds the engine leases of its run. `stop()` is what the quiesce does.
 */
template <class... Leases>
struct FakeWorker {
  explicit FakeWorker(Leases... l) : leases(std::move(l)...) {}
  std::tuple<Leases...> leases;
  std::atomic<bool> running{true};
  std::atomic<bool> stoppedByRequest{false};
  void stop() {
    stoppedByRequest = true;
    end();
  }
  /** The run ended: the leases go back. */
  void end() {
    if (running.exchange(false)) leases = std::tuple<Leases...>();
  }
};

/** The worker registry of a fake platform: pipeline id -> stop hook. */
struct FakeWorkers {
  std::mutex mutex;
  std::map<std::string, std::function<void()>> stops;
  void add(const std::string& id, std::function<void()> stop) {
    std::lock_guard<std::mutex> lock(mutex);
    stops[id] = std::move(stop);
  }
  void stop(const std::string& id) {
    std::function<void()> fn;
    {
      std::lock_guard<std::mutex> lock(mutex);
      auto it = stops.find(id);
      if (it == stops.end()) return;
      fn = it->second;
    }
    fn();
  }
};
}  // namespace

TEST(StartReservations, ReserveReleaseRevoke) {
  SoStartReservations r;
  const auto a = r.reserve("i");
  const auto b = r.reserve("i");
  EXPECT_NE(a, b);
  EXPECT_EQ(r.openCount("i"), 2u);
  EXPECT_TRUE(r.release("i", a));
  EXPECT_FALSE(r.release("i", a));  // once
  EXPECT_EQ(r.revoke("i"), 1u);
  EXPECT_FALSE(r.release("i", b));  // revoked
  EXPECT_EQ(r.revoke("other"), 0u);
}

TEST(StartReservations, ACommitBeforeTheQuiesceIsSeenByIt) {
  SoPipelineTracker t;
  auto r = t.reserve("i");
  EXPECT_TRUE(r.commit("p1"));
  EXPECT_EQ(t.quiesceTarget("i"), "p1");
}

TEST(StartReservations, AQuiesceBetweenReserveAndCommitRevokesTheCommit) {
  SoPipelineTracker t;
  auto r = t.reserve("i");
  EXPECT_EQ(t.quiesceTarget("i"), "");  // it found nothing to stop: the worker is not there yet
  EXPECT_FALSE(r.commit("p1"));
  EXPECT_EQ(t.activeId("i"), "");  // not tracked: the caller stops its own worker
  EXPECT_FALSE(r.commit("p1"));  // a reservation commits once
}

TEST(StartReservations, ADroppedReservationCannotCommitAndOtherIdsAreUntouched) {
  SoPipelineTracker t;
  {
    auto r = t.reserve("i");
    EXPECT_EQ(t.openReservations("i"), 1u);
  }
  EXPECT_EQ(t.openReservations("i"), 0u);
  auto other = t.reserve("j");
  t.quiesceTarget("i");
  EXPECT_TRUE(other.commit("pj"));
}

TEST(StartReservations, TheCommitOfAStartThatReplacedAPipelineTracksTheNewOne) {
  SoPipelineTracker t;
  t.track("i", "old");
  auto r = t.reserve("i");
  EXPECT_EQ(t.activeId("i"), "old");  // a replace reads the active id without revoking
  t.untrack("i", "old");
  EXPECT_TRUE(r.commit("new"));
  EXPECT_EQ(t.activeId("i"), "new");
}

// The start order of every live pipeline: reserve, lease, register, commit. The quiesce of a
// re-init stops what is tracked; a start it overtook stops itself. Whatever the interleaving, the
// re-init is never busy because of a pipeline that nobody stopped.
TEST(StartReservations, AStartRacingAReinitNeverMakesItBusy) {
  using Registry = SoEngineRegistry<FakeEngine>;
  int starts = 0;
  int refused = 0;
  int overtaken = 0;
  for (int round = 0; round < 300; ++round) {
    Registry reg(ms(400));
    ASSERT_EQ(reg.reinit("a", Load<FakeEngine>()), SoRegistryStatus::kOk);
    SoPipelineTracker tracker;
    FakeWorkers workers;
    std::atomic<bool> go{false};
    std::atomic<bool> reinitDone{false};
    std::atomic<int> outcome{0};  // 1 = started and stopped by the quiesce, 2 = refused, 3 = overtaken

    std::thread start([&] {
      while (!go.load()) std::this_thread::yield();
      auto reservation = tracker.reserve("a");
      Registry::Lease lease = reg.acquire("a");
      if (!lease) {
        outcome = 2;  // the slot is closing: the start answers not found (the reservation drops)
        return;
      }
      auto worker = std::make_shared<FakeWorker<Registry::Lease>>(std::move(lease));
      const std::string id = "p" + std::to_string(round);
      workers.add(id, [worker] { worker->stop(); });
      if (!reservation.commit(id)) {
        worker->stop();  // overtaken by the quiesce: stops its own worker
        outcome = 3;
        return;
      }
      outcome = 1;
      // The run goes on until the quiesce stopped it. A quiesce that missed it leaves the lease to
      // the drain, which answers busy after its timeout: the re-init is done then and the run ends.
      const auto deadline = std::chrono::steady_clock::now() + ms(5000);
      while (worker->running.load() && !reinitDone.load() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(ms(1));
      }
      worker->end();
    });
    SoRegistryStatus reinit = SoRegistryStatus::kOk;
    std::thread quiesce([&] {
      while (!go.load()) std::this_thread::yield();
      reinit = reg.reinit("a", Load<FakeEngine>(), [&] {
        const std::string id = tracker.quiesceTarget("a");
        if (!id.empty()) workers.stop(id);
      });
      reinitDone = true;
    });
    go = true;
    start.join();
    quiesce.join();
    EXPECT_EQ(reinit, SoRegistryStatus::kOk) << "round " << round << " outcome " << outcome.load();
    if (outcome == 1) ++starts;
    if (outcome == 2) ++refused;
    if (outcome == 3) ++overtaken;
  }
  EXPECT_EQ(starts + refused + overtaken, 300);
}

// Speaker identification: the live pipeline holds an extractor lease and a manager lease for its
// whole run. A destroy of the manager, a re-create of the manager and a re-init of the extractor
// each stop it (the 'stopped' ending); the engines are released once it ended.
TEST(SpeakerIdentificationLive, ADestroyOfTheManagerStopsThePipelineAndFreesBothAfterIt) {
  using Extractors = SoEngineRegistry<FakeEngine>;
  using Managers = SoEngineRegistry<FakeManager>;
  FakeEngine::releases = 0;
  Extractors extractors(ms(500));
  Managers managers(ms(500));
  ASSERT_EQ(extractors.reinit("e", Load<FakeEngine>()), SoRegistryStatus::kOk);
  ASSERT_EQ(managers.reinit("m", Load<FakeManager>()), SoRegistryStatus::kOk);

  SoPipelineTracker tracker;  // per extractor instance, like SpeakerIdentificationPipelines()
  std::map<std::string, std::string> managerOfInstance;
  FakeWorkers workers;

  auto reservation = tracker.reserve("e");
  managerOfInstance["e"] = "m";
  auto extractor = extractors.acquire("e");
  auto manager = managers.acquire("m");
  ASSERT_TRUE(extractor);
  ASSERT_TRUE(manager);
  auto worker = std::make_shared<FakeWorker<Extractors::Lease, Managers::Lease>>(std::move(extractor), std::move(manager));
  workers.add("sid1", [worker] { worker->stop(); });
  ASSERT_TRUE(reservation.commit("sid1"));

  auto stopForManager = [&](const std::string& managerId) {
    for (const auto& [instance, id] : managerOfInstance) {
      if (id == managerId) {
        const std::string p = tracker.quiesceTarget(instance);
        if (!p.empty()) workers.stop(p);
      }
    }
  };
  // The manager destroy resolves at once, stops the pipeline, and the manager is freed when the
  // pipeline's lease ends (here: when the fake worker is stopped by the quiesce).
  EXPECT_EQ(managers.remove("m", [&] { stopForManager("m"); }), SoRegistryStatus::kOk);
  EXPECT_TRUE(worker->stoppedByRequest.load());
  EXPECT_FALSE(worker->running.load());
  EXPECT_FALSE(managers.acquire("m"));
  EXPECT_TRUE(extractors.acquire("e"));  // the extractor is untouched and no longer leased by the pipeline
  EXPECT_EQ(FakeEngine::releases.load(), 1);  // the manager (FakeManager shares the counter)
}

TEST(SpeakerIdentificationLive, AReCreateOfTheManagerAndAReinitOfTheExtractorEachStopThePipeline) {
  using Extractors = SoEngineRegistry<FakeEngine>;
  using Managers = SoEngineRegistry<FakeManager>;
  Extractors extractors(ms(500));
  Managers managers(ms(500));
  ASSERT_EQ(extractors.reinit("e", Load<FakeEngine>()), SoRegistryStatus::kOk);
  ASSERT_EQ(managers.reinit("m", Load<FakeManager>()), SoRegistryStatus::kOk);
  SoPipelineTracker tracker;
  FakeWorkers workers;
  auto start = [&](const std::string& pid) {
    auto reservation = tracker.reserve("e");
    auto worker = std::make_shared<FakeWorker<Extractors::Lease, Managers::Lease>>(extractors.acquire("e"),
                                                                                    managers.acquire("m"));
    workers.add(pid, [worker] { worker->stop(); });
    EXPECT_TRUE(reservation.commit(pid));
    return worker;
  };
  auto quiesce = [&] {
    const std::string p = tracker.quiesceTarget("e");
    if (!p.empty()) workers.stop(p);
  };

  auto first = start("sid1");
  EXPECT_EQ(managers.reinit("m", Load<FakeManager>(), quiesce), SoRegistryStatus::kOk);  // a manager re-create
  EXPECT_TRUE(first->stoppedByRequest.load());

  auto second = start("sid2");
  EXPECT_EQ(extractors.reinit("e", Load<FakeEngine>(), quiesce), SoRegistryStatus::kOk);  // an extractor re-init
  EXPECT_TRUE(second->stoppedByRequest.load());
}

// A pipeline that ignores the quiesce makes the manager re-create answer busy and keeps both engines.
TEST(SpeakerIdentificationLive, APipelineThatIgnoresTheQuiesceMakesTheManagerReCreateBusy) {
  using Extractors = SoEngineRegistry<FakeEngine>;
  using Managers = SoEngineRegistry<FakeManager>;
  Extractors extractors(ms(100));
  Managers managers(ms(100));
  ASSERT_EQ(extractors.reinit("e", Load<FakeEngine>()), SoRegistryStatus::kOk);
  ASSERT_EQ(managers.reinit("m", Load<FakeManager>()), SoRegistryStatus::kOk);
  auto worker = std::make_shared<FakeWorker<Extractors::Lease, Managers::Lease>>(extractors.acquire("e"),
                                                                                  managers.acquire("m"));
  EXPECT_EQ(managers.reinit("m", Load<FakeManager>(), [] {}), SoRegistryStatus::kBusy);
  EXPECT_TRUE(managers.acquire("m"));  // the old manager still answers
  worker->end();
  EXPECT_EQ(managers.reinit("m", Load<FakeManager>(), [] {}), SoRegistryStatus::kOk);
}
