/**
 * An offline buffer that maps a caller's file (the path spool of a finished live recording,
 * adopted instead of copied): the file is registered by (device, inode); the SDK unlinks it
 * before it truncates the same path (a new recording, a save to that path), so the buffer keeps
 * the old inode; a change in place from outside (same inode, new size or mtime) rejects the
 * buffer's reads with AUDIO_BUFFER_SOURCE_MODIFIED; deleting, moving or replacing the path
 * does not matter. Files the SDK owns (temporary spools) are not checked.
 */
#include "AudioRegistry.h"
#include "PaFileIdentity.h"
#include "PaResample.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;

namespace {

timespec MtimeOf(const struct stat &st) {
#if defined(__APPLE__)
  return st.st_mtimespec;
#else
  return st.st_mtim;
#endif
}

// With a 1 GiB budget the file-origin threshold is ~6 MiB: this many samples are adopted.
constexpr size_t kLargeSamples = (6ULL * 1024ULL * 1024ULL / sizeof(float)) + 4096;
constexpr int kRate = 16000;

class AdoptedFileFixture : public ::testing::Test {
 protected:
  void SetUp() override {
    dir_ = fs::temp_directory_path() / ("pa_adopt_" + std::to_string(::getpid()));
    fs::create_directories(dir_);
    pa_configure_cache_dir(dir_.string());
    pa_configure_threshold(1ULL * 1024ULL * 1024ULL * 1024ULL);
    baseline_ = pa_adopted_files::size();
  }
  void TearDown() override {
    std::error_code ec;
    fs::remove_all(dir_, ec);
    EXPECT_EQ(pa_adopted_files::size(), baseline_) << "every adopted file was unregistered";
  }

  static std::vector<float> Ramp(size_t n, float scale = 0.001f) {
    std::vector<float> v(n);
    for (size_t i = 0; i < n; ++i) v[i] = static_cast<float>(i % 997) * scale;
    return v;
  }

  std::string Path(const std::string &name) const { return (dir_ / name).string(); }

  /** Records `samples` to `path`, finalizes and moves: the offline buffer maps `path`. */
  std::string Adopt(const std::string &path, const std::vector<float> &samples, bool temporary) {
    PaLiveSpoolOptions spool;
    spool.path = path;
    spool.temporary = temporary;
    std::string live, code, msg, off;
    EXPECT_TRUE(pa_create_live(kRate, 1, 1.0, spool, false, 0, &live, &code, &msg)) << msg;
    for (size_t at = 0; at < samples.size(); at += 16000) {
      const size_t n = std::min<size_t>(16000, samples.size() - at);
      EXPECT_TRUE(pa_append_samples_to_live(live, samples.data() + at, n, kRate, &code, &msg));
    }
    EXPECT_TRUE(pa_finalize_live(live, &code, &msg));
    EXPECT_TRUE(pa_move_live_to_offline_resampled(live, 0, &off, &code, &msg)) << msg;
    auto e = pa_get_offline_entry(off);
    EXPECT_TRUE(e && e->isMmapBacked()) << "the large recording is adopted, not copied";
    return off;
  }

  static ino_t Inode(const std::string &path) {
    struct stat st {};
    return ::stat(path.c_str(), &st) == 0 ? st.st_ino : 0;
  }

  /** Checks that the buffer still yields `samples` through the registry calls. */
  static void ExpectReads(const std::string &id, const std::vector<float> &samples) {
    std::string code, msg;
    std::vector<float> head(64);
    int copied = 0;
    ASSERT_TRUE(pa_copy_offline_samples(id, 100, head.data(), 64, &copied, &code, &msg)) << msg;
    ASSERT_EQ(copied, 64);
    for (int i = 0; i < 64; ++i) ASSERT_FLOAT_EQ(head[i], samples[100 + i]);
  }

