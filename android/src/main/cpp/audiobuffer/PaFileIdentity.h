#pragma once

/**
 * Identity of the files an offline buffer maps without owning them.
 *
 * An offline buffer can adopt a caller's file (the spool of a live recording over the
 * file threshold) and map it instead of copying it. Two things break such a mapping:
 * the same inode being truncated or rewritten in place (Android: SIGBUS or silently new
 * data; iOS: the file turns into anonymous memory), and the same inode being changed
 * from outside the SDK. Deleting, renaming or replacing the path is harmless: the mapping
 * keeps the old inode alive.
 *
 * - `pa_adopted_files` counts the (device, inode) pairs that are mapped this way.
 * - `pa_prepare_path_for_overwrite(path)` runs before the SDK opens a caller's path for a
 *   truncating write. A regular file whose inode is adopted is unlinked first, so the open
 *   creates a new inode and the buffer keeps the old one.
 * - `PaFileStamp` holds inode, size and mtime at map time; a buffer compares it with the file
 *   before it reads (`PaMmapRegion::sourceModified`).
 *
 * Header only, with its own mutex: entries are destroyed (and unregistered) while the
 * registry map lock is held, so this cannot share that lock.
 */

#include <climits>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <mutex>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

struct PaFileStamp {
  uint64_t dev = 0;
  uint64_t ino = 0;
  int64_t size = 0;
  int64_t mtimeSec = 0;
  int64_t mtimeNsec = 0;
  bool valid = false;

  static PaFileStamp fromStat(const struct stat &st) {
    PaFileStamp s;
    s.dev = static_cast<uint64_t>(st.st_dev);
    s.ino = static_cast<uint64_t>(st.st_ino);
    s.size = static_cast<int64_t>(st.st_size);
#if defined(__APPLE__)
    s.mtimeSec = static_cast<int64_t>(st.st_mtimespec.tv_sec);
    s.mtimeNsec = static_cast<int64_t>(st.st_mtimespec.tv_nsec);
#else
    s.mtimeSec = static_cast<int64_t>(st.st_mtim.tv_sec);
    s.mtimeNsec = static_cast<int64_t>(st.st_mtim.tv_nsec);
#endif
    s.valid = true;
    return s;
  }

  bool sameInode(const PaFileStamp &o) const { return dev == o.dev && ino == o.ino; }
  bool sameContentStamp(const PaFileStamp &o) const {
    return size == o.size && mtimeSec == o.mtimeSec && mtimeNsec == o.mtimeNsec;
  }
};

namespace pa_adopted_files {

struct Registry {
  std::mutex mutex;
  std::map<std::pair<uint64_t, uint64_t>, int> counts;
};

inline Registry &registry() {
  static Registry r;
  return r;
}

inline void add(const PaFileStamp &s) {
  if (!s.valid) return;
  Registry &r = registry();
  std::lock_guard<std::mutex> lock(r.mutex);
  ++r.counts[{s.dev, s.ino}];
}

inline void remove(const PaFileStamp &s) {
  if (!s.valid) return;
  Registry &r = registry();
  std::lock_guard<std::mutex> lock(r.mutex);
  auto it = r.counts.find({s.dev, s.ino});
  if (it == r.counts.end()) return;
  if (--it->second <= 0) r.counts.erase(it);
}

inline bool contains(uint64_t dev, uint64_t ino) {
  Registry &r = registry();
  std::lock_guard<std::mutex> lock(r.mutex);
  return r.counts.find({dev, ino}) != r.counts.end();
}

/** Number of distinct adopted files (tests). */
inline size_t size() {
  Registry &r = registry();
  std::lock_guard<std::mutex> lock(r.mutex);
  return r.counts.size();
}

}  // namespace pa_adopted_files

/**
 * Call before opening `path` for a write that truncates it. When `path` is a regular file
 * whose inode an offline buffer maps, the file is unlinked, so the write goes to a new
 * inode and the buffer keeps the old one. Returns true when it unlinked. A path that does
 * not exist, is not a regular file or is not adopted is left alone.
 */
inline bool pa_prepare_path_for_overwrite(const std::string &path) {
  if (path.empty()) return false;
  char resolved[PATH_MAX];
  if (::realpath(path.c_str(), resolved) == nullptr) return false;
  struct stat st {};
  if (::lstat(resolved, &st) != 0 || !S_ISREG(st.st_mode)) return false;
  if (!pa_adopted_files::contains(static_cast<uint64_t>(st.st_dev),
                                  static_cast<uint64_t>(st.st_ino))) {
    return false;
  }
  return ::unlink(resolved) == 0;
}
