// Host test of the shared archive extractor (android/src/main/cpp/archive): hostile archives are
// refused without touching anything outside the target, real model-shaped archives extract, and the
// SHA-256, progress, cancel and resume semantics hold. Every archive is built here with libarchive's
// write API; nothing binary is committed.
#include "sherpa-onnx-archive-extractor.h"

#include <archive.h>
#include <archive_entry.h>
#include <gtest/gtest.h>
#include <fcntl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

struct Spec {
  std::string path;
  int type = AE_IFREG;          // AE_IFREG / AE_IFDIR / AE_IFLNK / AE_IFCHR / AE_IFIFO
  std::string data;             // regular files
  std::string symlink;          // AE_IFLNK target
  std::string hardlink;         // hard link target (type stays AE_IFREG)
  unsigned mode = 0644;
};

Spec File(std::string path, std::string data, unsigned mode = 0644) {
  Spec s;
  s.path = std::move(path);
  s.data = std::move(data);
  s.mode = mode;
  return s;
}
Spec Dir(std::string path) {
  Spec s;
  s.path = std::move(path);
  s.type = AE_IFDIR;
  s.mode = 0755;
  return s;
}
Spec Symlink(std::string path, std::string target) {
  Spec s;
  s.path = std::move(path);
  s.type = AE_IFLNK;
  s.symlink = std::move(target);
  s.mode = 0777;
  return s;
}
Spec Hardlink(std::string path, std::string target) {
  Spec s;
  s.path = std::move(path);
  s.hardlink = std::move(target);
  return s;
}
Spec Special(std::string path, int type) {
  Spec s;
  s.path = std::move(path);
  s.type = type;
  return s;
}

std::string Pseudo(size_t n, uint32_t seed) {
  std::string out(n, '\0');
  uint32_t x = seed * 2654435761u + 1;
  for (size_t i = 0; i < n; ++i) {
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    out[i] = static_cast<char>(x & 0xFF);
  }
  return out;
}

enum class Filter { kGzip, kBzip2, kNone };

/** Writes a ustar archive with the given entries, in the order given. */
bool WriteArchive(const fs::path& file, const std::vector<Spec>& entries, Filter filter) {
  struct archive* a = archive_write_new();
  archive_write_set_format_pax_restricted(a);
  if (filter == Filter::kGzip) archive_write_add_filter_gzip(a);
  if (filter == Filter::kBzip2) archive_write_add_filter_bzip2(a);
  if (archive_write_open_filename(a, file.c_str()) != ARCHIVE_OK) {
    archive_write_free(a);
    return false;
  }
  for (const Spec& s : entries) {
    struct archive_entry* e = archive_entry_new();
    archive_entry_set_pathname(e, s.path.c_str());
    archive_entry_set_filetype(e, static_cast<mode_t>(s.type));
    archive_entry_set_perm(e, static_cast<mode_t>(s.mode));
    if (!s.symlink.empty()) archive_entry_set_symlink(e, s.symlink.c_str());
    if (!s.hardlink.empty()) archive_entry_set_hardlink(e, s.hardlink.c_str());
    archive_entry_set_size(e, s.type == AE_IFREG && s.hardlink.empty()
                                  ? static_cast<la_int64_t>(s.data.size())
                                  : 0);
    if (archive_write_header(a, e) != ARCHIVE_OK) {
      archive_entry_free(e);
      archive_write_free(a);
      return false;
    }
    if (s.type == AE_IFREG && s.hardlink.empty() && !s.data.empty()) {
      archive_write_data(a, s.data.data(), s.data.size());
    }
    archive_entry_free(e);
  }
  archive_write_close(a);
  archive_write_free(a);
  return true;
}

