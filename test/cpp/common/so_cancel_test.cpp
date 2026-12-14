#include "SoCancel.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <string>
#include <thread>
#include <vector>

using namespace sherpaonnx::cancel;

namespace {

/** A registry with a clock the test moves, so the early-cancel TTL needs no sleeping. */
struct Clocked {
  std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
  Registry registry{[this] { return now; }};
};

}  // namespace

TEST(SoCancel, CancelStopsAnActiveOperation) {
  Registry r;
  auto token = r.Register("op", Early::kIgnore);
  EXPECT_FALSE(token->IsCancelled());
  EXPECT_TRUE(r.Cancel("op"));
  EXPECT_TRUE(token->IsCancelled());
  EXPECT_TRUE(r.IsCancelled("op"));
  r.Unregister("op");
  EXPECT_FALSE(r.IsCancelled("op"));
  EXPECT_EQ(r.ActiveCountForTest(), 0u);
}

TEST(SoCancel, EarlyCancelIsAppliedToTheNextHonouringRegister) {
  Registry r;
  EXPECT_FALSE(r.Cancel("early"));
  EXPECT_EQ(r.PendingCountForTest(), 1u);
  auto token = r.Register("early", Early::kHonour);
  EXPECT_TRUE(token->IsCancelled());
  EXPECT_EQ(r.PendingCountForTest(), 0u);
  r.Unregister("early");
  // consumed once: the next run of the id starts clean
  EXPECT_FALSE(r.Register("early", Early::kHonour)->IsCancelled());
}

TEST(SoCancel, ARegisterThatIgnoresEarlyCancelsDropsTheStaleOne) {
  Registry r;
  r.Cancel("resumable");  // a late cancel of an older run of the id
  auto token = r.Register("resumable", Early::kIgnore);
  EXPECT_FALSE(token->IsCancelled());
  EXPECT_EQ(r.PendingCountForTest(), 0u);
  r.Unregister("resumable");
  EXPECT_FALSE(r.Register("resumable", Early::kHonour)->IsCancelled());
}

TEST(SoCancel, ALateCancelAfterUnregisterDoesNotStopTheNextIgnoringRun) {
  Registry r;
  r.Register("run", Early::kIgnore);
  r.Unregister("run");
  r.Cancel("run");
  EXPECT_FALSE(r.Register("run", Early::kIgnore)->IsCancelled());
}

TEST(SoCancel, RegistrationsOfOneIdShareTheTokenUntilTheLastUnregister) {
  Registry r;
  auto a = r.Register("shared", Early::kIgnore);
  auto b = r.Register("shared", Early::kIgnore);
  EXPECT_EQ(a.get(), b.get());
  r.Unregister("shared");
  EXPECT_TRUE(r.Cancel("shared"));  // still active
  EXPECT_TRUE(a->IsCancelled());
  r.Unregister("shared");
  EXPECT_EQ(r.ActiveCountForTest(), 0u);
  EXPECT_FALSE(r.Register("shared", Early::kIgnore)->IsCancelled());  // fresh token
}

TEST(SoCancel, LookupDoesNotRegister) {
  Registry r;
  EXPECT_EQ(r.Lookup("x"), nullptr);
  auto t = r.Register("x", Early::kIgnore);
  EXPECT_EQ(r.Lookup("x").get(), t.get());
  r.Unregister("x");
  EXPECT_EQ(r.ActiveCountForTest(), 0u);
}

TEST(SoCancel, UnregisterOfAnUnknownIdIsIgnored) {
  Registry r;
  r.Unregister("never");
  r.Unregister("");
  EXPECT_EQ(r.ActiveCountForTest(), 0u);
}

TEST(SoCancel, PendingListIsBoundedAndDropsTheOldest) {
  Registry r;
  for (int i = 0; i < 65; ++i) r.Cancel("flood-" + std::to_string(i));
  EXPECT_EQ(r.PendingCountForTest(), Registry::kMaxEarlyPending);
  EXPECT_FALSE(r.Register("flood-0", Early::kHonour)->IsCancelled());  // the 65th dropped it
  EXPECT_TRUE(r.Register("flood-1", Early::kHonour)->IsCancelled());
  EXPECT_TRUE(r.Register("flood-64", Early::kHonour)->IsCancelled());
}

TEST(SoCancel, EarlyCancelExpiresAfterTheTtl) {
  Clocked c;
  c.registry.Cancel("stale");
  c.registry.Cancel("fresh-enough");
  c.now += Registry::kEarlyTtl - std::chrono::seconds(1);
  EXPECT_TRUE(c.registry.Register("fresh-enough", Early::kHonour)->IsCancelled());
  c.now += std::chrono::seconds(1);  // "stale" is now kEarlyTtl old
  EXPECT_FALSE(c.registry.Register("stale", Early::kHonour)->IsCancelled());
  EXPECT_EQ(c.registry.PendingCountForTest(), 0u);
}

TEST(SoCancel, ARepeatedEarlyCancelRefreshesTheTtl) {
  Clocked c;
  c.registry.Cancel("again");
  c.now += std::chrono::seconds(50);
  c.registry.Cancel("again");
  c.now += std::chrono::seconds(50);
  EXPECT_TRUE(c.registry.Register("again", Early::kHonour)->IsCancelled());
}

TEST(SoCancel, ExpiredEntriesDoNotCountAgainstTheBound) {
  Clocked c;
  for (int i = 0; i < 64; ++i) c.registry.Cancel("old-" + std::to_string(i));
  c.now += Registry::kEarlyTtl;
  c.registry.Cancel("new");
  EXPECT_EQ(c.registry.PendingCountForTest(), 1u);
  EXPECT_TRUE(c.registry.Register("new", Early::kHonour)->IsCancelled());
}

