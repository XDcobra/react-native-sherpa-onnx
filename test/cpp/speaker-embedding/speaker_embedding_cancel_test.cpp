#include "speaker-embedding-cancel.h"
#include "speaker-embedding-types.h"

#include <gtest/gtest.h>

#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace sherpaonnx::speaker_embedding;

TEST(SpeakerEmbeddingCancel, CancelStopsAnActiveOperation) {
  ScopedOperation op("op-active");
  ASSERT_NE(op.token(), nullptr);
  EXPECT_FALSE(op.token()->IsCancelled());
  CancelRegistry::Instance().Cancel("op-active");
  EXPECT_TRUE(op.token()->IsCancelled());
}

TEST(SpeakerEmbeddingCancel, CancelBeforeBeginStillWins) {
  CancelRegistry::Instance().Cancel("op-early");
  ScopedOperation op("op-early");
  EXPECT_TRUE(op.token()->IsCancelled());
}

TEST(SpeakerEmbeddingCancel, PendingCancelIsConsumedOnce) {
  CancelRegistry::Instance().Cancel("op-once");
  { ScopedOperation first("op-once"); }
  ScopedOperation second("op-once");
  EXPECT_FALSE(second.token()->IsCancelled());
}

TEST(SpeakerEmbeddingCancel, CancelOfAnotherIdDoesNotLeak) {
  ScopedOperation op("op-a");
  CancelRegistry::Instance().Cancel("op-b");
  EXPECT_FALSE(op.token()->IsCancelled());
  ScopedOperation other("op-b");
  EXPECT_TRUE(other.token()->IsCancelled());
}

TEST(SpeakerEmbeddingCancel, ScopeEndUnregisters) {
  const size_t before = CancelRegistry::Instance().ActiveCountForTest();
  { ScopedOperation op("op-scope"); }
  EXPECT_EQ(CancelRegistry::Instance().ActiveCountForTest(), before);
}

TEST(SpeakerEmbeddingCancel, PendingListIsBounded) {
  for (int i = 0; i < 200; ++i) {
    CancelRegistry::Instance().Cancel("flood-" + std::to_string(i));
  }
  // The oldest entries were dropped; the newest one still applies.
  ScopedOperation oldest("flood-0");
  EXPECT_FALSE(oldest.token()->IsCancelled());
  ScopedOperation newest("flood-199");
  EXPECT_TRUE(newest.token()->IsCancelled());
}

TEST(SpeakerEmbeddingCancel, EmptyIdIsNeverCancelled) {
  CancelRegistry::Instance().Cancel("");
  ScopedOperation op("");
  EXPECT_FALSE(op.token()->IsCancelled());
}

TEST(SpeakerEmbeddingCancel, CancelledStatusHasItsOwnCode) {
  const Status st = Status::Fail(kErrCancelled, "cancelled");
  EXPECT_FALSE(st.ok);
  EXPECT_EQ(st.code, "SPEAKER_EMBEDDING_CANCELLED");
}

TEST(SpeakerEmbeddingCancel, FeedInChunksCoversTheRange) {
  std::vector<std::pair<int, int>> calls;
  const bool done = FeedInChunks(10, 100, 40, nullptr, [&](int off, int n) {
    calls.emplace_back(off, n);
  });
  EXPECT_TRUE(done);
  ASSERT_EQ(calls.size(), 3u);
  EXPECT_EQ(calls[0], std::make_pair(10, 40));
  EXPECT_EQ(calls[1], std::make_pair(50, 40));
  EXPECT_EQ(calls[2], std::make_pair(90, 10));
}

TEST(SpeakerEmbeddingCancel, FeedInChunksStopsAtTheNextCheckpoint) {
  ScopedOperation op("op-feed");
  int fed = 0;
  const bool done = FeedInChunks(0, 1000, 100, op.token(), [&](int, int n) {
    fed += n;
    if (fed == 300) CancelRegistry::Instance().Cancel("op-feed");
  });
  EXPECT_FALSE(done);
  EXPECT_EQ(fed, 300);  // stopped before the 4th chunk, not at the end
}

TEST(SpeakerEmbeddingCancel, FeedInChunksCancelledBeforeStartFeedsNothing) {
  CancelRegistry::Instance().Cancel("op-pre");
  ScopedOperation op("op-pre");
  int fed = 0;
  EXPECT_FALSE(
      FeedInChunks(0, 500, 100, op.token(), [&](int, int n) { fed += n; }));
  EXPECT_EQ(fed, 0);
}

TEST(SpeakerEmbeddingCancel, CancelFromAnotherThreadIsSeen) {
  ScopedOperation op("op-thread");
  std::thread t([] { CancelRegistry::Instance().Cancel("op-thread"); });
  t.join();
  EXPECT_TRUE(op.token()->IsCancelled());
}
