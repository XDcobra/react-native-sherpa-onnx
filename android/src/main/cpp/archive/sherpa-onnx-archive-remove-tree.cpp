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

struct RemoveState {
  RemoveTreeResult* result;
  void Fail(int err, const std::string& path, const char* what) {
    if (!result->message.empty()) return;
    result->code = (err == EACCES || err == EPERM || err == EROFS) ? "FILEIO_PERMISSION_DENIED"
                                                                    : "FILEIO_WRITE_FAILED";
    result->message = std::string(what) + " " + path + ": " + std::strerror(err);
  }
};

/** One directory of the walk: what is left to remove in it, and how to recognise it again. */
struct Frame {
  std::string name;   // in its parent
  std::string shown;  // path for messages
  // The types of struct stat itself: 32-bit bionic widens st_dev/st_ino beyond dev_t/ino_t.
  decltype(stat::st_dev) dev = 0;
  decltype(stat::st_ino) ino = 0;
  std::vector<std::string> names;  // entries not handled yet
  size_t next = 0;
};

/** Unlinks `name` of `dir_fd` (a file, a link, anything that is not a directory). */
void UnlinkAt(int dir_fd, const std::string& name, const std::string& shown, RemoveState* state) {
  if (::unlinkat(dir_fd, name.c_str(), 0) != 0 && errno != ENOENT) {
    state->Fail(errno, shown, "Failed to remove");
  }
}

/**
 * Makes the opened directory writable for its own entries (an archive could have left it read-only;
 * the descriptor is the directory itself, so this cannot reach anything else) and reads its names.
 * Names first, then the removals: no unlink while readdir walks the same directory.
 */
bool ReadNames(int fd, mode_t mode, const std::string& shown, std::vector<std::string>* names,
               RemoveState* state) {
  if ((mode & S_IRWXU) != S_IRWXU) ::fchmod(fd, (mode & 07777) | S_IRWXU);
  const int list_fd = ::dup(fd);  // fdopendir takes the descriptor it is given
  DIR* dir = list_fd < 0 ? nullptr : ::fdopendir(list_fd);
  if (dir == nullptr) {
    state->Fail(errno, shown, "Failed to list");
    if (list_fd >= 0) ::close(list_fd);
    return false;
  }
  while (struct dirent* e = ::readdir(dir)) {
    if (std::strcmp(e->d_name, ".") == 0 || std::strcmp(e->d_name, "..") == 0) continue;
    names->emplace_back(e->d_name);
  }
  ::closedir(dir);
  return true;
}

/**
 * Removes `name` in the directory `parent_fd` (`shown` is its path for messages) without following
 * links and without a depth limit: the walk is iterative and holds one directory descriptor of the
 * tree at a time (plus `parent_fd`). It descends with openat(O_NOFOLLOW | O_DIRECTORY) from the
 * current directory and climbs back with openat(".."), checking device and inode against the frame it
 * left, so a directory swapped meanwhile ends the walk with an error instead of being followed.
 */
void RemoveTree(int parent_fd, const std::string& name, const std::string& shown,
                RemoveState* state) {
  struct stat st {};
  if (::fstatat(parent_fd, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0) {
    if (errno != ENOENT) state->Fail(errno, shown, "Failed to stat");
    return;
  }
  if (!S_ISDIR(st.st_mode)) {
    UnlinkAt(parent_fd, name, shown, state);  // a file, a link (never followed) or anything else
    return;
  }

  // Opens a directory entry of `dir_fd`; returns -1 when it is gone or was removed as a non-directory.
  auto open_child = [state](int dir_fd, const std::string& child, const std::string& child_shown) {
    const int fd =
        ::openat(dir_fd, child.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd >= 0) return fd;
    if (errno == ENOENT) return -1;
    if (errno == ELOOP || errno == ENOTDIR) {
      // Swapped for a link (or a file) since the stat: remove that, never follow it.
      UnlinkAt(dir_fd, child, child_shown, state);
      return -1;
    }
    state->Fail(errno, child_shown, "Failed to open");
    return -1;
  };

  std::vector<Frame> stack;
  int cur = open_child(parent_fd, name, shown);
  if (cur < 0) return;
  {
    Frame root{name, shown, st.st_dev, st.st_ino, {}, 0};
    if (!ReadNames(cur, st.st_mode, shown, &root.names, state)) {
      ::close(cur);
      return;
    }
    stack.push_back(std::move(root));
  }

  while (!stack.empty()) {
    Frame& f = stack.back();
    if (f.next < f.names.size()) {
      const std::string child = f.names[f.next++];
      const std::string child_shown = f.shown + "/" + child;
      struct stat cst {};
      if (::fstatat(cur, child.c_str(), &cst, AT_SYMLINK_NOFOLLOW) != 0) {
        if (errno != ENOENT) state->Fail(errno, child_shown, "Failed to stat");
        continue;
      }
      if (!S_ISDIR(cst.st_mode)) {
        UnlinkAt(cur, child, child_shown, state);
        continue;
      }
      const int child_fd = open_child(cur, child, child_shown);
      if (child_fd < 0) continue;
      Frame next{child, child_shown, cst.st_dev, cst.st_ino, {}, 0};
      if (!ReadNames(child_fd, cst.st_mode, child_shown, &next.names, state)) {
        ::close(child_fd);
        continue;  // stays in place: its parent then fails to be removed and reports it
      }
      ::close(cur);  // one descriptor per level is never kept
      cur = child_fd;
      stack.push_back(std::move(next));
      continue;
    }

    // Everything below this directory is handled: climb to its parent and remove it there.
    const std::string done_name = f.name;
    const std::string done_shown = f.shown;
    int up_fd = parent_fd;
    if (stack.size() > 1) {
      const Frame& parent = stack[stack.size() - 2];
      up_fd = ::openat(cur, "..", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
      struct stat ust {};
      if (up_fd < 0 || ::fstat(up_fd, &ust) != 0 || ust.st_dev != parent.dev ||
          ust.st_ino != parent.ino) {
        state->Fail(up_fd < 0 ? errno : ESTALE, parent.shown, "Lost the directory while removing");
        if (up_fd >= 0) ::close(up_fd);
        ::close(cur);
        return;  // the rest cannot be reached safely
      }
    }
    ::close(cur);
    if (::unlinkat(up_fd, done_name.c_str(), AT_REMOVEDIR) != 0 && errno != ENOENT) {
      state->Fail(errno, done_shown, "Failed to remove");
    }
    stack.pop_back();
    if (stack.empty()) return;
    cur = up_fd;
  }
}

}  // namespace

RemoveTreeResult RemoveTreeNoFollow(const std::string& raw_path) {
  RemoveTreeResult result;
  // A NUL would cut the path short at the C API (a different path than the one asked for).
  if (raw_path.find('\0') != std::string::npos) {
    result.code = "FILEIO_INVALID_ARGUMENT";
    result.message = "Not a removable path: contains a NUL character";
    return result;
  }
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
  RemoveTree(parent_fd, name, path, &state);
  ::close(parent_fd);
  result.removed = true;
  result.ok = result.message.empty();
  return result;
}
