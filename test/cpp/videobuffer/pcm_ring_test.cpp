#include "preview/PcmRing.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

using namespace sherpa_onnx::video::preview;

TEST(PcmRing, WrapFullEmpty) {
  PcmRing ring;
  ring.Configure(48000, 2, 20);
  EXPECT_GT(ring.availableWrite(), 0);
  EXPECT_EQ(ring.availableRead(), 0);
  std::vector<float> in(256, 0.5f);
  ASSERT_TRUE(ring.Write(in.data(), 128, 0));
  EXPECT_EQ(ring.availableRead(), 128);
  std::vector<float> out(256, 0);
  int64_t pts = -1;
  EXPECT_EQ(ring.Read(out.data(), 128, &pts), 128);
  EXPECT_EQ(pts, 0);
  EXPECT_EQ(ring.availableRead(), 0);
}

TEST(PcmRing, PtsAdvances) {
  PcmRing ring;
  ring.Configure(1000, 1, 100);
  float x[10] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
  ASSERT_TRUE(ring.Write(x, 10, 0));
  float y[10];
  int64_t pts = 0;
  ring.Read(y, 10, &pts);
  EXPECT_EQ(pts, 0);
  ASSERT_TRUE(ring.Write(x, 10, 10000));
  ring.Read(y, 5, &pts);
  EXPECT_GE(pts, 10000);
}

TEST(PcmRing, SpscStress) {
  PcmRing ring;
  ring.Configure(48000, 1, 50);
  std::atomic<bool> done{false};
  std::thread w([&] {
    float x[64] = {};
    int64_t pts = 0;
    for (int i = 0; i < 200; ++i) {
      while (!ring.Write(x, 32, pts)) {
        std::this_thread::yield();
      }
      pts += 666;
    }
    done = true;
  });
  float y[64];
  int got = 0;
  while (!done || ring.availableRead() > 0) {
    int64_t pts = 0;
    got += ring.Read(y, 32, &pts);
    std::this_thread::yield();
  }
  w.join();
  EXPECT_GT(got, 0);
}

// The time of a block is its frame count from the start, divided once. Adding the
// truncated duration of every block lost up to a microsecond per block (62 ppm at
// 512 frames and 48 kHz: 37.5 ms over ten minutes).
TEST(PcmRing, BlockTimesDoNotDriftOverTenMinutes) {
  PcmRing ring;
  ring.Configure(48000, 2, 500);
  std::vector<float> block(512 * 2, 0.f);
  const int64_t totalFrames = 48000LL * 600;
  int64_t written = 0;
  int64_t read = 0;
  int64_t worstUs = 0;
  ASSERT_TRUE(ring.Write(block.data(), 512, 100000));  // the stream starts at 100 ms
  ASSERT_TRUE(ring.Write(block.data(), 512, 0));       // always one block ahead
  written = 1024;
  while (read < totalFrames) {
    int64_t pts = 0;
    const int n = ring.Read(block.data(), 512, &pts);
    ASSERT_EQ(n, 512);
    const int64_t exactUs = 100000 + (read * 1000000LL) / 48000;
    worstUs = std::max<int64_t>(worstUs, std::llabs(pts - exactUs));
    read += n;
    // a continuous stream: the ring never runs empty, so the start time is not re-based
    ASSERT_TRUE(ring.Write(block.data(), 512, 0));
    written += 512;
  }
  EXPECT_LE(worstUs, 1);
}

// Blocks of different sizes, read in odd counts: still the frame count.
TEST(PcmRing, BlockTimesFollowTheFrameCountForOddReads) {
  PcmRing ring;
  ring.Configure(44100, 1, 500);
  std::vector<float> data(1000, 0.f);
  ASSERT_TRUE(ring.Write(data.data(), 1000, 5000));
  int64_t read = 0;
  int64_t worstUs = 0;
  for (int i = 0; i < 100000; ++i) {
    int64_t pts = 0;
    const int want = 1 + (i * 7) % 97;
    const int n = ring.Read(data.data(), want, &pts);
    if (n == 0) {
      ASSERT_TRUE(ring.Write(data.data(), 1000, 0));
      continue;
    }
    worstUs = std::max<int64_t>(worstUs, std::llabs(pts - (5000 + (read * 1000000LL) / 44100)));
    read += n;
    if (ring.availableRead() < 200) ASSERT_TRUE(ring.Write(data.data(), 800, 0));
  }
  EXPECT_LE(worstUs, 1);
}
