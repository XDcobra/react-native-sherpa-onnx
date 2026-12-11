#include <gtest/gtest.h>

#include "sherpa-onnx-online-stt-tail-padding.h"

namespace {

using sherpaonnx::OnlineSttTailPadSamples;

TEST(OnlineSttTailPadSamples, FamilyWithoutChunkSizeGetsTheUpstreamDefault) {
  EXPECT_EQ(OnlineSttTailPadSamples(16000, 0), 12800u);  // 0.8 s
  EXPECT_EQ(OnlineSttTailPadSamples(16000, -1), 12800u);
}

TEST(OnlineSttTailPadSamples, SmallChunkModelKeepsTheDefaultFloor) {
  // T = 45 needs (45 + 2) * 10 ms = 0.47 s, below the 0.8 s floor.
  EXPECT_EQ(OnlineSttTailPadSamples(16000, 45), 12800u);
  EXPECT_EQ(OnlineSttTailPadSamples(16000, 77), 12800u);  // 0.79 s
}

TEST(OnlineSttTailPadSamples, LargeChunkModelPadsAWholeChunk) {
  // Kroko: T = 141 -> (141 + 2) * 10 ms = 1.43 s.
  EXPECT_EQ(OnlineSttTailPadSamples(16000, 141), 22880u);
  EXPECT_EQ(OnlineSttTailPadSamples(8000, 141), 11440u);
}

TEST(OnlineSttTailPadSamples, InvalidSampleRateGivesNoPadding) {
  EXPECT_EQ(OnlineSttTailPadSamples(0, 141), 0u);
}

TEST(OnlineSttTailPadSamples, PaddedInputAlwaysFillsOneEncoderChunk) {
  // Frames of the front end (snip_edges off, flushed): (samples + shift / 2) / shift.
  const int32_t T = 141;
  const size_t pad = OnlineSttTailPadSamples(16000, T);
  for (size_t n : {size_t{0}, size_t{4800}, size_t{21649}, size_t{22640}, size_t{23891}}) {
    const size_t frames = (n + pad + 80) / 160;
    EXPECT_GT(frames, static_cast<size_t>(T)) << "n=" << n;  // processed(0) + T < frames
  }
}

TEST(ClampTimestampsToInputEnd, TokensInsideThePaddingEndAtTheInputEnd) {
  // 1.0 s of real input at 16 kHz; the recognizer placed the last tokens in the padding.
  std::vector<int64_t> ts = {0, 400000, 990000, 1000000, 1200000, 1900000};
  sherpaonnx::ClampTimestampsToInputEnd(ts, 16000, 16000);
  const std::vector<int64_t> expected = {0, 400000, 990000, 1000000, 1000000, 1000000};
  EXPECT_EQ(ts, expected);
}

TEST(ClampTimestampsToInputEnd, InvalidSampleRateLeavesTheTimestamps) {
  std::vector<int64_t> ts = {5, 2000000};
  sherpaonnx::ClampTimestampsToInputEnd(ts, 16000, 0);
  EXPECT_EQ(ts[1], 2000000);
}

}  // namespace
