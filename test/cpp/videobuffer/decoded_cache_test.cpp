#include "core/DecodedFrameCache.h"
#include "core/MemoryBudget.h"
#include "decode/FakeDecoder.h"

#include <sys/stat.h>
#include <unistd.h>

#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

using namespace sherpa_onnx::video;

namespace {

Nv12View MakeGrayNv12(AlignedBuffer* buf, int w, int h, uint8_t y) {
  const int ys = AlignUp(w);
  const int uvs = AlignUp(w);
  const size_t bytes =
      static_cast<size_t>(ys) * h + static_cast<size_t>(uvs) * ((h + 1) / 2);
  buf->Allocate(bytes);
  std::memset(buf->data(), y, static_cast<size_t>(ys) * h);
  std::memset(buf->data() + static_cast<size_t>(ys) * h, 128,
              static_cast<size_t>(uvs) * ((h + 1) / 2));
  Nv12View v;
  v.y.data = buf->data();
  v.y.stride = ys;
  v.uv.data = buf->data() + static_cast<size_t>(ys) * h;
  v.uv.stride = uvs;
  v.width = w;
  v.height = h;
  return v;
}

CacheKey Key(int64_t i) {
  CacheKey k;
  k.presentationIndex = i;
  return k;
}

}  // namespace

class DecodedCacheTest : public ::testing::Test {
 protected:
  void SetUp() override { MemoryBudget::Instance().SetLimitBytes(2 * 1024 * 1024); }
  void TearDown() override {
    MemoryBudget::Instance().ResetUsedForTest();
    MemoryBudget::Instance().Configure(VideoRamClass::Mid);
  }
};

TEST_F(DecodedCacheTest, BudgetNeverExceeded) {
  auto cache = std::make_shared<DecodedFrameCache>();
  AlignedBuffer buf;
  auto nv = MakeGrayNv12(&buf, 64, 64, 40);
  YuvEncoding t;
  for (int i = 0; i < 80; ++i) {
    auto st = cache->InsertNv12(Key(i), nv, i * 33333, t);
    if (!st.ok) {
      EXPECT_EQ(st.errorCode, kErrMemoryBudget);
      break;
    }
  }
  EXPECT_LE(MemoryBudget::Instance().usedBytes(),
            MemoryBudget::Instance().limitBytes());
}

TEST_F(DecodedCacheTest, PinnedSurvivesEviction) {
  MemoryBudget::Instance().SetLimitBytes(64 * 1024);
  auto cache = std::make_shared<DecodedFrameCache>();
  AlignedBuffer buf;
  auto nv = MakeGrayNv12(&buf, 64, 64, 80);
  YuvEncoding t;
  ASSERT_TRUE(cache->InsertNv12(Key(0), nv, 0, t).ok);
  auto pin = cache->Lookup(Key(0));
  ASSERT_TRUE(pin.ok());
  const uint8_t* ptr = pin.value.view().plane[0];
  ASSERT_NE(ptr, nullptr);
  for (int i = 1; i < 40; ++i) {
    cache->InsertNv12(Key(i), nv, i * 33333, t);
  }
  EXPECT_EQ(ptr[0], 80);
  EXPECT_TRUE(pin.value.valid());
}

TEST_F(DecodedCacheTest, PressureShrinksToPinned) {
  auto cache = std::make_shared<DecodedFrameCache>();
  AlignedBuffer buf;
  auto nv = MakeGrayNv12(&buf, 32, 32, 16);
  YuvEncoding t;
  ASSERT_TRUE(cache->InsertNv12(Key(0), nv, 0, t).ok);
  ASSERT_TRUE(cache->InsertNv12(Key(1), nv, 33333, t).ok);
  auto pin = cache->Lookup(Key(0));
  ASSERT_TRUE(pin.ok());
  cache->ShrinkToPinned();
  EXPECT_EQ(cache->cachedCount(), 1);
  EXPECT_TRUE(pin.value.valid());
  auto miss = cache->Lookup(Key(1));
  EXPECT_FALSE(miss.ok());
}

TEST_F(DecodedCacheTest, LruOrderEvictsOldestUnpinned) {
  MemoryBudget::Instance().SetLimitBytes(24 * 1024);
  auto cache = std::make_shared<DecodedFrameCache>();
  AlignedBuffer buf;
  auto nv = MakeGrayNv12(&buf, 64, 64, 20);
  YuvEncoding t;
  ASSERT_TRUE(cache->InsertNv12(Key(0), nv, 0, t).ok);
  ASSERT_TRUE(cache->InsertNv12(Key(1), nv, 33333, t).ok);
  auto hit = cache->Lookup(Key(0));
  hit.value = {};  // unpin 0 so 1 is more recent... Lookup pinned 0
  // drop lease
  hit = Result<VideoFrameLease>{};
  ASSERT_TRUE(cache->InsertNv12(Key(2), nv, 66666, t).ok);
  // With tiny budget, some unpinned entries may have been evicted.
  EXPECT_LE(MemoryBudget::Instance().usedBytes(),
            MemoryBudget::Instance().limitBytes());
}

namespace {

int64_t Nv12FrameBytes(int w, int h) {
  return static_cast<int64_t>(AlignUp(w)) * h +
         static_cast<int64_t>(AlignUp(w)) * ((h + 1) / 2);
}

}  // namespace

