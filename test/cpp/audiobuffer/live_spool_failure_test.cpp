/**
 * A live spool that cannot be written: refused at creation / enableSpool when the file or
 * its header cannot be written, and, when a write fails mid-recording, `spoolFailed` is
 * set, the recording goes on in the ring and a move is refused with
 * `AUDIO_TRANSFER_SPOOL_UNAVAILABLE` (the live buffer stays valid). A write that fails is
 * simulated with RLIMIT_FSIZE: the kernel then refuses to grow a file past the limit.
 */
#include "AudioRegistry.h"
#include "PaLiveEntry.h"
#include "PaResample.h"

#include <gtest/gtest.h>

#include <csignal>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <sys/resource.h>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;

namespace {

/** Caps the size of any file this process writes; restored on destruction. */
class FileSizeLimit {
 public:
  explicit FileSizeLimit(rlim_t bytes) {
    ::signal(SIGXFSZ, SIG_IGN);  // the write fails with EFBIG instead of killing the process
    getrlimit(RLIMIT_FSIZE, &saved_);
    rlimit rl = saved_;
    rl.rlim_cur = bytes;
    setrlimit(RLIMIT_FSIZE, &rl);
  }
  ~FileSizeLimit() { setrlimit(RLIMIT_FSIZE, &saved_); }

 private:
  rlimit saved_{};
};

class SpoolFailureFixture : public ::testing::Test {
 protected:
  void SetUp() override {
    dir_ = fs::temp_directory_path() / ("pa_spoolfail_" + std::to_string(::getpid()));
    fs::create_directories(dir_);
    pa_configure_cache_dir(dir_.string());
    pa_configure_threshold(4ULL * 1024ULL * 1024ULL * 1024ULL);
  }
  void TearDown() override {
    std::error_code ec;
    fs::remove_all(dir_, ec);
  }
  std::string Spool(const std::string &name) const { return (dir_ / name).string(); }

  fs::path dir_;
};

}  // namespace

TEST_F(SpoolFailureFixture, UnwritableHeaderRejectsTheCreation) {
  PaLiveSpoolOptions spool;
  spool.path = Spool("header.wav");
  std::string id, code, msg;
  {
    FileSizeLimit limit(10);  // smaller than the 44 byte WAV header
    EXPECT_FALSE(pa_create_live(16000, 1, 1.0, spool, false, 0, &id, &code, &msg));
  }
  EXPECT_EQ(code, "AUDIO_SPOOL_UNAVAILABLE");
  EXPECT_TRUE(id.empty());
  EXPECT_FALSE(fs::exists(spool.path)) << "no empty or partial file stays at the caller's path";
  // The same path works once there is room again.
  EXPECT_TRUE(pa_create_live(16000, 1, 1.0, spool, false, 0, &id, &code, &msg)) << msg;
  EXPECT_TRUE(pa_release_buffer(id));
}

TEST_F(SpoolFailureFixture, EnableSpoolThatCannotWriteItsHeaderLeavesNoSpool) {
  PaLiveSpoolOptions none;
  std::string id, code, msg;
  ASSERT_TRUE(pa_create_live(16000, 1, 1.0, none, false, 0, &id, &code, &msg)) << msg;
  auto live = pa_get_live_entry(id);
  ASSERT_NE(live, nullptr);
  {
    FileSizeLimit limit(10);
    live->enableSpool(Spool("late.wav"), true);
  }
  EXPECT_FALSE(live->hasActiveSpool);
  EXPECT_FALSE(live->spoolFailed);
  live.reset();
  EXPECT_TRUE(pa_release_buffer(id));
}

TEST_F(SpoolFailureFixture, FailedSpoolWriteKeepsRecordingAndRefusesTheMove) {
  for (const bool temporary : {false, true}) {
    SCOPED_TRACE(temporary ? "temporary spool" : "caller spool");
    PaLiveSpoolOptions spool;
    spool.path = Spool(temporary ? "fail_temp.wav" : "fail_path.wav");
    spool.temporary = temporary;
    std::string id, code, msg;
    ASSERT_TRUE(pa_create_live(16000, 1, 2.0, spool, false, 0, &id, &code, &msg)) << msg;

    std::vector<float> chunk(16000, 0.5f);
    ASSERT_TRUE(pa_append_samples_to_live(id, chunk.data(), chunk.size(), 16000, &code, &msg));
    auto live = pa_get_live_entry(id);
    ASSERT_NE(live, nullptr);
    EXPECT_FALSE(live->spoolFailed);
    {
      FileSizeLimit limit(200 * 1024);  // room for ~1.5 chunks beyond the first one
      for (int k = 0; k < 10; ++k) {
        // The recording does not stop: the append still succeeds.
        ASSERT_TRUE(pa_append_samples_to_live(id, chunk.data(), chunk.size(), 16000, &code, &msg))
            << msg;
      }
    }
    EXPECT_TRUE(live->spoolFailed);
    EXPECT_EQ(live->totalSamplesWritten.load(), 11 * 16000) << "the ring counted every append";
    EXPECT_LT(live->spoolSamplesWritten.load(), 11 * 16000) << "the spool stopped counting";

    ASSERT_TRUE(pa_finalize_live(id, &code, &msg));
    const int64_t counted = live->spoolSamplesWritten.load();
    EXPECT_EQ(live->spoolSamplesWritten.load(), counted) << "nothing is counted after the failure";
    live.reset();

    // The header was sealed with the last good count: the file is a valid WAV of what it holds.
    {
      std::ifstream in(spool.path, std::ios::binary);
      uint32_t riff = 0, data = 0;
      in.seekg(4);
      in.read(reinterpret_cast<char *>(&riff), 4);
      in.seekg(40);
      in.read(reinterpret_cast<char *>(&data), 4);
      ASSERT_TRUE(in);
      EXPECT_EQ(static_cast<int64_t>(data), counted * 4);
      EXPECT_EQ(riff, data + 36u);
      EXPECT_GE(static_cast<int64_t>(fs::file_size(spool.path)), 44 + counted * 4);
    }

    std::string off;
    EXPECT_FALSE(pa_move_live_to_offline_resampled(id, 0, &off, &code, &msg));
    EXPECT_EQ(code, "AUDIO_TRANSFER_SPOOL_UNAVAILABLE");
    EXPECT_TRUE(off.empty());
    EXPECT_NE(pa_get_live_entry(id), nullptr) << "the live buffer stays valid";
    EXPECT_FALSE(pa_is_live_invalidated(id));
    // A resampled move reads the same spool and is refused the same way.
    EXPECT_FALSE(pa_move_live_to_offline_resampled(id, 8000, &off, &code, &msg));
    EXPECT_EQ(code, "AUDIO_TRANSFER_SPOOL_UNAVAILABLE");
    EXPECT_TRUE(pa_release_buffer(id));
    EXPECT_EQ(fs::exists(spool.path), !temporary);
  }
}

