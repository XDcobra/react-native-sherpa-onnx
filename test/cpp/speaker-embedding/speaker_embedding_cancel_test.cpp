#include "speaker-embedding-cancel.h"
#include "speaker-embedding-types.h"

#include <gtest/gtest.h>

#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace sherpaonnx::speaker_embedding;
using sherpaonnx::cancel::Early;
using sherpaonnx::cancel::ScopedCancel;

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
  ScopedCancel op("op-feed", Early::kHonour);
  int fed = 0;
  const bool done = FeedInChunks(0, 1000, 100, op.token().get(), [&](int, int n) {
    fed += n;
    if (fed == 300) sherpaonnx::cancel::Cancel("op-feed");
  });
  EXPECT_FALSE(done);
  EXPECT_EQ(fed, 300);  // stopped before the 4th chunk, not at the end
}

TEST(SpeakerEmbeddingCancel, FeedInChunksCancelledBeforeStartFeedsNothing) {
  sherpaonnx::cancel::Cancel("op-pre");
  ScopedCancel op("op-pre", Early::kHonour);
  int fed = 0;
  EXPECT_FALSE(
      FeedInChunks(0, 500, 100, op.token().get(), [&](int, int n) { fed += n; }));
  EXPECT_EQ(fed, 0);
}

TEST(SpeakerEmbeddingCancel, CancelFromAnotherThreadIsSeen) {
  ScopedCancel op("op-thread", Early::kHonour);
  std::thread t([] { sherpaonnx::cancel::Cancel("op-thread"); });
  t.join();
  EXPECT_TRUE(op.IsCancelled());
}
