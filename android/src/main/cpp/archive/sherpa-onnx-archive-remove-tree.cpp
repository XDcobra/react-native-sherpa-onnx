/**
 * sherpa-onnx-archive-remove-tree.cpp
 *
 * No-follow recursive delete shared by Android and iOS (see the header).
 */
#include "sherpa-onnx-archive-remove-tree.h"

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <vector>

namespace {

constexpr int kMaxDepth = 512;

struct RemoveState {
  RemoveTreeResult* result;
  void Fail(int err, const std::string& path, const char* what) {
    if (!result->message.empty()) return;
    result->code = (err == EACCES || err == EPERM || err == EROFS) ? "FILEIO_PERMISSION_DENIED"
                                                                    : "FILEIO_WRITE_FAILED";
    result->message = std::string(what) + " " + path + ": " + std::strerror(err);
  }
};

/** Removes `name` in the directory `parent_fd`; `shown` is its path for messages. */
void RemoveAt(int parent_fd, const std::string& name, const std::string& shown, int depth,
              RemoveState* state) {
  struct stat st {};
  if (::fstatat(parent_fd, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0) {
    if (errno != ENOENT) state->Fail(errno, shown, "Failed to stat");
    return;
  }
  if (!S_ISDIR(st.st_mode)) {
    // A file, a link (never followed) or anything else: one unlink.
    if (::unlinkat(parent_fd, name.c_str(), 0) != 0 && errno != ENOENT) {
      state->Fail(errno, shown, "Failed to remove");
    }
    return;
  }
  if (depth >= kMaxDepth) {
    state->Fail(ELOOP, shown, "Too deep to remove");
    return;
  }
  const int fd = ::openat(parent_fd, name.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
  if (fd < 0) {
    if (errno == ENOENT) return;
    if (errno == ELOOP || errno == ENOTDIR) {
      // Swapped for a link (or a file) since the stat: remove that, never follow it.
      if (::unlinkat(parent_fd, name.c_str(), 0) != 0 && errno != ENOENT) {
        state->Fail(errno, shown, "Failed to remove");
      }
      return;
    }
    state->Fail(errno, shown, "Failed to open");
    return;
  }
  // The descriptor is the directory itself: making it writable for its own entries cannot reach
  // anything else (an archive could have left it read-only).
  if ((st.st_mode & S_IRWXU) != S_IRWXU) ::fchmod(fd, (st.st_mode & 07777) | S_IRWXU);

  DIR* dir = ::fdopendir(fd);
  if (dir == nullptr) {
    state->Fail(errno, shown, "Failed to list");
    ::close(fd);
    return;
  }
  // Names first, then the removals: no unlink while readdir walks the same directory.
  std::vector<std::string> names;
  while (struct dirent* e = ::readdir(dir)) {
    if (std::strcmp(e->d_name, ".") == 0 || std::strcmp(e->d_name, "..") == 0) continue;
    names.emplace_back(e->d_name);
  }
  for (const std::string& child : names) {
    RemoveAt(::dirfd(dir), child, shown + "/" + child, depth + 1, state);
  }
  ::closedir(dir);
  if (::unlinkat(parent_fd, name.c_str(), AT_REMOVEDIR) != 0 && errno != ENOENT) {
    state->Fail(errno, shown, "Failed to remove");
  }
}

}  // namespace

RemoveTreeResult RemoveTreeNoFollow(const std::string& raw_path) {
  RemoveTreeResult result;
  std::string path = raw_path;
  while (path.size() > 1 && path.back() == '/') path.pop_back();
  const size_t slash = path.rfind('/');
  const std::string name = slash == std::string::npos ? path : path.substr(slash + 1);
  if (path.empty() || name.empty() || name == "." || name == "..") {
    result.code = "FILEIO_INVALID_ARGUMENT";
    result.message = "Not a removable path: '" + raw_path + "'";
    return result;
  }
  const std::string parent =
      slash == std::string::npos ? "." : (slash == 0 ? "/" : path.substr(0, slash));

  struct stat st {};
  if (::lstat(path.c_str(), &st) != 0) {
    if (errno == ENOENT || errno == ENOTDIR) {
      result.ok = true;  // nothing there
      return result;
    }
    RemoveState state{&result};
    state.Fail(errno, path, "Failed to stat");
    return result;
  }
  const int parent_fd = ::open(parent.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (parent_fd < 0) {
    RemoveState state{&result};
    state.Fail(errno, parent, "Failed to open");
    return result;
  }
  RemoveState state{&result};
  RemoveAt(parent_fd, name, path, 0, &state);
  ::close(parent_fd);
  result.removed = true;
  result.ok = result.message.empty();
  return result;
}