  /** Every read entry point refuses a modified source with the same code. */
  static void ExpectModified(const std::string &id) {
    std::string code, msg;
    float dest[16];
    int copied = 0;
    int64_t frames = 0;
    std::vector<float> slice;
    PaOfflineSampleView view;
    std::vector<float> all;
    int rate = 0;
    EXPECT_FALSE(pa_copy_offline_samples(id, 0, dest, 16, &copied, &code, &msg));
    EXPECT_EQ(code, "AUDIO_BUFFER_SOURCE_MODIFIED");
    code.clear();
    EXPECT_FALSE(pa_copy_offline_frames(id, 0, dest, 16, &frames, &code, &msg));
    EXPECT_EQ(code, "AUDIO_BUFFER_SOURCE_MODIFIED");
    code.clear();
    EXPECT_FALSE(pa_get_offline_samples_slice(id, 0, 16, &slice, &code, &msg));
    EXPECT_EQ(code, "AUDIO_BUFFER_SOURCE_MODIFIED");
    code.clear();
    EXPECT_FALSE(pa_acquire_offline_sample_view(id, -1, -1, &view, &code, &msg));
    EXPECT_EQ(code, "AUDIO_BUFFER_SOURCE_MODIFIED");
    EXPECT_FALSE(pa_read_offline_samples(id, &all, &rate));
    std::string clone;
    EXPECT_FALSE(pa_clone_offline(id, &clone, &code, &msg));
    EXPECT_EQ(code, "AUDIO_BUFFER_SOURCE_MODIFIED");
  }

  fs::path dir_;
  size_t baseline_ = 0;
};

}  // namespace

TEST_F(AdoptedFileFixture, ReRecordingTheSamePathKeepsTheOldBufferReadable) {
  const auto first = Ramp(kLargeSamples);
  const std::string p = Path("again.wav");
  const std::string a = Adopt(p, first, false);
  const ino_t oldInode = Inode(p);
  EXPECT_EQ(pa_adopted_files::size(), baseline_ + 1);

  // A new recording to the same path truncates it: the SDK moves the old file out of the way.
  PaLiveSpoolOptions spool;
  spool.path = p;
  std::string live, code, msg;
  ASSERT_TRUE(pa_create_live(kRate, 1, 1.0, spool, false, 0, &live, &code, &msg)) << msg;
  EXPECT_NE(Inode(p), oldInode) << "the path got a new inode";
  EXPECT_EQ(fs::file_size(p), 44u) << "and holds only the new recording's header";
  ExpectReads(a, first);

  const auto second = Ramp(kLargeSamples, 0.002f);
  for (size_t at = 0; at < second.size(); at += 16000) {
    const size_t n = std::min<size_t>(16000, second.size() - at);
    ASSERT_TRUE(pa_append_samples_to_live(live, second.data() + at, n, kRate, &code, &msg));
  }
  ASSERT_TRUE(pa_finalize_live(live, &code, &msg));
  std::string b;
  ASSERT_TRUE(pa_move_live_to_offline_resampled(live, 0, &b, &code, &msg)) << msg;
  ExpectReads(a, first);
  ExpectReads(b, second);
  EXPECT_TRUE(fs::exists(p));
  EXPECT_TRUE(pa_release_buffer(a));
  EXPECT_TRUE(pa_release_buffer(b));
  EXPECT_TRUE(fs::exists(p)) << "a caller's file is never deleted by a release";
}