std::string ReadFile(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

class ArchiveExtractTest : public ::testing::Test {
 protected:
  void SetUp() override {
    static std::atomic<int> counter{0};
    const char* tmp = std::getenv("TMPDIR");
    root_ = fs::path(tmp && *tmp ? tmp : "/tmp") /
            ("archive_extract_test_" + std::to_string(::getpid()) + "_" +
             std::to_string(counter++));
    fs::remove_all(root_);
    fs::create_directories(root_ / "outer");
    // The sandbox the archive must stay in sits one level below a directory the test watches.
    target_ = root_ / "outer" / "target";
    outside_ = root_ / "outer" / "outside";
    fs::create_directories(outside_);
    archive_ = root_ / "test.tar.gz";
  }
  void TearDown() override {
    std::error_code ec;
    fs::remove_all(root_, ec);
  }

  ExtractionResult Run(const std::vector<Spec>& entries, Filter filter = Filter::kGzip,
                       int skip = 0, const std::string& op = "op",
                       ArchiveHelper::ProgressCallback cb = nullptr) {
    EXPECT_TRUE(WriteArchive(archive_, entries, filter));
    return ArchiveHelper::Extract(archive_.string(), target_.string(), /*force=*/false, skip, cb,
                                  op);
  }

  /**
   * Nothing in the watched directory except the target and the (untouched) outside dir, the target
   * is a real directory, and no symbolic link under it resolves (through any chain) outside it.
   */
  void ExpectNothingEscaped() {
    std::vector<std::string> names;
    for (const auto& e : fs::directory_iterator(root_ / "outer")) {
      names.push_back(e.path().filename().string());
    }
    std::sort(names.begin(), names.end());
    EXPECT_EQ(names, (std::vector<std::string>{"outside", "target"}));
    EXPECT_TRUE(fs::is_empty(outside_));
    EXPECT_FALSE(fs::exists(root_ / "escape.txt"));
    EXPECT_FALSE(fs::is_symlink(target_)) << "the target itself was replaced by a link";
    if (!fs::is_directory(fs::symlink_status(target_))) return;
    for (const std::string& link : LinksResolvingOutsideTarget()) {
      ADD_FAILURE() << "symlink resolves outside the target: " << link;
    }
  }

  /** Every symbolic link under the target (never followed while walking) that leads outside it. */
  std::vector<std::string> LinksResolvingOutsideTarget() {
    std::vector<std::string> out;
    const std::string inside = fs::canonical(target_).string();
    std::error_code ec;
    // Walked from the canonical target, so no link above it (macOS /var) counts as a hop.
    for (auto it = fs::recursive_directory_iterator(inside, ec);
         !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
      if (!it->is_symlink()) continue;
      std::error_code rec;
      // weakly_canonical follows every link of the chain that exists and is lexical after that.
      const std::string resolved = fs::weakly_canonical(it->path(), rec).string();
      if (rec || !(resolved == inside || resolved.rfind(inside + "/", 0) == 0)) {
        out.push_back(it->path().string() + " -> " + (rec ? rec.message() : resolved));
      }
    }
    return out;
  }

  fs::path root_, target_, outside_, archive_;
};

TEST_F(ArchiveExtractTest, ExtractsModelShapedArchiveWithShaAndProgress) {
  const std::string weights = Pseudo(300 * 1024, 7);
  std::vector<Spec> entries = {
      Dir("model/"),
      Dir("model/espeak-ng-data/"),
      File("model/model.onnx", weights),
      File("model/tokens.txt", "a 0\nb 1\n"),
      File("model/espeak-ng-data/en_dict", "dict"),
      File("model/espeak-ng-data/lang/en", "lang", 0600),
  };
  int calls = 0;
  double last_percent = -1;
  const ExtractionResult r = Run(entries, Filter::kGzip, 0, "op", [&](long long, long long, double p, int) {
    ++calls;
    last_percent = p;
  });
  ASSERT_TRUE(r.success) << r.error;
  EXPECT_FALSE(r.paused);
  EXPECT_EQ(r.last_entry_index, 5);
  EXPECT_EQ(r.last_entry_path, "model/espeak-ng-data/lang/en");
  EXPECT_EQ(r.bytes_extracted, static_cast<long long>(weights.size() + 8 + 4 + 4));
  EXPECT_EQ(ReadFile(target_ / "model/model.onnx"), weights);
  EXPECT_EQ(ReadFile(target_ / "model/espeak-ng-data/lang/en"), "lang");
  EXPECT_GT(calls, 0);
  EXPECT_EQ(last_percent, 100.0);

  std::string sha, err;
  ASSERT_TRUE(ArchiveHelper::ComputeFileSha256(archive_.string(), &err, &sha)) << err;
  EXPECT_EQ(r.sha256.size(), 64u);
  EXPECT_EQ(r.sha256, sha);
}

TEST_F(ArchiveExtractTest, ExtractsBzip2) {
  const ExtractionResult r = Run({File("a.txt", "hello")}, Filter::kBzip2);
  ASSERT_TRUE(r.success) << r.error;
  EXPECT_EQ(ReadFile(target_ / "a.txt"), "hello");
  EXPECT_FALSE(r.sha256.empty());
}

TEST_F(ArchiveExtractTest, AllowsSymlinksAndHardlinksInsideTheTree) {
  const ExtractionResult r = Run({
      Dir("m/"),
      File("m/real.txt", "payload"),
      Symlink("m/link", "real.txt"),
      Dir("m/sub/"),
      Symlink("m/sub/up", "../real.txt"),
      Hardlink("m/hard", "m/real.txt"),
  });
  ASSERT_TRUE(r.success) << r.error;
  EXPECT_TRUE(fs::is_symlink(target_ / "m/link"));
  EXPECT_EQ(ReadFile(target_ / "m/link"), "payload");
  EXPECT_EQ(ReadFile(target_ / "m/sub/up"), "payload");
  EXPECT_EQ(ReadFile(target_ / "m/hard"), "payload");
}

TEST_F(ArchiveExtractTest, KeepsModesWithinTheUmaskAndDropsSpecialBits) {
  const mode_t old_umask = ::umask(022);
  const ExtractionResult r = Run({File("open", "x", 0666), File("tool", "x", 04755)});
  ::umask(old_umask);
  ASSERT_TRUE(r.success) << r.error;
  struct stat open_st {};
  struct stat tool_st {};
  ASSERT_EQ(::stat((target_ / "open").c_str(), &open_st), 0);
  ASSERT_EQ(::stat((target_ / "tool").c_str(), &tool_st), 0);
  EXPECT_EQ(open_st.st_mode & 0777, 0644u);
  EXPECT_EQ(tool_st.st_mode & (S_ISUID | S_ISGID), 0u);
}

struct Hostile {
  const char* name;
  std::vector<Spec> entries;
};

TEST_F(ArchiveExtractTest, RefusesHostileEntries) {
  const std::string abs_file = (root_ / "escape.txt").string();
  const std::vector<Hostile> cases = {
      {"dotdot escape", {File("../escape.txt", "x")}},
      {"dotdot in the middle", {Dir("a/"), File("a/../../escape.txt", "x")}},
      {"absolute path", {File(abs_file, "x")}},
      {"symlink to a parent", {Symlink("evil", "../outside")}},
      {"symlink to an absolute path", {Symlink("evil", (root_ / "outer" / "outside").string())}},
      {"symlink escaping from a subdirectory",
       {Dir("d/"), Symlink("d/evil", "../../outside")}},
      {"symlink then a file through it",
       {Symlink("evil", "../outside"), File("evil/payload.txt", "x")}},
      {"hard link to a parent file", {Hardlink("h", "../escape.txt")}},
      {"hard link to an absolute path", {Hardlink("h", "/etc/passwd")}},
      {"device node", {Special("dev", AE_IFCHR)}},
      {"fifo", {Special("pipe", AE_IFIFO)}},
  };
  for (const Hostile& c : cases) {
    SCOPED_TRACE(c.name);
    fs::remove_all(target_);
    const ExtractionResult r = Run(c.entries);
    EXPECT_FALSE(r.success);
    EXPECT_FALSE(r.paused);
    EXPECT_FALSE(r.error.empty());
    EXPECT_NE(r.error.find("Blocked"), std::string::npos) << r.error;
    ExpectNothingEscaped();
  }
}

// Entry names with "." parts: the checks and the write see one normalized name, so a "." part can
// neither hide a ".." from the link check nor make the target itself the link.
TEST_F(ArchiveExtractTest, RefusesDotPartTricks) {
  const std::vector<Hostile> cases = {
      // (a) "a/." is "a": a link "a" -> ".." points at the target's parent.
      {"dot-suffixed symlink to the parent", {Dir("a/"), Symlink("a/.", "..")}},
      {"dot-suffixed symlink to the parent, slash", {Dir("a/"), Symlink("a/./", "..")}},
      // (b) "." / "./" is the target itself: the link would replace the (empty) target dir.
      {"target replaced by a self link", {Symlink(".", ".")}},
      {"target replaced by a self link, slash", {Symlink("./", ".")}},
      {"target replaced by a parent link", {Symlink(".", "..")}},
      {"target replaced by a file", {File(".", "x")}},
      {"hard link named as the target", {File("x", "x"), Hardlink(".", "x")}},
  };
  for (const Hostile& c : cases) {
    SCOPED_TRACE(c.name);
    fs::remove_all(target_);
    const ExtractionResult r = Run(c.entries);
    EXPECT_FALSE(r.success);
    EXPECT_FALSE(r.paused);
    EXPECT_NE(r.error.find("Blocked"), std::string::npos) << r.error;
    ExpectNothingEscaped();
  }
}

// (c) Each link alone stays inside by its text, but the chain leaves the target: "s/up" is the
// target itself, so "s/up/.." is its parent. Found by the pass over the extracted tree, the escaping
// link is removed and the extraction fails.
TEST_F(ArchiveExtractTest, RefusesLinkChainsThatLeaveTheTarget) {
  const std::vector<Hostile> cases = {
      {"chain through a link to the target",
       {Dir("s/"), Symlink("s/up", ".."), Symlink("esc", "s/up/..")}},
      {"chain ending outside",
       {Dir("s/"), Symlink("s/up", ".."), Symlink("l3", "s/up/../outside"), Symlink("l2", "l3"),
        Symlink("l1", "l2")}},
      {"chain with a file written next to it",
       {Dir("s/"), Symlink("s/up", ".."), Symlink("esc", "s/up/.."), File("ok.txt", "x")}},
      {"link loop", {Symlink("loop1", "loop2"), Symlink("loop2", "loop1")}},
      {"chain longer than the hop limit", [] {
         std::vector<Spec> v;
         for (int i = 0; i < 60; ++i) {
           v.push_back(Symlink("c" + std::to_string(i), "c" + std::to_string(i + 1)));
         }
         v.push_back(File("c60", "end"));
         return v;
       }()},
  };
  for (const Hostile& c : cases) {
    SCOPED_TRACE(c.name);
    fs::remove_all(target_);
    const ExtractionResult r = Run(c.entries);
    EXPECT_FALSE(r.success);
    EXPECT_FALSE(r.paused);
    EXPECT_NE(r.error.find("Blocked symlink"), std::string::npos) << r.error;
    ExpectNothingEscaped();
  }
}

TEST_F(ArchiveExtractTest, KeepsInTreeLinkChainsAndDotPrefixedNames) {
  const ExtractionResult r = Run({
      Dir("./"),
      Dir("./m/"),
      File("./m/./real.txt", "payload"),
      Dir("m/sub/"),
      Symlink("m/sub/up", "../real.txt"),
      Symlink("m/l2", "sub/up"),
      Symlink("m/l1", "./l2"),
      Symlink("m/dir", "sub/../sub"),
      Symlink("m/root", ".."),
  });
  ASSERT_TRUE(r.success) << r.error;
  EXPECT_EQ(ReadFile(target_ / "m/real.txt"), "payload");
  EXPECT_EQ(ReadFile(target_ / "m/l1"), "payload");
  EXPECT_TRUE(fs::is_symlink(target_ / "m/root"));
  EXPECT_EQ(r.last_entry_path, "m/root");
  ExpectNothingEscaped();
}

TEST_F(ArchiveExtractTest, ResumeRemovesAnEscapingLinkLeftOnDiskAndFails) {
  // A link an older SDK version left behind (or a crash between entry and pass): the pass at the
  // start of a resume removes it before anything is extracted.
  fs::create_directories(target_ / "s");
  fs::create_directory_symlink("..", target_ / "s" / "up");
  fs::create_directory_symlink("s/up/..", target_ / "esc");
  const ExtractionResult r = Run({File("a.txt", "x")}, Filter::kGzip, /*skip=*/0);
  EXPECT_FALSE(r.success);
  EXPECT_NE(r.error.find("Blocked symlink"), std::string::npos) << r.error;
  EXPECT_FALSE(fs::exists(fs::symlink_status(target_ / "esc")));
  EXPECT_FALSE(fs::exists(target_ / "a.txt"));
  ExpectNothingEscaped();
}

TEST_F(ArchiveExtractTest, RefusesAWriteThroughASymlinkAlreadyOnDisk) {
  fs::create_directories(target_);
  fs::create_directory_symlink(outside_, target_ / "evil");
  const ExtractionResult r = Run({File("evil/payload.txt", "x")});
  EXPECT_FALSE(r.success);
  EXPECT_FALSE(r.error.empty());
  EXPECT_FALSE(fs::exists(outside_ / "payload.txt"));
  EXPECT_TRUE(fs::is_empty(outside_));
}

TEST_F(ArchiveExtractTest, KeepsAnInTreeLinkAnArchiveCreatedButRefusesALaterWriteThroughIt) {
  // First run: the link "via" -> "real" is created by the archive and kept (it resolves inside).
  const ExtractionResult first = Run({Dir("real/"), File("real/data.txt", "d"), Symlink("via", "real")});
  ASSERT_TRUE(first.success) << first.error;
  EXPECT_TRUE(fs::is_symlink(target_ / "via"));
  EXPECT_EQ(ReadFile(target_ / "via/data.txt"), "d");
  // Second run: a write through the link already on disk is refused (libarchive
  // ARCHIVE_EXTRACT_SECURE_SYMLINKS), even though the link stays inside the target.
  const ExtractionResult second = Run({File("via/inside.txt", "x")});
  EXPECT_FALSE(second.success);
  EXPECT_FALSE(second.error.empty());
  EXPECT_FALSE(fs::exists(target_ / "real/inside.txt"));
  EXPECT_TRUE(fs::is_symlink(target_ / "via"));
}

TEST_F(ArchiveExtractTest, RefusesAHardLinkWhoseParentIsASymlinkOnDisk) {
  fs::create_directories(target_);
  fs::create_directory_symlink(outside_, target_ / "evil");
  const ExtractionResult r = Run({File("real.txt", "x"), Hardlink("evil/h", "real.txt")});
  EXPECT_FALSE(r.success);
  EXPECT_TRUE(fs::is_empty(outside_));
}

TEST_F(ArchiveExtractTest, TruncatedArchiveFails) {
  std::vector<Spec> entries;
  for (int i = 0; i < 6; ++i) entries.push_back(File("f" + std::to_string(i), Pseudo(80 * 1024, i)));
  ASSERT_TRUE(WriteArchive(archive_, entries, Filter::kGzip));
  const auto size = fs::file_size(archive_);
  fs::resize_file(archive_, size / 2);
  const ExtractionResult r = ArchiveHelper::Extract(archive_.string(), target_.string(), false, 0,
                                                    nullptr, "op");
  EXPECT_FALSE(r.success);
  EXPECT_FALSE(r.error.empty());
}

TEST_F(ArchiveExtractTest, CancelThenResumeFinishesTheArchive) {
  std::vector<Spec> entries;
  std::vector<std::string> data;
  for (int i = 0; i < 8; ++i) {
    data.push_back(Pseudo(96 * 1024, 100 + i));
    entries.push_back(File("d/f" + std::to_string(i) + ".bin", data.back()));
  }
  ASSERT_TRUE(WriteArchive(archive_, entries, Filter::kGzip));

  bool cancelled = false;
  ExtractionResult first = ArchiveHelper::Extract(
      archive_.string(), target_.string(), false, 0,
      [&](long long, long long, double, int entry_index) {
        if (entry_index >= 3 && !cancelled) {
          cancelled = true;
          ArchiveHelper::CancelOperation("resume-op");
        }
      },
      "resume-op");
  ASSERT_TRUE(cancelled);
  EXPECT_FALSE(first.success);
  EXPECT_TRUE(first.paused);
  EXPECT_TRUE(first.error.empty());
  EXPECT_GE(first.last_entry_index, 0);
  EXPECT_LT(first.last_entry_index, 7);

  const int resume_from = first.last_entry_index + 1;
  const ExtractionResult second = ArchiveHelper::Extract(archive_.string(), target_.string(),
                                                         false, resume_from, nullptr, "resume-op");
  ASSERT_TRUE(second.success) << second.error;
  EXPECT_FALSE(second.paused);
  EXPECT_EQ(second.last_entry_index, 7);
  for (int i = 0; i < 8; ++i) {
    EXPECT_EQ(ReadFile(target_ / "d" / ("f" + std::to_string(i) + ".bin")), data[i]) << i;
  }
  std::string sha, err;
  ASSERT_TRUE(ArchiveHelper::ComputeFileSha256(archive_.string(), &err, &sha));
  EXPECT_EQ(second.sha256, sha);
}

TEST_F(ArchiveExtractTest, ResumeWithSkipExtractsOnlyTheRestIntoAFreshTarget) {
  std::vector<Spec> entries;
  for (int i = 0; i < 6; ++i) entries.push_back(File("f" + std::to_string(i), "data" + std::to_string(i)));
  const ExtractionResult r = Run(entries, Filter::kGzip, /*skip=*/3);
  ASSERT_TRUE(r.success) << r.error;
  EXPECT_EQ(r.last_entry_index, 5);
  for (int i = 0; i < 6; ++i) {
    EXPECT_EQ(fs::exists(target_ / ("f" + std::to_string(i))), i >= 3) << i;
  }
  std::string sha, err;
  ASSERT_TRUE(ArchiveHelper::ComputeFileSha256(archive_.string(), &err, &sha));
  EXPECT_EQ(r.sha256, sha);
}

TEST_F(ArchiveExtractTest, CancelBeforeTheExtractionStartsIsHonoured) {
  ASSERT_TRUE(WriteArchive(archive_, {File("a", "x")}, Filter::kGzip));
  // The wrapper registers the id on the calling thread; the cancel arrives before the worker runs.
  ArchiveHelper::BeginOperation("early-op");
  ArchiveHelper::CancelOperation("early-op");
  const ExtractionResult r =
      ArchiveHelper::Extract(archive_.string(), target_.string(), false, 2, nullptr, "early-op");
  EXPECT_FALSE(r.success);
  EXPECT_TRUE(r.paused);
  EXPECT_EQ(r.last_entry_index, 1);  // the entries before skip_entries stay done
  EXPECT_FALSE(fs::exists(target_));
  EXPECT_FALSE(ArchiveHelper::IsOperationCancelled("early-op"));  // nothing left registered

  // The next run with the same id is not affected.
  const ExtractionResult again =
      ArchiveHelper::Extract(archive_.string(), target_.string(), false, 0, nullptr, "early-op");
  EXPECT_TRUE(again.success) << again.error;
}

TEST_F(ArchiveExtractTest, ACancelOfAFinishedOrUnknownOperationIsIgnored) {
  ASSERT_TRUE(WriteArchive(archive_, {File("a", "x")}, Filter::kGzip));
  ArchiveHelper::CancelOperation("late-op");
  ExtractionResult r =
      ArchiveHelper::Extract(archive_.string(), target_.string(), false, 0, nullptr, "late-op");
  EXPECT_TRUE(r.success) << r.error;
  ArchiveHelper::CancelOperation("late-op");  // after it finished
  fs::remove_all(target_);
  r = ArchiveHelper::Extract(archive_.string(), target_.string(), false, 0, nullptr, "late-op");
  EXPECT_TRUE(r.success) << r.error;

  // A registration whose extraction never ran is dropped by EndOperation.
  ArchiveHelper::BeginOperation("abandoned-op");
  ArchiveHelper::CancelOperation("abandoned-op");
  ArchiveHelper::EndOperation("abandoned-op");
  fs::remove_all(target_);
  r = ArchiveHelper::Extract(archive_.string(), target_.string(), false, 0, nullptr, "abandoned-op");
  EXPECT_TRUE(r.success) << r.error;
}

TEST_F(ArchiveExtractTest, OverlappingRunsOfOneIdShareTheCancelAndLeaveNothingRegistered) {
  std::vector<Spec> entries;
  for (int i = 0; i < 4; ++i) entries.push_back(File("f" + std::to_string(i), "data" + std::to_string(i)));
  ASSERT_TRUE(WriteArchive(archive_, entries, Filter::kGzip));
  const fs::path target_b = target_.parent_path() / (target_.filename().string() + "_b");
  fs::remove_all(target_b);

  // Both runs are registered on the calling thread before either one starts (as the wrappers do).
  ArchiveHelper::BeginOperation("overlap-op");
  ArchiveHelper::BeginOperation("overlap-op");
  ArchiveHelper::CancelOperation("overlap-op");
  const ExtractionResult a =
      ArchiveHelper::Extract(archive_.string(), target_.string(), false, 0, nullptr, "overlap-op");
  EXPECT_TRUE(a.paused);
  // The first run's end did not take the second run's registration with it: the cancel still holds.
  EXPECT_TRUE(ArchiveHelper::IsOperationCancelled("overlap-op"));
  const ExtractionResult b =
      ArchiveHelper::Extract(archive_.string(), target_b.string(), false, 0, nullptr, "overlap-op");
  EXPECT_TRUE(b.paused);
  EXPECT_FALSE(ArchiveHelper::IsOperationCancelled("overlap-op"));  // nothing left registered

  // A later run of the id starts clean.
  const ExtractionResult again =
      ArchiveHelper::Extract(archive_.string(), target_.string(), false, 0, nullptr, "overlap-op");
  EXPECT_TRUE(again.success) << again.error;
  fs::remove_all(target_b);

  // A run that began on its own ends exactly that registration.
  fs::remove_all(target_);
  ArchiveHelper::BeginOperation("overlap-op2");
  const ExtractionResult single =
      ArchiveHelper::Extract(archive_.string(), target_.string(), false, 0, nullptr, "overlap-op2");
  EXPECT_TRUE(single.success) << single.error;
  EXPECT_FALSE(ArchiveHelper::IsOperationCancelled("overlap-op2"));
}

TEST_F(ArchiveExtractTest, PauseReportsTheBytesWrittenSoFar) {
  std::vector<Spec> entries;
  for (int i = 0; i < 4; ++i) entries.push_back(File("f" + std::to_string(i), Pseudo(128 * 1024, i)));
  ASSERT_TRUE(WriteArchive(archive_, entries, Filter::kNone));
  const ExtractionResult r = ArchiveHelper::Extract(
      archive_.string(), target_.string(), false, 0,
      [](long long, long long, double, int entry_index) {
        if (entry_index >= 2) ArchiveHelper::CancelOperation("bytes-op");
      },
      "bytes-op");
  ASSERT_TRUE(r.paused);
  EXPECT_GE(r.bytes_extracted, 2LL * 128 * 1024);
}

TEST_F(ArchiveExtractTest, ReadOnlyDirectoriesInTheArchiveStayWritableForTheirEntries) {
  Spec ro = Dir("ro/");
  ro.mode = 0500;
  const ExtractionResult r = Run({ro, File("ro/inner.txt", "x", 0400)});
  ASSERT_TRUE(r.success) << r.error;
  struct stat st {};
  ASSERT_EQ(::stat((target_ / "ro").c_str(), &st), 0);
  EXPECT_EQ(st.st_mode & 0700, 0700u);
  ASSERT_EQ(::stat((target_ / "ro/inner.txt").c_str(), &st), 0);
  EXPECT_EQ(st.st_mode & 0600, 0600u);
}

TEST_F(ArchiveExtractTest, ReportsAnOverlongNameAsTooLongNotAsTraversal) {
  const ExtractionResult r = Run({File(std::string(300, 'n') + "/x", "x")});
  EXPECT_FALSE(r.success);
  EXPECT_NE(r.error.find("too long"), std::string::npos) << r.error;
  EXPECT_EQ(r.error.find("traversal"), std::string::npos) << r.error;
}

TEST_F(ArchiveExtractTest, FormatHintIgnoresCase) {
  const fs::path upper = root_ / "MODEL.TAR.GZ";
  ASSERT_TRUE(WriteArchive(upper, {File("a", "b")}, Filter::kGzip));
  const ArchiveProbeResult probe = ArchiveHelper::Probe(upper.string());
  EXPECT_TRUE(probe.ok);
  EXPECT_EQ(probe.format, "tar.gz");
}

TEST_F(ArchiveExtractTest, ProbeMapsTruncatedAndUnsupported) {
  ASSERT_TRUE(WriteArchive(archive_, {File("a", "b")}, Filter::kGzip));
  ArchiveProbeResult ok = ArchiveHelper::Probe(archive_.string());
  EXPECT_TRUE(ok.ok);
  EXPECT_EQ(ok.format, "tar.gz");

  ArchiveProbeResult shorter =
      ArchiveHelper::Probe(archive_.string(), static_cast<long long>(fs::file_size(archive_)) + 1);
  EXPECT_FALSE(shorter.ok);
  EXPECT_EQ(shorter.error_code, "DOWNLOAD_INTEGRITY_TRUNCATED");

  const fs::path junk = root_ / "junk.tar.gz";
  std::ofstream(junk) << "this is not an archive at all, just text that fills a block of bytes";
  ArchiveProbeResult bad = ArchiveHelper::Probe(junk.string());
  EXPECT_FALSE(bad.ok);
  EXPECT_EQ(bad.error_code, "DOWNLOAD_EXTRACT_UNSUPPORTED_FORMAT");

  ArchiveProbeResult missing = ArchiveHelper::Probe((root_ / "nope.tar.gz").string());
  EXPECT_FALSE(missing.ok);
  EXPECT_EQ(missing.error_code, "DOWNLOAD_INTEGRITY_TRUNCATED");
}

/** Lowers the descriptor soft limit for the life of the object. */
class FdLimit {
 public:
  explicit FdLimit(rlim_t soft) {
    ::getrlimit(RLIMIT_NOFILE, &old_);
    rlimit lim = old_;
    lim.rlim_cur = soft;
    ::setrlimit(RLIMIT_NOFILE, &lim);
  }
  ~FdLimit() { ::setrlimit(RLIMIT_NOFILE, &old_); }

 private:
  rlimit old_{};
};

constexpr int kDeepLevels = 447;

/** Entries of the descriptor-limit cases: a link chain that escapes, a model file, deep nesting. */
std::vector<Spec> DeepEscapingEntries() {
  std::vector<Spec> entries = {Dir("s/"), Symlink("s/up", ".."), Symlink("esc", "s/up/.."),
                               File("model.onnx", "weights")};
  std::string path;
  for (int i = 0; i < kDeepLevels; ++i) {
    path += "n/";
    entries.push_back(Dir(path));
  }
  return entries;
}

TEST_F(ArchiveExtractTest, DeepNestingUnderTheDescriptorLimitStillRemovesTheEscapingLink) {
  const std::vector<Spec> entries = DeepEscapingEntries();
  ASSERT_TRUE(WriteArchive(archive_, entries, Filter::kGzip));
  ExtractionResult r;
  {
    const FdLimit limit(256);
    r = ArchiveHelper::Extract(archive_.string(), target_.string(), false, 0, nullptr, "op");
  }
  EXPECT_FALSE(r.success);
  EXPECT_FALSE(r.error.empty());
  EXPECT_FALSE(fs::exists(fs::symlink_status(target_ / "esc")));
  ExpectNothingEscaped();
}

TEST_F(ArchiveExtractTest, ResumeIntoADeepTargetHoldingAnEscapingLinkRemovesIt) {
  fs::create_directories(target_ / "s");
  fs::create_directory_symlink("..", target_ / "s" / "up");
  fs::create_directory_symlink("s/up/..", target_ / "esc");
  {
    int fd = ::open((target_ / "n").c_str(), O_RDONLY);  // not there yet: create level by level
    if (fd >= 0) ::close(fd);
    ASSERT_EQ(::mkdir((target_ / "n").c_str(), 0755), 0);
    fd = ::open((target_ / "n").c_str(), O_RDONLY | O_DIRECTORY);
    ASSERT_GE(fd, 0);
    for (int i = 1; i < kDeepLevels; ++i) {
      ASSERT_EQ(::mkdirat(fd, "n", 0755), 0);
      const int next = ::openat(fd, "n", O_RDONLY | O_DIRECTORY);
      ::close(fd);
      ASSERT_GE(next, 0);
      fd = next;
    }
    ::close(fd);
  }
  ASSERT_TRUE(WriteArchive(archive_, {File("a.txt", "x")}, Filter::kGzip));
  ExtractionResult r;
  {
    const FdLimit limit(256);
    r = ArchiveHelper::Extract(archive_.string(), target_.string(), false, 0, nullptr, "op");
  }
  EXPECT_FALSE(r.success);
  EXPECT_NE(r.error.find("Blocked symlink"), std::string::npos) << r.error;
  EXPECT_FALSE(fs::exists(fs::symlink_status(target_ / "esc")));
  EXPECT_FALSE(fs::exists(target_ / "a.txt"));
  ExpectNothingEscaped();
}

TEST_F(ArchiveExtractTest, TwoExtractionsIntoOneTargetRunOneAfterTheOther) {
  ASSERT_TRUE(WriteArchive(archive_, {File("a.bin", Pseudo(256 * 1024, 3)), File("b.txt", "b")},
                           Filter::kNone));
  std::mutex m;
  std::condition_variable cv;
  bool first_inside = false;
  bool release_first = false;
  std::atomic<bool> second_started{false};
  ExtractionResult first, second;
  std::thread a([&] {
    bool blocked = false;
    first = ArchiveHelper::Extract(
        archive_.string(), target_.string(), false, 0,
        [&](long long, long long, double, int) {
          if (blocked) return;
          blocked = true;
          std::unique_lock<std::mutex> lock(m);
          first_inside = true;
          cv.notify_all();
          cv.wait(lock, [&] { return release_first; });
        },
        "first");
  });
  {
    std::unique_lock<std::mutex> lock(m);
    ASSERT_TRUE(cv.wait_for(lock, std::chrono::seconds(10), [&] { return first_inside; }));
  }
  std::thread b([&] {
    second = ArchiveHelper::Extract(
        archive_.string(), (target_.string() + "/"), false, 0,
        [&](long long, long long, double, int) { second_started = true; }, "second");
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  EXPECT_FALSE(second_started.load()) << "the second extraction ran while the first held the target";
  {
    std::lock_guard<std::mutex> lock(m);
    release_first = true;
  }
  cv.notify_all();
  a.join();
  b.join();
  EXPECT_TRUE(first.success) << first.error;
  EXPECT_TRUE(second.success) << second.error;
  EXPECT_TRUE(second_started.load());
}

}  // namespace
