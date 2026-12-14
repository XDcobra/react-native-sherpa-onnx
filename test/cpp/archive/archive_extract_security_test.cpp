// Host test of the shared archive extractor (android/src/main/cpp/archive): hostile archives are
// refused without touching anything outside the target, real model-shaped archives extract, and the
// SHA-256, progress, cancel and resume semantics hold. Every archive is built here with libarchive's
// write API; nothing binary is committed.
#include "sherpa-onnx-archive-extractor.h"

#include <archive.h>
#include <archive_entry.h>
#include <gtest/gtest.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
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

  /** Nothing in the watched directory except the target and the (untouched) outside dir. */
  void ExpectNothingEscaped() {
    std::vector<std::string> names;
    for (const auto& e : fs::directory_iterator(root_ / "outer")) {
      names.push_back(e.path().filename().string());
    }
    std::sort(names.begin(), names.end());
    EXPECT_EQ(names, (std::vector<std::string>{"outside", "target"}));
    EXPECT_TRUE(fs::is_empty(outside_));
    EXPECT_FALSE(fs::exists(root_ / "escape.txt"));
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

TEST_F(ArchiveExtractTest, RefusesAWriteThroughASymlinkAlreadyOnDisk) {
  fs::create_directories(target_);
  fs::create_directory_symlink(outside_, target_ / "evil");
  const ExtractionResult r = Run({File("evil/payload.txt", "x")});
  EXPECT_FALSE(r.success);
  EXPECT_FALSE(r.error.empty());
  EXPECT_FALSE(fs::exists(outside_ / "payload.txt"));
  EXPECT_TRUE(fs::is_empty(outside_));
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

}  // namespace