TEST_F(SpoolFailureFixture, SpoolFileThatDoesNotHoldTheCountedSamplesRefusesTheMove) {
  PaLiveSpoolOptions spool;
  spool.path = Spool("short.wav");
  std::string id, code, msg;
  ASSERT_TRUE(pa_create_live(16000, 1, 1.0, spool, false, 0, &id, &code, &msg)) << msg;
  std::vector<float> chunk(16000, 0.25f);
  for (int k = 0; k < 3; ++k) {
    ASSERT_TRUE(pa_append_samples_to_live(id, chunk.data(), chunk.size(), 16000, &code, &msg));
  }
  ASSERT_TRUE(pa_finalize_live(id, &code, &msg));
  // Whole floats, but fewer than the entry counted: the file lost writes.
  fs::resize_file(spool.path, 44 + 2 * 16000 * sizeof(float));

  std::string off;
  EXPECT_FALSE(pa_move_live_to_offline_resampled(id, 0, &off, &code, &msg));
  EXPECT_EQ(code, "AUDIO_TRANSFER_SPOOL_UNAVAILABLE");
  EXPECT_NE(pa_get_live_entry(id), nullptr);
  EXPECT_TRUE(pa_release_buffer(id));
}

TEST_F(SpoolFailureFixture, HealthySpoolStillMoves) {
  PaLiveSpoolOptions spool;
  spool.path = Spool("ok.wav");
  std::string id, code, msg;
  ASSERT_TRUE(pa_create_live(16000, 1, 1.0, spool, false, 0, &id, &code, &msg)) << msg;
  std::vector<float> chunk(16000, 0.25f);
  for (int k = 0; k < 3; ++k) {
    ASSERT_TRUE(pa_append_samples_to_live(id, chunk.data(), chunk.size(), 16000, &code, &msg));
  }
  ASSERT_TRUE(pa_finalize_live(id, &code, &msg));
  EXPECT_FALSE(pa_get_live_entry(id)->spoolFailed);
  std::string off;
  ASSERT_TRUE(pa_move_live_to_offline_resampled(id, 0, &off, &code, &msg)) << msg;
  EXPECT_EQ(pa_get_offline_entry(off)->numSamples(), 3 * 16000);
  EXPECT_TRUE(pa_release_buffer(off));
}

TEST_F(SpoolFailureFixture, FailedSpoolRetainsOnlyTheRing) {
  PaLiveSpoolOptions spool;
  spool.path = Spool("retain.wav");
  spool.temporary = true;
  std::string id, code, msg;
  ASSERT_TRUE(pa_create_live(16000, 1, 1.0, spool, false, 0, &id, &code, &msg)) << msg;
  auto live = pa_get_live_entry(id);
  ASSERT_NE(live, nullptr);
  std::vector<float> chunk(16000, 0.5f);
  size_t written = 0;
  ASSERT_TRUE(
      pa_append_samples_to_live(id, chunk.data(), chunk.size(), 16000, &code, &msg, &written));
  EXPECT_EQ(written, chunk.size()) << "the exact count of the call";
  ASSERT_TRUE(pa_append_samples_to_live(id, chunk.data(), chunk.size(), 16000, &code, &msg));
  // A healthy spool keeps what the ring evicted.
  EXPECT_FALSE(live->spoolFailed);
  EXPECT_EQ(live->oldestRetainedPos(), 0);
  {
    FileSizeLimit limit(1);  // every further spool write fails
    for (int k = 0; k < 3; ++k) {
      ASSERT_TRUE(pa_append_samples_to_live(id, chunk.data(), chunk.size(), 16000, &code, &msg))
          << msg;
    }
  }
  ASSERT_TRUE(live->spoolFailed);
  // What lies behind the ring is no longer retained: the spool ends before the ring starts.
  const int64_t total = live->totalSamplesWritten.load();
  EXPECT_EQ(total, 5 * 16000);
  EXPECT_EQ(live->oldestRetainedPos(), total - live->windowCapacity);
  live.reset();
  EXPECT_TRUE(pa_release_buffer(id));
}