TEST(SoCancel, EmptyIdIsIsolated) {
  Registry r;
  EXPECT_FALSE(r.Cancel(""));
  auto a = r.Register("", Early::kHonour);
  auto b = r.Register("", Early::kHonour);
  EXPECT_NE(a.get(), b.get());
  EXPECT_FALSE(a->IsCancelled());
  EXPECT_EQ(r.ActiveCountForTest(), 0u);
  EXPECT_EQ(r.PendingCountForTest(), 0u);
  EXPECT_FALSE(r.IsCancelled(""));
}

TEST(SoCancel, CancelGroupEndsOnlyThatGroup) {
  Registry r;
  auto d1 = r.Register("d1", Early::kIgnore, Group::kDecode);
  auto d2 = r.Register("d2", Early::kIgnore, Group::kDecode);
  auto other = r.Register("o", Early::kIgnore);
  r.CancelGroup(Group::kNone);
  EXPECT_FALSE(other->IsCancelled());
  r.CancelGroup(Group::kDecode);
  EXPECT_TRUE(d1->IsCancelled());
  EXPECT_TRUE(d2->IsCancelled());
  EXPECT_FALSE(other->IsCancelled());
}

TEST(SoCancel, ScopedCancelUnregistersAtTheEndOfTheScope) {
  const size_t before = Registry::Instance().ActiveCountForTest();
  {
    ScopedCancel op("scoped-op", Early::kIgnore);
    EXPECT_EQ(Registry::Instance().ActiveCountForTest(), before + 1);
    Cancel("scoped-op");
    EXPECT_TRUE(op.IsCancelled());
    EXPECT_TRUE(op.flag()->load());
  }
  EXPECT_EQ(Registry::Instance().ActiveCountForTest(), before);
}

TEST(SoCancel, LeaseKeepsTheFlagAliveAndReleasesTheId) {
  const int64_t handle = AcquireLease("lease-op", Early::kIgnore, Group::kDecode);
  ASSERT_NE(handle, 0);
  std::atomic<bool>* flag = LeaseFlag(handle);
  ASSERT_NE(flag, nullptr);
  EXPECT_FALSE(flag->load());
  CancelGroup(Group::kDecode);
  EXPECT_TRUE(flag->load());
  ReleaseLease(handle);
  EXPECT_EQ(Lookup("lease-op"), nullptr);
  EXPECT_EQ(LeaseFlag(0), nullptr);
  ReleaseLease(0);
}

TEST(SoCancel, ClosingALeaseTwiceEndsItsRegistrationOnce) {
  // Two leases of one id: a repeated close of the first must not end the second one's.
  auto* first = new Lease{"twice-op", Register("twice-op", Early::kIgnore)};
  const int64_t second = AcquireLease("twice-op", Early::kIgnore);
  first->Release();
  first->Release();  // idempotent: the registration of `second` stays
  EXPECT_NE(Lookup("twice-op"), nullptr);
  ReleaseLease(second);
  EXPECT_EQ(Lookup("twice-op"), nullptr);
  delete first;
}

TEST(SoCancel, AReleasedLeaseNoLongerReportsACancel) {
  const int64_t handle = AcquireLease("closed-op", Early::kIgnore);
  auto* lease = reinterpret_cast<Lease*>(handle);
  Cancel("closed-op");
  EXPECT_TRUE(lease->IsCancelled());
  lease->Release();
  EXPECT_FALSE(lease->IsCancelled());
  ReleaseLease(handle);
}

TEST(SoCancel, RegisterIfAbsentLeavesAnActiveIdToItsOwner) {
  Registry r;
  EXPECT_TRUE(r.RegisterIfAbsent("once-op", Early::kIgnore));
  EXPECT_FALSE(r.RegisterIfAbsent("once-op", Early::kIgnore));
  r.Unregister("once-op");  // the one registration made
  EXPECT_EQ(r.Lookup("once-op"), nullptr);
  EXPECT_FALSE(r.RegisterIfAbsent("", Early::kIgnore));
}

TEST(SoCancel, ConcurrentRegisterCancelUnregisterOfDistinctIds) {
  Registry r;
  constexpr int kThreads = 8;
  constexpr int kPerThread = 400;
  std::atomic<int> cancelledSeen{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      for (int i = 0; i < kPerThread; ++i) {
        const std::string id = "op-" + std::to_string(t) + "-" + std::to_string(i);
        auto token = r.Register(id, Early::kHonour);
        std::thread canceller([&] { r.Cancel(id); });
        canceller.join();
        if (token->IsCancelled()) ++cancelledSeen;
        r.Unregister(id);
      }
    });
  }
  for (auto& th : threads) th.join();
  EXPECT_EQ(cancelledSeen.load(), kThreads * kPerThread);
  EXPECT_EQ(r.ActiveCountForTest(), 0u);
  EXPECT_LE(r.PendingCountForTest(), Registry::kMaxEarlyPending);
}

TEST(SoCancel, CancelRacingARegisterNeverLosesTheCancel) {
  // The cancel either hits the active token or is kept for the honouring register.
  for (int i = 0; i < 300; ++i) {
    Registry r;
    const std::string id = "race-" + std::to_string(i);
    std::thread canceller([&] { r.Cancel(id); });
    auto token = r.Register(id, Early::kHonour);
    canceller.join();
    EXPECT_TRUE(token->IsCancelled()) << i;
    r.Unregister(id);
  }
}
