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
 * - `pa_prepare_path_for_overwrite(path)` runs immediately before the SDK opens a caller's
 *   path for a write that truncates in place (never earlier: a request that fails validation
 *   must leave the file alone). A regular file whose inode is adopted is unlinked first, so the
 *   open creates a new inode and the buffer keeps the old one. When the unlink fails, the
 *   result is `Refused` and the caller must not open the path. A symlink is followed, as the
 *   truncating open follows it: the inode the open would truncate is the one that is checked
 *   and unlinked. Writes that replace the path atomically (write to a temporary file, rename)
 *   do not need it.
 * - `PaFileStamp` holds inode, size and mtime at map time; a buffer compares it with the file
 *   before it reads (`PaMmapRegion::sourceModified`). Size is compared exactly and mtime at
 *   whole-second granularity: FUSE and sdcardfs mounts report timestamps with a different
 *   precision through `stat(path)` than through `fstat(fd)`, and the stamp is taken from the
 *   path after the file is mapped, so both sides come from the same lookup. A rewrite that
 *   keeps the size and happens in the same second as the map is not detected.
 *
 * - `PaOutputSnapshot` records what a destination path named before an encode or export wrote
 *   to it: nothing, or a file's (device, inode, size, mtime). After a failed write
 *   `pa_output_is_ours` says whether the path now names a file the write created, replaced or
 *   rewrote in place (truncated), the only file a failure may delete. A file that was already
 *   there and is unchanged (a refused or early-failed write) is the caller's and stays.
 *
 * Header only, with its own mutex: entries are destroyed (and unregistered) while the
 * registry map lock is held, so this cannot share that lock.
 */

#include <cerrno>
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
  /** Size exactly, mtime at second granularity (see the header comment). */
  bool sameContentStamp(const PaFileStamp &o) const {
    return size == o.size && mtimeSec == o.mtimeSec;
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

enum class PaPrepareResult {
  /** Nothing to do: the path is missing, not a regular file or not adopted. */
  NotAdopted = 0,
  /** The path named an adopted file and was unlinked: the open creates a new inode. */
  Unlinked = 1,
  /** The path names an adopted file that could not be unlinked: do not open it for writing. */
  Refused = 2,
};

/**
 * Message for a write that was refused because the path's file is adopted and cannot be replaced.
 * The public code of such a refusal is `AUDIO_FILE_WRITE_FAILED`; the callers pass it separately.
 */
inline const char *pa_prepare_refused_message() {
  return "the file is mapped by an audio buffer and cannot be replaced";
}

/**
 * Call immediately before opening `path` for a write that truncates it. When `path` is a
 * regular file whose inode an offline buffer maps, the file is unlinked, so the write goes to
 * a new inode and the buffer keeps the old one. When that unlink fails the result is
 * `Refused`: truncating the mapped inode would corrupt the buffer. A path that does not exist,
 * is not a regular file or is not adopted is left alone.
 */
inline PaPrepareResult pa_prepare_path_for_overwrite(const std::string &path) {
  if (path.empty()) return PaPrepareResult::NotAdopted;
  char resolved[PATH_MAX];
  if (::realpath(path.c_str(), resolved) == nullptr) return PaPrepareResult::NotAdopted;
  struct stat st {};
  if (::lstat(resolved, &st) != 0 || !S_ISREG(st.st_mode)) return PaPrepareResult::NotAdopted;
  if (!pa_adopted_files::contains(static_cast<uint64_t>(st.st_dev),
                                  static_cast<uint64_t>(st.st_ino))) {
    return PaPrepareResult::NotAdopted;
  }
  return ::unlink(resolved) == 0 ? PaPrepareResult::Unlinked : PaPrepareResult::Refused;
}

/**
 * What a destination path named before a write: nothing, or the file `(dev, ino)` with its size
 * and modification time (nanoseconds), so a rewrite in place can be told from an untouched file.
 */
struct PaOutputSnapshot {
  bool taken = false;
  bool existed = false;
  uint64_t dev = 0;
  uint64_t ino = 0;
  int64_t size = 0;
  int64_t mtimeSec = 0;
  int64_t mtimeNsec = 0;
};

/** Records what `path` names now (symlinks are followed, as the write's open follows them). */
inline PaOutputSnapshot pa_snapshot_output(const std::string &path) {
  PaOutputSnapshot snap;
  if (path.empty()) return snap;
  struct stat st {};
  if (::stat(path.c_str(), &st) == 0) {
    snap.existed = true;
    snap.dev = static_cast<uint64_t>(st.st_dev);
    snap.ino = static_cast<uint64_t>(st.st_ino);
    const PaFileStamp stamp = PaFileStamp::fromStat(st);
    snap.size = stamp.size;
    snap.mtimeSec = stamp.mtimeSec;
    snap.mtimeNsec = stamp.mtimeNsec;
    snap.taken = true;
  } else if (errno == ENOENT) {
    snap.taken = true;
  }
  return snap;
}

/**
 * True when `path` now names a file the write produced: the path was absent, it names a
 * different inode, or it names the same inode with a changed size or modification time (the
 * write truncated or rewrote it, so what is left is a partial file). False when there is no
 * snapshot, the path names nothing, or the file is untouched (a refused or early-failed write
 * leaves the caller's file as it was).
 */
inline bool pa_output_is_ours(const PaOutputSnapshot &before, const std::string &path) {
  if (!before.taken || path.empty()) return false;
  struct stat st {};
  if (::stat(path.c_str(), &st) != 0) return false;
  if (!before.existed) return true;
  if (before.dev != static_cast<uint64_t>(st.st_dev) ||
      before.ino != static_cast<uint64_t>(st.st_ino)) {
    return true;
  }
  const PaFileStamp now = PaFileStamp::fromStat(st);
  return now.size != before.size || now.mtimeSec != before.mtimeSec ||
         now.mtimeNsec != before.mtimeNsec;
}
