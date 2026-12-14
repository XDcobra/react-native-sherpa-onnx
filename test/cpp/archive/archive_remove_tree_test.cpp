// Host test of the SDK's one delete for model and download paths (RemoveTreeNoFollow): a symbolic
// link anywhere in the tree is removed, never followed, so nothing outside the tree is touched.
#include "sherpa-onnx-archive-remove-tree.h"

#include <gtest/gtest.h>
#include <fcntl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

namespace fs = std::filesystem;

namespace {

class RemoveTreeTest : public ::testing::Test {
 protected:
  void SetUp() override {
    static std::atomic<int> counter{0};
    const char* tmp = std::getenv("TMPDIR");
    root_ = fs::path(tmp && *tmp ? tmp : "/tmp") /
            ("remove_tree_test_" + std::to_string(::getpid()) + "_" + std::to_string(counter++));
    fs::remove_all(root_);
    tree_ = root_ / "model";
    outside_ = root_ / "outside";
    fs::create_directories(tree_);
    fs::create_directories(outside_ / "sub");
    Write(outside_ / "keep.txt", "keep");
    Write(outside_ / "sub" / "keep2.txt", "keep");
  }
  void TearDown() override {
    std::error_code ec;
    fs::permissions(root_, fs::perms::owner_all, fs::perm_options::add, ec);
    fs::remove_all(root_, ec);
  }
  static void Write(const fs::path& p, const std::string& s) { std::ofstream(p) << s; }
  void ExpectOutsideUntouched() {
    EXPECT_TRUE(fs::exists(outside_ / "keep.txt"));
    EXPECT_TRUE(fs::exists(outside_ / "sub" / "keep2.txt"));
  }
  fs::path root_, tree_, outside_;
};

TEST_F(RemoveTreeTest, RemovesATreeWithoutFollowingLinksIntoIt) {
  fs::create_directories(tree_ / "a" / "b");
  Write(tree_ / "a" / "b" / "f.bin", "x");
  fs::create_directory_symlink(outside_, tree_ / "a" / "to_outside");
  fs::create_directory_symlink("../../../outside/sub", tree_ / "a" / "b" / "rel_outside");
  fs::create_symlink(outside_ / "keep.txt", tree_ / "file_link");
  fs::create_symlink("missing", tree_ / "dangling");
  const RemoveTreeResult r = RemoveTreeNoFollow(tree_.string());
  EXPECT_TRUE(r.ok) << r.message;
  EXPECT_TRUE(r.removed);
  EXPECT_FALSE(fs::exists(fs::symlink_status(tree_)));
  ExpectOutsideUntouched();
}

TEST_F(RemoveTreeTest, TheTreeItselfAsALinkIsUnlinkedNotFollowed) {
  fs::remove_all(tree_);
  fs::create_directory_symlink(outside_, tree_);
  const RemoveTreeResult r = RemoveTreeNoFollow(tree_.string() + "/");
  EXPECT_TRUE(r.ok) << r.message;
  EXPECT_FALSE(fs::exists(fs::symlink_status(tree_)));
  ExpectOutsideUntouched();
}

TEST_F(RemoveTreeTest, RemovesAFileAndTreatsAMissingPathAsDone) {
  Write(tree_ / "state.json", "{}");
  RemoveTreeResult r = RemoveTreeNoFollow((tree_ / "state.json").string());
  EXPECT_TRUE(r.ok);
  EXPECT_TRUE(r.removed);
  EXPECT_FALSE(fs::exists(tree_ / "state.json"));
  r = RemoveTreeNoFollow((tree_ / "state.json").string());
  EXPECT_TRUE(r.ok);
  EXPECT_FALSE(r.removed);
  r = RemoveTreeNoFollow((tree_ / "no" / "such" / "dir").string());
  EXPECT_TRUE(r.ok);
}

TEST_F(RemoveTreeTest, RemovesReadOnlyDirectories) {
  fs::create_directories(tree_ / "ro" / "inner");
  Write(tree_ / "ro" / "inner" / "f", "x");
  ::chmod((tree_ / "ro" / "inner").c_str(), 0500);
  ::chmod((tree_ / "ro").c_str(), 0500);
  const RemoveTreeResult r = RemoveTreeNoFollow(tree_.string());
  EXPECT_TRUE(r.ok) << r.message;
  EXPECT_FALSE(fs::exists(tree_));
}

TEST_F(RemoveTreeTest, RefusesDotNames) {
  for (const std::string& p : {std::string(""), tree_.string() + "/.", tree_.string() + "/..",
                               std::string("."), std::string("..")}) {
    const RemoveTreeResult r = RemoveTreeNoFollow(p);
    EXPECT_FALSE(r.ok) << p;
    EXPECT_EQ(r.code, "FILEIO_INVALID_ARGUMENT") << p;
  }
  EXPECT_TRUE(fs::exists(tree_));
  ExpectOutsideUntouched();
}

TEST_F(RemoveTreeTest, ReportsAFailureWithACode) {
  fs::create_directories(tree_ / "locked");
  Write(tree_ / "locked" / "f", "x");
  // The tree's contents go (its own mode is fixed through its descriptor), but its parent is read-only.
  ::chmod(tree_.c_str(), 0500);
  ::chmod(root_.c_str(), 0500);
  const RemoveTreeResult r = RemoveTreeNoFollow(tree_.string());
  ::chmod(root_.c_str(), 0700);
  if (::geteuid() == 0) GTEST_SKIP() << "root ignores permissions";
  EXPECT_FALSE(r.ok);
  EXPECT_EQ(r.code, "FILEIO_PERMISSION_DENIED") << r.message;
  EXPECT_NE(r.message.find("model"), std::string::npos) << r.message;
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

/** `depth` nested directories d/d/d... under `base`, built relative to descriptors (no long path). */
void MakeDeepTree(const fs::path& base, int depth, bool with_files) {
  int fd = ::open(base.c_str(), O_RDONLY | O_DIRECTORY);
  ASSERT_GE(fd, 0);
  for (int i = 0; i < depth; ++i) {
    ASSERT_EQ(::mkdirat(fd, "d", 0755), 0) << "level " << i;
    if (with_files) {
      const int f = ::openat(fd, "f", O_WRONLY | O_CREAT, 0644);
      if (f >= 0) ::close(f);
    }
    const int next = ::openat(fd, "d", O_RDONLY | O_DIRECTORY);
    ::close(fd);
    ASSERT_GE(next, 0);
    fd = next;
  }
  ::close(fd);
}

TEST_F(RemoveTreeTest, RemovesATreeDeeperThanTheDescriptorLimit) {
  const FdLimit limit(256);
  MakeDeepTree(tree_, 600, /*with_files=*/true);
  const RemoveTreeResult r = RemoveTreeNoFollow(tree_.string());
  EXPECT_TRUE(r.ok) << r.message;
  EXPECT_TRUE(r.removed);
  EXPECT_FALSE(fs::exists(fs::symlink_status(tree_)));
  ExpectOutsideUntouched();
}

TEST_F(RemoveTreeTest, RefusesAPathWithANulCharacter) {
  Write(tree_ / "keep", "x");
  const std::string nul_path = tree_.string() + std::string(1, '\0') + "/ignored";
  const RemoveTreeResult r = RemoveTreeNoFollow(nul_path);
  EXPECT_FALSE(r.ok);
  EXPECT_EQ(r.code, "FILEIO_INVALID_ARGUMENT");
  EXPECT_TRUE(fs::exists(tree_ / "keep"));  // the part before the NUL was not deleted
}

}  // namespace