TEST_F(AdoptedFileFixture, ExternalTruncateOrWriteInPlaceIsDetected) {
  const auto in = Ramp(kLargeSamples);
  {
    const std::string id = Adopt(Path("trunc.wav"), in, false);
    ASSERT_EQ(::truncate(Path("trunc.wav").c_str(), 1000), 0);
    ExpectModified(id);  // the mapped pages are never touched
    EXPECT_TRUE(pa_release_buffer(id));
  }
  {
    const std::string id = Adopt(Path("grow.wav"), in, false);
    std::ofstream(Path("grow.wav"), std::ios::binary | std::ios::app) << "tail";
    ExpectModified(id);
    EXPECT_TRUE(pa_release_buffer(id));
  }
  {
    const std::string id = Adopt(Path("touch.wav"), in, false);
    struct timespec times[2] = {{0, UTIME_OMIT}, {1'000'000'000, 0}};  // mtime in 2001
    ASSERT_EQ(::utimensat(AT_FDCWD, Path("touch.wav").c_str(), times, 0), 0);
    ExpectModified(id);
    EXPECT_TRUE(pa_release_buffer(id));
  }
}

TEST_F(AdoptedFileFixture, SubSecondTimestampJitterIsNotAChange) {
  const auto in = Ramp(kLargeSamples);
  const std::string id = Adopt(Path("jitter.wav"), in, false);
  struct stat st {};
  ASSERT_EQ(::stat(Path("jitter.wav").c_str(), &st), 0);
  // Same second, other nanoseconds: what a FUSE mount that rounds timestamps looks like.
  struct timespec times[2] = {{0, UTIME_OMIT}, {MtimeOf(st).tv_sec, (MtimeOf(st).tv_nsec + 500'000'000) % 1'000'000'000}};
  ASSERT_EQ(::utimensat(AT_FDCWD, Path("jitter.wav").c_str(), times, 0), 0);
  ASSERT_EQ(::stat(Path("jitter.wav").c_str(), &st), 0);
  if (MtimeOf(st).tv_sec != times[1].tv_sec) GTEST_SKIP() << "the second rolled over";
  ExpectReads(id, in);
  EXPECT_TRUE(pa_release_buffer(id));
}

TEST_F(AdoptedFileFixture, DeleteMoveAndReplaceTheFileAreHarmless) {
  const auto in = Ramp(kLargeSamples);
  const std::string id = Adopt(Path("keep.wav"), in, false);
  ExpectReads(id, in);

  fs::rename(Path("keep.wav"), Path("moved.wav"));
  ExpectReads(id, in);
  EXPECT_FALSE(fs::exists(Path("keep.wav")));

  // Replaced by another file at the old path (a new inode).
  std::ofstream(Path("keep.wav"), std::ios::binary) << "other content";
  ExpectReads(id, in);

  fs::remove(Path("moved.wav"));  // the last link of the old inode: the mapping keeps it alive
  fs::remove(Path("keep.wav"));
  ExpectReads(id, in);

  EXPECT_TRUE(pa_release_buffer(id));
}

TEST_F(AdoptedFileFixture, ReleaseAfterTheFileWasReplacedKeepsTheNewFile) {
  const auto in = Ramp(kLargeSamples);
  const std::string p = Path("replaced.wav");
  const std::string id = Adopt(p, in, false);
  fs::remove(p);
  std::ofstream(p, std::ios::binary) << "the app wrote this";
  EXPECT_TRUE(pa_release_buffer(id));
  ASSERT_TRUE(fs::exists(p)) << "release must not delete what is at the path now";
  EXPECT_EQ(fs::file_size(p), std::string("the app wrote this").size());
}

TEST_F(AdoptedFileFixture, TemporarySpoolIsNotCheckedAndIsDeletedOnRelease) {
  const auto in = Ramp(kLargeSamples);
  const std::string p = Path("temp.wav");
  const std::string id = Adopt(p, in, true);
  ASSERT_TRUE(fs::exists(p));
  // A file the SDK owns: nobody else is expected to touch it, and it is not checked.
  struct timespec times[2] = {{0, UTIME_OMIT}, {1'000'000'000, 0}};
  ASSERT_EQ(::utimensat(AT_FDCWD, p.c_str(), times, 0), 0);
  ExpectReads(id, in);
  EXPECT_TRUE(pa_release_buffer(id));
  EXPECT_FALSE(fs::exists(p));
}

TEST_F(AdoptedFileFixture, PrepareLeavesFilesThatAreNotAdoptedAlone) {
  const std::string p = Path("plain.bin");
  std::ofstream(p, std::ios::binary) << "data";
  EXPECT_EQ(pa_prepare_path_for_overwrite(p), PaPrepareResult::NotAdopted);
  EXPECT_TRUE(fs::exists(p));
  EXPECT_EQ(pa_prepare_path_for_overwrite(Path("missing.bin")), PaPrepareResult::NotAdopted);
  EXPECT_EQ(pa_prepare_path_for_overwrite(""), PaPrepareResult::NotAdopted);
  EXPECT_EQ(pa_prepare_path_for_overwrite(dir_.string()), PaPrepareResult::NotAdopted) << "a directory is not a file";
}

TEST_F(AdoptedFileFixture, PrepareFollowsASymlinkToTheAdoptedFile) {
  const auto in = Ramp(kLargeSamples);
  const std::string p = Path("target.wav");
  const std::string id = Adopt(p, in, false);
  fs::create_symlink(p, Path("link.wav"));
  EXPECT_EQ(pa_prepare_path_for_overwrite(Path("link.wav")), PaPrepareResult::Unlinked);
  EXPECT_FALSE(fs::exists(p)) << "the adopted file itself was moved out of the way";
  ExpectReads(id, in);
  EXPECT_TRUE(pa_release_buffer(id));
}

TEST_F(AdoptedFileFixture, PrepareRefusesWhenTheAdoptedFileCannotBeUnlinked) {
  if (::geteuid() == 0) GTEST_SKIP() << "root can unlink from a read-only directory";
  const auto in = Ramp(kLargeSamples);
  fs::create_directories(dir_ / "locked");
  const std::string p = (dir_ / "locked" / "held.wav").string();
  const std::string id = Adopt(p, in, false);
  fs::permissions(dir_ / "locked", fs::perms::owner_read | fs::perms::owner_exec);
  EXPECT_EQ(pa_prepare_path_for_overwrite(p), PaPrepareResult::Refused);
  EXPECT_TRUE(fs::exists(p)) << "a refused write leaves the mapped file as it is";
  ExpectReads(id, in);

  // A new recording to that path is refused as well, instead of truncating the mapped inode.
  PaLiveSpoolOptions spool;
  spool.path = p;
  std::string live, code, msg;
  EXPECT_FALSE(pa_create_live(kRate, 1, 1.0, spool, false, 0, &live, &code, &msg));
  EXPECT_EQ(code, "AUDIO_SPOOL_UNAVAILABLE");
  ExpectReads(id, in);

  fs::permissions(dir_ / "locked", fs::perms::owner_all);
  EXPECT_TRUE(pa_release_buffer(id));
}

TEST_F(AdoptedFileFixture, RegistryCountsEveryMappingOfOneFile) {
  const std::string p = Path("count.bin");
  std::ofstream(p, std::ios::binary) << std::string(256, 'x');
  auto a = PaMmapRegion::mapFile(p, 0, false);
  auto b = PaMmapRegion::mapFile(p, 0, false);
  ASSERT_TRUE(a && b);
  EXPECT_EQ(pa_adopted_files::size(), baseline_ + 1) << "one inode, two mappings";
  PaMmapRegion moved = std::move(*a);  // the registration travels with the region
  a.reset();
  EXPECT_TRUE(pa_adopted_files::contains(moved.stamp.dev, moved.stamp.ino));
  b.reset();
  EXPECT_TRUE(pa_adopted_files::contains(moved.stamp.dev, moved.stamp.ino)) << "still mapped once";
  moved.release();
  EXPECT_EQ(pa_adopted_files::size(), baseline_);
  EXPECT_TRUE(fs::exists(p)) << "an unowned mapping never deletes the file";

  // A file the region owns is not registered.
  auto owned = PaMmapRegion::mapFile(p, 0, true);
  ASSERT_TRUE(owned);
  EXPECT_EQ(pa_adopted_files::size(), baseline_);
  EXPECT_FALSE(owned->sourceModified());
}

TEST_F(AdoptedFileFixture, FailedOrResampledMoveLeavesNothingRegistered) {
  const auto in = Ramp(kLargeSamples);
  PaLiveSpoolOptions spool;
  spool.path = Path("resampled.wav");
  std::string live, code, msg, off;
  ASSERT_TRUE(pa_create_live(kRate, 1, 1.0, spool, false, 0, &live, &code, &msg)) << msg;
  for (size_t at = 0; at < in.size(); at += 16000) {
    const size_t n = std::min<size_t>(16000, in.size() - at);
    ASSERT_TRUE(pa_append_samples_to_live(live, in.data() + at, n, kRate, &code, &msg));
  }
  // Not finalized: refused before anything is mapped.
  EXPECT_FALSE(pa_move_live_to_offline_resampled(live, 0, &off, &code, &msg));
  EXPECT_EQ(pa_adopted_files::size(), baseline_);
  ASSERT_TRUE(pa_finalize_live(live, &code, &msg));
  // A rate change maps the spool only to read it: the mapping is gone afterwards.
  ASSERT_TRUE(pa_move_live_to_offline_resampled(live, 8000, &off, &code, &msg)) << msg;
  EXPECT_EQ(pa_adopted_files::size(), baseline_);
  EXPECT_TRUE(pa_release_buffer(off));
}

// A failed save or export deletes only a file it produced: one it created, replaced, or
// truncated or rewrote in place. A file at the destination that is untouched stays.
TEST_F(AdoptedFileFixture, OutputSnapshotNamesOnlyFilesTheWriteCreatedOrReplaced) {
  const std::string path = Path("out.wav");

  // Absent before: a file there afterwards was created by the write.
  const PaOutputSnapshot absent = pa_snapshot_output(path);
  EXPECT_TRUE(absent.taken);
  EXPECT_FALSE(absent.existed);
  EXPECT_FALSE(pa_output_is_ours(absent, path)) << "nothing was written yet";
  { std::ofstream(path) << "partial"; }
  EXPECT_TRUE(pa_output_is_ours(absent, path));

  // Present before and untouched (refused prepare, failed check): the caller's, kept.
  const PaOutputSnapshot present = pa_snapshot_output(path);
  EXPECT_TRUE(present.existed);
  EXPECT_FALSE(pa_output_is_ours(present, path));

  // Present before and truncated or rewritten in place by a failed write (same inode, new
  // size or mtime): the partial file is ours.
  { std::ofstream(path, std::ios::trunc) << "x"; }
  EXPECT_TRUE(pa_output_is_ours(present, path));
  const PaOutputSnapshot rewritten = pa_snapshot_output(path);
  EXPECT_FALSE(pa_output_is_ours(rewritten, path));
  { std::ofstream(path, std::ios::trunc); }
  EXPECT_TRUE(pa_output_is_ours(rewritten, path)) << "truncated to empty";
  const PaOutputSnapshot sameSize = pa_snapshot_output(path);
  { std::ofstream(path, std::ios::trunc); }
  struct timespec ts[2] = {{0, 0}, {1, 0}};
  ASSERT_EQ(::utimensat(AT_FDCWD, path.c_str(), ts, 0), 0);
  EXPECT_TRUE(pa_output_is_ours(sameSize, path)) << "same size, new mtime";

  // Present before and replaced by a new inode (the new file exists before the old one goes,
  // so the inode number cannot be reused): ours.
  const std::string fresh = Path("fresh.wav");
  { std::ofstream(fresh) << "new"; }
  ASSERT_EQ(::rename(fresh.c_str(), path.c_str()), 0);
  EXPECT_TRUE(pa_output_is_ours(present, path));

  // Gone afterwards, or no snapshot: nothing to delete.
  ASSERT_EQ(::unlink(path.c_str()), 0);
  EXPECT_FALSE(pa_output_is_ours(present, path));
  { std::ofstream(path) << "again"; }
  EXPECT_FALSE(pa_output_is_ours(PaOutputSnapshot{}, path)) << "no snapshot, no delete";
}

// An adopted spool path: a refused prepare leaves the mapped file untouched (kept after the
// failed save); a prepare that unlinked it and a write that then failed leaves a partial
// file at the path (ours), while the buffer keeps reading the old inode.
TEST_F(AdoptedFileFixture, FailedWriteOverAnAdoptedSpoolPathKeepsOrRemovesAsExpected) {
  const auto in = Ramp(kLargeSamples);
  const std::string p = Path("spool.wav");
  const std::string id = Adopt(p, in, false);
  const PaOutputSnapshot before = pa_snapshot_output(p);

  // Refused or failed check: nothing happened to the file.
  EXPECT_FALSE(pa_output_is_ours(before, p));

  // Prepared (unlinked) and the encoder created a partial file before failing.
  ASSERT_EQ(pa_prepare_path_for_overwrite(p), PaPrepareResult::Unlinked);
  EXPECT_FALSE(pa_output_is_ours(before, p)) << "nothing at the path yet";
  { std::ofstream(p) << "partial"; }
  EXPECT_TRUE(pa_output_is_ours(before, p));
  ExpectReads(id, in);
  EXPECT_TRUE(pa_release_buffer(id));
}