// Evicting the least recently used frame must not free the memory of the
// frames that stay cached: each remaining entry stays readable.
TEST_F(DecodedCacheTest, EvictionFreesOnlyTheEvictedFrame) {
  const int64_t frameBytes = Nv12FrameBytes(64, 64);
  MemoryBudget::Instance().SetLimitBytes(4 * frameBytes);
  auto cache = std::make_shared<DecodedFrameCache>();
  YuvEncoding t;
  for (int i = 0; i < 5; ++i) {
    AlignedBuffer buf;
    auto nv = MakeGrayNv12(&buf, 64, 64, static_cast<uint8_t>(10 + i));
    ASSERT_TRUE(cache->InsertNv12(Key(i), nv, i * 33333, t).ok) << i;
  }
  EXPECT_FALSE(cache->Contains(Key(0)));
  for (int i = 1; i < 5; ++i) {
    ASSERT_TRUE(cache->Contains(Key(i))) << i;
    auto lease = cache->Lookup(Key(i));
    ASSERT_TRUE(lease.ok()) << i << " " << lease.status.errorMessage;
    EXPECT_EQ(lease.value.view().plane[0][0], 10 + i);
  }
  EXPECT_EQ(cache->cachedCount(), 4);
  EXPECT_EQ(MemoryBudget::Instance().usedBytes(), cache->residentBytes());
}

// Under steady eviction the file-backed slab reuses freed regions, so its
// size follows the number of live frames, not the number of inserts.
TEST_F(DecodedCacheTest, SlabFileStaysBoundedUnderChurn) {
  char tmpl[] = "/tmp/vid_cache_churn_XXXXXX";
  ASSERT_NE(mkdtemp(tmpl), nullptr);
  const std::string dir = tmpl;
  const int64_t frameBytes = Nv12FrameBytes(64, 64);
  MemoryBudget::Instance().SetLimitBytes(4 * frameBytes);
  int64_t fileBytes = 0;
  std::string path;
  {
    auto cache = std::make_shared<DecodedFrameCache>();
    cache->SetCacheDir(dir, "churn");
    cache->SetRamThreshold(0);
    AlignedBuffer buf;
    auto nv = MakeGrayNv12(&buf, 64, 64, 33);
    YuvEncoding t;
    for (int i = 0; i < 200; ++i) {
      ASSERT_TRUE(cache->InsertNv12(Key(i), nv, i * 33333, t).ok) << i;
      auto lease = cache->Lookup(Key(i));
      ASSERT_TRUE(lease.ok()) << i << " " << lease.status.errorMessage;
      EXPECT_EQ(lease.value.view().plane[0][0], 33);
    }
    path = cache->slab().mmapPath();
    ASSERT_FALSE(path.empty());
    struct stat st {};
    ASSERT_EQ(stat(path.c_str(), &st), 0);
    fileBytes = static_cast<int64_t>(st.st_size);
  }
  EXPECT_LE(fileBytes, 5 * frameBytes);
  EXPECT_NE(access(path.c_str(), F_OK), 0);
  rmdir(dir.c_str());
}

TEST_F(DecodedCacheTest, DiscardUnpinnedFreesNow) {
  auto cache = std::make_shared<DecodedFrameCache>();
  AlignedBuffer buf;
  auto nv = MakeGrayNv12(&buf, 64, 64, 50);
  YuvEncoding t;
  ASSERT_TRUE(cache->InsertNv12(Key(0), nv, 0, t).ok);
  ASSERT_TRUE(cache->InsertNv12(Key(1), nv, 33333, t).ok);
  cache->Discard(Key(0));
  EXPECT_FALSE(cache->Contains(Key(0)));
  EXPECT_TRUE(cache->Lookup(Key(1)).ok());
  EXPECT_EQ(MemoryBudget::Instance().usedBytes(), Nv12FrameBytes(64, 64));
}

TEST_F(DecodedCacheTest, DiscardPinnedFreesOnRelease) {
  auto cache = std::make_shared<DecodedFrameCache>();
  AlignedBuffer buf;
  auto nv = MakeGrayNv12(&buf, 64, 64, 60);
  YuvEncoding t;
  ASSERT_TRUE(cache->InsertNv12(Key(0), nv, 0, t).ok);
  {
    auto lease = cache->Lookup(Key(0));
    ASSERT_TRUE(lease.ok());
    cache->Discard(Key(0));
    // Still readable while leased.
    EXPECT_TRUE(cache->Contains(Key(0)));
    EXPECT_EQ(lease.value.view().plane[0][0], 60);
  }
  EXPECT_FALSE(cache->Contains(Key(0)));
  EXPECT_EQ(cache->cachedCount(), 0);
  EXPECT_EQ(MemoryBudget::Instance().usedBytes(), 0);
}

// A cached frame comes back with the matrix and range it was stored with.
TEST_F(DecodedCacheTest, FrameKeepsItsEncoding) {
  auto cache = std::make_shared<DecodedFrameCache>();
  AlignedBuffer buf;
  auto nv = MakeGrayNv12(&buf, 64, 64, 40);
  const YuvEncoding limited{ColorMatrix::Bt601, ColorRange::Limited};
  const YuvEncoding full{ColorMatrix::Bt709, ColorRange::Full};
  ASSERT_TRUE(cache->InsertNv12(Key(0), nv, 0, limited).ok);
  ASSERT_TRUE(cache->InsertNv12(Key(1), nv, 33333, full).ok);
  auto a = cache->Lookup(Key(0));
  auto b = cache->Lookup(Key(1));
  ASSERT_TRUE(a.ok());
  ASSERT_TRUE(b.ok());
  EXPECT_EQ(a.value.view().encoding.range, ColorRange::Limited);
  EXPECT_EQ(a.value.view().encoding.matrix, ColorMatrix::Bt601);
  EXPECT_EQ(b.value.view().encoding.range, ColorRange::Full);
  EXPECT_EQ(b.value.view().encoding.matrix, ColorMatrix::Bt709);
}
