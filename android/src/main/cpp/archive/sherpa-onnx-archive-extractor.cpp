/**
 * sherpa-onnx-archive-extractor.cpp
 *
 * Extracts .tar.bz2 / .tar.zst / .tar.gz / .tar.xz archives to a target
 * directory with resumable extraction support and per-operation cancellation.
 * Computes SHA-256 of the archive during extraction. Shared by Android (JNI) and iOS.
 */
#include "sherpa-onnx-archive-extractor.h"

#ifdef HAVE_LIBARCHIVE
#include <archive.h>
#include <archive_entry.h>
#endif
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <climits>
#include <cstdarg>
#include <cstring>
#include <cstdio>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <vector>
#include "crypto/sha256.h"

#if defined(__ANDROID__)
#include <android/log.h>
#elif defined(__APPLE__)
#include <os/log.h>
#endif

using sherpa_onnx::crypto::Sha256Context;
using sherpa_onnx::crypto::sha256_final;
using sherpa_onnx::crypto::sha256_init;
using sherpa_onnx::crypto::sha256_update;

// ── Cancel state ─────────────────────────────────────────────────

std::mutex ArchiveHelper::cancel_mutex_;
std::map<std::string, ArchiveHelper::OperationState> ArchiveHelper::operations_;

void ArchiveHelper::BeginOperation(const std::string& operation_id) {
  std::lock_guard<std::mutex> lock(cancel_mutex_);
  OperationState& s = operations_[operation_id];
  if (s.pending == 0 && s.running == 0) s.cancelled = false;
  ++s.pending;
}

void ArchiveHelper::EndOperation(const std::string& operation_id) {
  std::lock_guard<std::mutex> lock(cancel_mutex_);
  auto it = operations_.find(operation_id);
  if (it == operations_.end()) return;
  if (it->second.pending > 0) --it->second.pending;
  if (it->second.pending == 0 && it->second.running == 0) operations_.erase(it);
}

void ArchiveHelper::StartOperation(const std::string& operation_id) {
  std::lock_guard<std::mutex> lock(cancel_mutex_);
  OperationState& s = operations_[operation_id];
  if (s.pending > 0) {
    --s.pending;  // the registration of BeginOperation, with any cancel that arrived meanwhile
  } else if (s.running == 0) {
    s.cancelled = false;
  }
  ++s.running;
}

void ArchiveHelper::FinishOperation(const std::string& operation_id) {
  std::lock_guard<std::mutex> lock(cancel_mutex_);
  auto it = operations_.find(operation_id);
  if (it == operations_.end()) return;
  if (it->second.running > 0) --it->second.running;
  if (it->second.pending == 0 && it->second.running == 0) operations_.erase(it);
}

void ArchiveHelper::CancelOperation(const std::string& operation_id) {
  std::lock_guard<std::mutex> lock(cancel_mutex_);
  auto it = operations_.find(operation_id);
  if (it != operations_.end()) it->second.cancelled = true;
}

bool ArchiveHelper::IsOperationCancelled(const std::string& operation_id) {
  std::lock_guard<std::mutex> lock(cancel_mutex_);
  auto it = operations_.find(operation_id);
  return it != operations_.end() && it->second.cancelled;
}

// ── Helpers ──────────────────────────────────────────────────────

namespace {

static std::string ToHex(const unsigned char* data, size_t size) {
  static const char* kHex = "0123456789abcdef";
  std::string out;
  out.reserve(size * 2);
  for (size_t i = 0; i < size; ++i) {
    unsigned char value = data[i];
    out.push_back(kHex[value >> 4]);
    out.push_back(kHex[value & 0x0F]);
  }
  return out;
}

#ifdef HAVE_LIBARCHIVE

/** Warning line (tag `SherpaOnnx:archive`): logcat on Android, the unified log on Apple, else stderr. */
#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 1, 2)))
#endif
static void ArchiveLogWarn(const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
#if defined(__ANDROID__)
  __android_log_vprint(ANDROID_LOG_WARN, "SherpaOnnx:archive", fmt, ap);
#else
  char buf[1024];
  std::vsnprintf(buf, sizeof(buf), fmt, ap);
#if defined(__APPLE__)
  os_log_with_type(OS_LOG_DEFAULT, OS_LOG_TYPE_DEFAULT, "[SherpaOnnx:archive] %{public}s", buf);
#else
  std::fprintf(stderr, "[SherpaOnnx:archive] %s\n", buf);
#endif
#endif
  va_end(ap);
}

// ── File-based read context ─────────────────────────────────────

struct FileReadContext {
  FILE* file = nullptr;
  std::array<unsigned char, 64 * 1024> buffer{};
  Sha256Context sha_ctx{};
  long long bytes_read = 0;
};

static la_ssize_t FileReadCallback(struct archive* archive, void* client_data, const void** buff) {
  auto* ctx = static_cast<FileReadContext*>(client_data);
  if (!ctx || !ctx->file) {
    archive_set_error(archive, EINVAL, "Invalid read context");
    return -1;
  }
  size_t bytes = fread(ctx->buffer.data(), 1, ctx->buffer.size(), ctx->file);
  if (bytes > 0) {
    sha256_update(&ctx->sha_ctx, ctx->buffer.data(), bytes);
    ctx->bytes_read += static_cast<long long>(bytes);
    *buff = ctx->buffer.data();
    return static_cast<la_ssize_t>(bytes);
  }
  if (feof(ctx->file)) return 0;
  archive_set_error(archive, errno, "Read error");
  return -1;
}

static int FileCloseCallback(struct archive*, void*) { return ARCHIVE_OK; }

static void DrainRemainingAndClose(FileReadContext* ctx) {
  if (!ctx || !ctx->file) return;
  size_t bytes = 0;
  while ((bytes = fread(ctx->buffer.data(), 1, ctx->buffer.size(), ctx->file)) > 0) {
    sha256_update(&ctx->sha_ctx, ctx->buffer.data(), bytes);
    ctx->bytes_read += static_cast<long long>(bytes);
  }
  fclose(ctx->file);
  ctx->file = nullptr;
}

// ── Stream-based read context ───────────────────────────────────

struct StreamReadContext {
  std::array<unsigned char, 64 * 1024> buffer{};
  Sha256Context sha_ctx{};
  long long bytes_read = 0;
  ArchiveHelper::StreamReadCallback read_cb = nullptr;
  void* user_data = nullptr;
};

/** Libarchive read callback; must not share a name with ArchiveHelper::StreamReadCallback (type alias). */
static la_ssize_t LibarchiveStreamRead(struct archive* archive, void* client_data, const void** buff) {
  auto* ctx = static_cast<StreamReadContext*>(client_data);
  if (!ctx || !ctx->read_cb) {
    archive_set_error(archive, EINVAL, "Invalid stream read context");
    return -1;
  }
  std::ptrdiff_t n = ctx->read_cb(ctx->buffer.data(), ctx->buffer.size(), ctx->user_data);
  if (n > 0) {
    sha256_update(&ctx->sha_ctx, ctx->buffer.data(), static_cast<size_t>(n));
    ctx->bytes_read += static_cast<long long>(n);
    *buff = ctx->buffer.data();
    return static_cast<la_ssize_t>(n);
  }
  if (n == 0) return 0;
  archive_set_error(archive, EINVAL, "Stream read error");
  return -1;
}

static int LibarchiveStreamClose(struct archive*, void*) { return ARCHIVE_OK; }

// ── Entry safety ─────────────────────────────────────────────────

/** Split a '/'-separated path into its components; empty and "." components are dropped. */
static std::vector<std::string> SplitComponents(const std::string& path) {
  std::vector<std::string> out;
  size_t start = 0;
  while (start <= path.size()) {
    size_t end = path.find('/', start);
    if (end == std::string::npos) end = path.size();
    if (end > start) {
      std::string c = path.substr(start, end - start);
      if (c != ".") out.push_back(std::move(c));
    }
    start = end + 1;
  }
  return out;
}

static std::string JoinComponents(const std::vector<std::string>& parts) {
  std::string out;
  for (const std::string& c : parts) {
    if (!out.empty()) out += '/';
    out += c;
  }
  return out;
}

/**
 * The one name of an archive path that every check and the write use: "." and empty parts dropped
 * ("./a//b/." is "a/b", "." and "./" are ""). ".." parts stay, for the traversal check to refuse.
 */
static std::string NormalizeArchivePath(const std::string& path) {
  return JoinComponents(SplitComponents(path));
}

/** True when the raw archive path is absolute or has a ".." component. */
static bool IsUnsafeArchivePath(const std::string& path) {
  if (!path.empty() && path[0] == '/') return true;
  for (const std::string& c : SplitComponents(path)) {
    if (c == "..") return true;
  }
  return false;
}

/** True when `path` is `root` (no trailing '/') or below it. */
static bool IsInsideRoot(const std::string& path, const std::string& root) {
  return path == root || (path.size() > root.size() && path.compare(0, root.size(), root) == 0 &&
                          path[root.size()] == '/');
}

/**
 * True when a symlink target, read from the directory of the link inside the archive, stays within
 * the archive root by its text (an absolute target never does). `link_path` is normalized. Chains
 * through other links are checked on the extracted tree (CheckLinksInsideTarget).
 */
static bool SymlinkTargetStaysInside(const std::string& link_path, const std::string& target) {
  if (target.empty() || target[0] == '/') return false;
  std::vector<std::string> dir = SplitComponents(link_path);
  if (!dir.empty()) dir.pop_back();
  int depth = static_cast<int>(dir.size());
  for (const std::string& c : SplitComponents(target)) {
    if (c == "..") {
      if (--depth < 0) return false;
    } else {
      ++depth;
    }
  }
  return true;
}

/**
 * The destination of a normalized archive path under the canonical target, checked against the real
 * file system without following the destination itself: walking down from the target with lstat, an
 * existing link among the parents (one an earlier entry or run left behind) is resolved and must stay
 * inside the target; the parts that do not exist yet are appended as they are. Returns "" when the
 * path is inside, else the refusal text. Fails closed on any file system error.
 */
static std::string ResolveInsideTarget(const std::string& archive_path,
                                       const std::string& canonical_target,
                                       std::string* full_path) {
  *full_path = canonical_target + archive_path;
  const std::string root = canonical_target.substr(0, canonical_target.size() - 1);
  if (full_path->size() >= PATH_MAX) return "Blocked path too long: " + archive_path;
  const std::vector<std::string> parts = SplitComponents(archive_path);
  std::string current = root;
  for (size_t i = 0; i + 1 < parts.size(); ++i) {
    if (parts[i].size() > NAME_MAX) return "Blocked path too long: " + archive_path;
    const std::string next = current + "/" + parts[i];
    struct stat st {};
    if (::lstat(next.c_str(), &st) != 0) {
      if (errno == ENOENT) break;  // the rest does not exist yet: nothing more to resolve
      if (errno == ENAMETOOLONG) return "Blocked path too long: " + archive_path;
      return "Blocked path traversal: " + archive_path;
    }
    if (S_ISLNK(st.st_mode)) {
      std::error_code ec;
      const std::string resolved = std::filesystem::canonical(next, ec).string();
      if (ec) {
        if (ec.value() == ENAMETOOLONG) return "Blocked path too long: " + archive_path;
        return "Blocked path traversal: " + archive_path;
      }
      if (!IsInsideRoot(resolved, root)) return "Blocked path traversal: " + archive_path;
      current = resolved;
    } else if (S_ISDIR(st.st_mode)) {
      current = next;
    } else {
      return "Blocked path traversal: " + archive_path;  // a file where a directory must be
    }
  }
  return "";
}

/**
 * Checks one entry before it is written, on its normalized name. Returns "" when it may be extracted
 * (with the absolute destination in full_path, and the absolute hard link target in hardlink_full when
 * it is a hard link), else the refusal text.
 */
static std::string CheckEntry(struct archive_entry* entry, const std::string& raw_path,
                              const std::string& entry_path, const std::string& canonical_target,
                              std::string* full_path, std::string* hardlink_full) {
  const auto type = archive_entry_filetype(entry);
  const char* hardlink = archive_entry_hardlink(entry);
  const char* symlink = archive_entry_symlink(entry);
  if (hardlink == nullptr && type != AE_IFREG && type != AE_IFDIR && type != AE_IFLNK) {
    return "Blocked unsupported entry type: " + raw_path;
  }
  if (IsUnsafeArchivePath(raw_path)) return "Blocked path traversal: " + raw_path;
  if (entry_path.empty()) return "Blocked entry naming the target itself: " + raw_path;
  std::string reason = ResolveInsideTarget(entry_path, canonical_target, full_path);
  if (!reason.empty()) return reason;
  if (hardlink != nullptr) {
    const std::string link_name = NormalizeArchivePath(hardlink);
    if (IsUnsafeArchivePath(hardlink) || link_name.empty() ||
        !ResolveInsideTarget(link_name, canonical_target, hardlink_full).empty()) {
      return "Blocked hard link outside the target: " + raw_path;
    }
  }
  // Keyed on the link text, not the file type: libarchive creates a symlink for any entry that has one.
  if (symlink != nullptr && !SymlinkTargetStaysInside(entry_path, symlink)) {
    return "Blocked symlink outside the target: " + raw_path;
  }
  return "";
}

/** Owner bits the extraction itself needs: directories u+rwx (to write into), files u+rw. */
static void EnsureOwnerAccess(struct archive_entry* entry) {
  if (archive_entry_symlink(entry) != nullptr || archive_entry_hardlink(entry) != nullptr) return;
  const auto type = archive_entry_filetype(entry);
  const auto perm = archive_entry_perm(entry);
  if (type == AE_IFDIR) {
    archive_entry_set_perm(entry, perm | 0700);
  } else if (type == AE_IFREG) {
    archive_entry_set_perm(entry, perm | 0600);
  }
}

// ── Links in the extracted tree ─────────────────────────────────

constexpr int kMaxLinkHops = 32;  // Darwin's MAXSYMLINKS (Linux allows 40): a longer chain is unusable there

/**
 * Resolves the symbolic link at `link_path` (absolute, its directory real) through its whole chain
 * with lstat / readlink: every link met on the way counts one hop; once a part does not exist the
 * rest is applied as text. Returns false for a loop, a chain over the hop limit or an unreadable
 * link; else the absolute result in `out`.
 */
static bool ResolveLinkChain(const std::string& link_path, std::string* out) {
  std::vector<std::string> current = SplitComponents(link_path);
  std::vector<std::string> pending;  // components still to apply, in reverse order
  int hops = 0;
  bool missing = false;
  auto push_text = [&pending](const std::string& text) {
    std::vector<std::string> parts = SplitComponents(text);
    for (auto it = parts.rbegin(); it != parts.rend(); ++it) pending.push_back(*it);
  };
  auto read_link = [](const std::string& path, std::string* text) {
    std::vector<char> buf(PATH_MAX + 1);
    const ssize_t n = ::readlink(path.c_str(), buf.data(), buf.size() - 1);
    if (n < 0) return false;
    text->assign(buf.data(), static_cast<size_t>(n));
    return true;
  };

  // The link itself is the first hop.
  std::string text;
  if (!read_link(link_path, &text)) return false;
  ++hops;
  current.pop_back();
  if (!text.empty() && text[0] == '/') current.clear();
  push_text(text);

  while (!pending.empty()) {
    const std::string c = pending.back();
    pending.pop_back();
    if (c == "..") {
      if (!current.empty()) current.pop_back();
      continue;
    }
    current.push_back(c);
    if (missing) continue;
    const std::string path = "/" + JoinComponents(current);
    struct stat st {};
    if (::lstat(path.c_str(), &st) != 0) {
      if (errno != ENOENT && errno != ENOTDIR) return false;
      missing = true;  // nothing below exists: the rest is plain text
      continue;
    }
    if (!S_ISLNK(st.st_mode)) continue;
    if (++hops > kMaxLinkHops) return false;
    if (!read_link(path, &text)) return false;
    current.pop_back();
    if (!text.empty() && text[0] == '/') current.clear();
    push_text(text);
  }
  *out = "/" + JoinComponents(current);
  return true;
}

/**
 * Walks the tree under the canonical target without following links and removes every symbolic link
 * whose chain leads outside it, loops or is over the hop limit (all are found first, then removed, so
 * a removal cannot hide a later one). A target that is itself no longer a real directory is removed
 * too. Returns "" when nothing had to go, else the refusal text naming the first such link.
 *
 * The walk holds at most one directory descriptor at a time: a directory is read completely and
 * closed before its subdirectories (an explicit stack, not a recursion or an iterator that keeps one
 * descriptor per level) are visited, so a deeply nested archive cannot exhaust the descriptor limit.
 * It fails closed: an entry that cannot be inspected counts as an escaping link, and the links found
 * so far are removed even when the walk itself fails (a failure then reports the walk error).
 */
static std::string CheckLinksInsideTarget(const std::string& canonical_target) {
  const std::string root = canonical_target.substr(0, canonical_target.size() - 1);
  struct stat root_st {};
  if (::lstat(root.c_str(), &root_st) != 0) return "";  // nothing extracted (or already removed)
  if (!S_ISDIR(root_st.st_mode)) {
    ::unlink(root.c_str());
    return "Blocked symlink outside the target: .";
  }
  std::vector<std::string> escaping;
  std::string walk_error;
  std::vector<std::string> stack{root};
  while (!stack.empty()) {
    const std::string dir_path = stack.back();
    stack.pop_back();
    DIR* dir = ::opendir(dir_path.c_str());
    if (dir == nullptr) {
      if (walk_error.empty()) {
        walk_error = "Failed to check the links of the target: " + dir_path.substr(root.size()) +
                     ": " + std::strerror(errno);
      }
      continue;
    }
    std::vector<std::string> names;
    while (struct dirent* e = ::readdir(dir)) {
      if (std::strcmp(e->d_name, ".") == 0 || std::strcmp(e->d_name, "..") == 0) continue;
      names.emplace_back(e->d_name);
    }
    ::closedir(dir);  // before the subdirectories are visited: one descriptor at a time
    for (const std::string& name : names) {
      const std::string path = dir_path + "/" + name;
      struct stat st {};
      if (::lstat(path.c_str(), &st) != 0) {
        escaping.push_back(path);  // cannot be inspected: not trusted
        continue;
      }
      if (S_ISDIR(st.st_mode)) {
        stack.push_back(path);
      } else if (S_ISLNK(st.st_mode)) {
        std::string resolved;
        if (!ResolveLinkChain(path, &resolved) || !IsInsideRoot(resolved, root)) {
          escaping.push_back(path);
        }
      }
    }
  }
  for (const std::string& link : escaping) ::unlink(link.c_str());
  if (!escaping.empty()) {
    return "Blocked symlink outside the target: " + escaping.front().substr(canonical_target.size());
  }
  return walk_error;
}

/**
 * Shared target preparation of file and stream extraction: merge into an existing directory (resume),
 * replace a file when forced, create the directory and return its canonical path with a trailing '/'.
 * An existing directory first gets the link pass: links an earlier run left (an older version, or one
 * stopped between an entry and the pass) that lead outside are removed and the extraction fails.
 * A target path that is itself a symbolic link is not followed: it is replaced when forced.
 */
static bool PrepareTarget(const std::string& target_path, bool force, std::string* canonical_target,
                          std::string* error) {
  std::error_code ec;
  const auto status = std::filesystem::symlink_status(target_path, ec);
  bool existed = false;
  if (std::filesystem::exists(status)) {
    if (std::filesystem::is_directory(status)) {
      existed = true;  // merge: extract into the existing directory (supports resume)
    } else if (force) {
      std::filesystem::remove(target_path, ec);
      if (ec) {
        *error = "Failed to remove target path: " + ec.message();
        return false;
      }
    } else {
      *error = "Target path already exists";
      return false;
    }
  }

  std::filesystem::create_directories(target_path, ec);
  if (ec) {
    *error = "Failed to create target directory: " + ec.message();
    return false;
  }

  *canonical_target = std::filesystem::canonical(target_path, ec).string();
  if (ec || canonical_target->empty()) {
    *error = "Failed to resolve target directory: " + ec.message();
    return false;
  }
  if (canonical_target->back() != '/') *canonical_target += '/';
  if (existed) {
    *error = CheckLinksInsideTarget(*canonical_target);
    if (!error->empty()) return false;
  }
  return true;
}

// ── Shared extraction core ──────────────────────────────────────

/**
 * Core extraction loop shared by file and stream extraction.
 * archive/disk must already be opened. Caller is responsible for cleanup.
 */
static ExtractionResult ExtractEntries(
    struct archive* archive,
    struct archive* disk,
    const std::string& canonical_target,
    long long total_bytes,
    int skip_entries,
    ArchiveHelper::ProgressCallback on_progress,
    const std::string& operation_id,
    // Lambda to get compressed bytes read so far (differs for file vs stream)
    std::function<long long()> get_bytes_read) {

  ExtractionResult result;
  struct archive_entry* entry = nullptr;
  int r = ARCHIVE_OK;
  long long extracted_bytes = 0;
  // Every return reports what was written so far (a pause or failure included).
  auto done = [&result, &extracted_bytes]() -> ExtractionResult {
    result.bytes_extracted = extracted_bytes;
    return result;
  };
  int entry_index = 0;
  int last_percent = -1;
  long long last_emit_bytes = 0;

  while ((r = archive_read_next_header(archive, &entry)) == ARCHIVE_OK || r == ARCHIVE_WARN) {
    if (r == ARCHIVE_WARN) {
      // e.g. an unknown pax keyword or a header the reader repaired: the entry is still usable.
      const char* warn = archive_error_string(archive);
      ArchiveLogWarn("read header %d: %s", entry_index, warn ? warn : "warning");
    }
    // ── Cancel check ──
    if (ArchiveHelper::IsOperationCancelled(operation_id)) {
      result.paused = true;
      // Last fully done is entry_index - 1 (header for `entry_index` not processed yet); during the
      // resume skip the entries before skip_entries are done from the earlier run.
      result.last_entry_index =
          std::max(result.last_entry_index, std::max(entry_index, skip_entries) - 1);
      return done();
    }

    // ── Skip phase (resume) ──
    if (entry_index < skip_entries) {
      archive_read_data_skip(archive);

      // Report skip progress so JS knows we're working
      if (on_progress && total_bytes > 0) {
        long long compressed_bytes = get_bytes_read();
        int percent = static_cast<int>((compressed_bytes * 100) / total_bytes);
        percent = std::clamp(percent, 0, 100);
        if (percent != last_percent) {
          last_percent = percent;
          on_progress(compressed_bytes, total_bytes, static_cast<double>(percent), entry_index);
        }
      }

      entry_index++;
      continue;
    }

    // ── Get entry path ──
    const char* current_path = archive_entry_pathname(entry);
    if (!current_path) {
      result.error = "Invalid entry path";
      return done();
    }

    // ── Security: one normalized name for the checks and the write ──
    const std::string raw_path(current_path);
    const std::string entry_path = NormalizeArchivePath(raw_path);
    if (entry_path.empty() && archive_entry_filetype(entry) == AE_IFDIR &&
        archive_entry_hardlink(entry) == nullptr && archive_entry_symlink(entry) == nullptr &&
        !IsUnsafeArchivePath(raw_path)) {
      // "./": the target itself, which exists already. Nothing to write.
      archive_read_data_skip(archive);
      result.last_entry_index = entry_index;
      result.last_entry_path = entry_path;
      entry_index++;
      continue;
    }
    std::string full_path;
    std::string hardlink_full;
    std::string blocked =
        CheckEntry(entry, raw_path, entry_path, canonical_target, &full_path, &hardlink_full);
    if (!blocked.empty()) {
      result.error = blocked;
      return done();
    }

    // ── Write header ──
    archive_entry_set_pathname(entry, full_path.c_str());
    if (archive_entry_hardlink(entry) != nullptr) {
      // A hard link names its target relative to the archive root, not to the process directory.
      archive_entry_set_hardlink(entry, hardlink_full.c_str());
    }
    EnsureOwnerAccess(entry);
    r = archive_write_header(disk, entry);
    if (r == ARCHIVE_WARN) {
      const char* warn = archive_error_string(disk);
      ArchiveLogWarn("write %s: %s", entry_path.c_str(), warn ? warn : "warning");
    } else if (r != ARCHIVE_OK) {
      const char* err = archive_error_string(disk);
      result.error = err ? std::string("Failed to write entry: ") + err : "Failed to write entry";
      return done();
    }

    // ── Write data blocks ──
    const void* buff = nullptr;
    size_t size = 0;
    la_int64_t offset = 0;

    while ((r = archive_read_data_block(archive, &buff, &size, &offset)) == ARCHIVE_OK) {
      if (ArchiveHelper::IsOperationCancelled(operation_id)) {
        result.paused = true;
        // Same as header pause: last fully extracted index is entry_index - 1 (current entry incomplete).
        result.last_entry_index = std::max(result.last_entry_index, entry_index - 1);
        return done();
      }

      r = archive_write_data_block(disk, buff, size, offset);
      if (r != ARCHIVE_OK) {
        const char* err = archive_error_string(disk);
        result.error = err ? std::string("Failed to write data: ") + err : "Failed to write data";
        return done();
      }

      extracted_bytes += static_cast<long long>(size);

      // ── Progress ──
      if (on_progress) {
        if (total_bytes > 0) {
          long long compressed_bytes = get_bytes_read();
          int percent = static_cast<int>((compressed_bytes * 100) / total_bytes);
          percent = std::clamp(percent, 0, 100);
          if (percent != last_percent) {
            last_percent = percent;
            on_progress(compressed_bytes, total_bytes, static_cast<double>(percent), entry_index);
          }
        } else if (extracted_bytes - last_emit_bytes >= 1024 * 1024) {
          last_emit_bytes = extracted_bytes;
          on_progress(extracted_bytes, total_bytes, 0.0, entry_index);
        }
      }
    }

    if (r != ARCHIVE_EOF && r != ARCHIVE_OK) {
      const char* err = archive_error_string(archive);
      result.error = err ? std::string("Failed to read data: ") + err : "Failed to read data";
      return done();
    }

    r = archive_write_finish_entry(disk);
    if (r == ARCHIVE_WARN) {
      const char* warn = archive_error_string(disk);
      ArchiveLogWarn("finish %s: %s", entry_path.c_str(), warn ? warn : "warning");
    } else if (r != ARCHIVE_OK) {
      const char* err = archive_error_string(disk);
      result.error = err ? std::string("Failed to finish entry: ") + err : "Failed to finish entry";
      return done();
    }

    // ── Mark entry as fully extracted ──
    result.last_entry_index = entry_index;
    result.last_entry_path = entry_path;
    entry_index++;
  }

  if (r != ARCHIVE_EOF) {
    // The headers ended on an error, not on the end of the archive: a truncated or corrupt archive.
    const char* err = archive_error_string(archive);
    result.error = err ? std::string("Failed to read archive: ") + err : "Failed to read archive";
    return done();
  }

  result.success = true;
  result.bytes_extracted = extracted_bytes;

  // Final progress: report uncompressed size so JS can store sizeOnDisk
  if (on_progress) {
    on_progress(extracted_bytes, extracted_bytes, 100.0, entry_index - 1);
  }

  return done();
}

/**
 * The link pass after an extraction (success, pause or failure): links leading outside the target
 * are removed. A success or pause with such a link becomes a failure; a failure keeps its own error.
 */
static void ApplyLinkPass(ExtractionResult* result, const std::string& canonical_target) {
  const std::string blocked = CheckLinksInsideTarget(canonical_target);
  if (blocked.empty() || !(result->success || result->paused)) return;
  result->success = false;
  result->paused = false;
  result->sha256.clear();
  result->error = blocked;
}

// ── Archive setup helper ────────────────────────────────────────

static void ConfigureArchiveFormats(struct archive* a) {
  archive_read_support_format_tar(a);
  archive_read_support_filter_bzip2(a);
  archive_read_support_filter_gzip(a);
  archive_read_support_filter_xz(a);
  archive_read_support_filter_zstd(a);
}

static struct archive* CreateDiskWriter() {
  struct archive* disk = archive_write_disk_new();
  if (disk) {
    // No PERM / ACL / FFLAGS and no owner lookup: nothing of the archive's ownership, ACLs or file
    // flags is replayed, and the modes stay within the process umask. SECURE_NOABSOLUTEPATHS is not
    // set: every destination is handed over as an absolute path under the canonical target (the
    // entry checks refuse an absolute archive path before that), which the flag would refuse.
    archive_write_disk_set_options(disk,
        ARCHIVE_EXTRACT_TIME |
        ARCHIVE_EXTRACT_SECURE_NODOTDOT |
        ARCHIVE_EXTRACT_SECURE_SYMLINKS);
  }
  return disk;
}

#endif  // HAVE_LIBARCHIVE
}  // namespace

// ── Public API — probe ──────────────────────────────────────────

namespace {

constexpr const char* kErrIntegrityTruncated = "DOWNLOAD_INTEGRITY_TRUNCATED";
#ifndef HAVE_LIBARCHIVE
#if defined(__APPLE__)
constexpr const char* kLibarchiveDisabled =
    "libarchive not available: the pod was installed with SHERPA_ONNX_DISABLE_LIBARCHIVE set. Run "
    "pod install without it to extract archives. See docs/disable-libarchive.md.";
#else
constexpr const char* kLibarchiveDisabled =
    "libarchive not available: the build sets sherpaOnnxDisableLibarchive=true. Set it to false in "
    "gradle.properties to extract archives. See docs/disable-libarchive.md.";
#endif
#endif  // !HAVE_LIBARCHIVE
constexpr const char* kErrUnsupportedFormat = "DOWNLOAD_EXTRACT_UNSUPPORTED_FORMAT";

#ifdef HAVE_LIBARCHIVE
static std::string FormatHintFromPath(const std::string& raw_path) {
  std::string path(raw_path);
  for (char& c : path) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  auto ends_with = [&](const char* suffix) {
    const size_t n = std::strlen(suffix);
    return path.size() >= n &&
           path.compare(path.size() - n, n, suffix) == 0;
  };
  if (ends_with(".tar.zst") || ends_with(".zst")) return "tar.zst";
  if (ends_with(".tar.bz2") || ends_with(".bz2")) return "tar.bz2";
  if (ends_with(".tar.xz") || ends_with(".xz")) return "tar.xz";
  if (ends_with(".tar.gz") || ends_with(".tgz") || ends_with(".gz")) return "tar.gz";
  return "";
}

static std::string MapLibarchiveProbeError(const char* err) {
  if (!err) return kErrIntegrityTruncated;
  std::string lower(err);
  for (char& c : lower) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  if (lower.find("unrecognized") != std::string::npos ||
      lower.find("unsupported") != std::string::npos ||
      lower.find("invalid") != std::string::npos) {
    return kErrUnsupportedFormat;
  }
  return kErrIntegrityTruncated;
}
#endif  // HAVE_LIBARCHIVE

}  // namespace

ArchiveProbeResult ArchiveHelper::Probe(
    const std::string& source_path,
    long long expected_bytes) {
  ArchiveProbeResult result;

#ifndef HAVE_LIBARCHIVE
  (void)source_path;
  (void)expected_bytes;
  result.error_code = kErrUnsupportedFormat;
  result.error = kLibarchiveDisabled;
  return result;
#else
  if (!std::filesystem::exists(source_path)) {
    result.error_code = kErrIntegrityTruncated;
    result.error = "Archive not found at " + source_path;
    result.format = FormatHintFromPath(source_path);
    return result;
  }

  try {
    result.file_size =
        static_cast<long long>(std::filesystem::file_size(source_path));
  } catch (const std::exception& e) {
    result.error_code = kErrIntegrityTruncated;
    result.error = std::string("Failed to get file size: ") + e.what();
    result.format = FormatHintFromPath(source_path);
    return result;
  }

  if (expected_bytes > 0 && result.file_size < expected_bytes) {
    result.error_code = kErrIntegrityTruncated;
    result.error = "Archive is truncated (" + std::to_string(result.file_size) +
                   "/" + std::to_string(expected_bytes) + " bytes)";
    result.format = FormatHintFromPath(source_path);
    return result;
  }

  struct archive* archive = archive_read_new();
  if (!archive) {
    result.error_code = kErrIntegrityTruncated;
    result.error = "Failed to create archive reader";
    result.format = FormatHintFromPath(source_path);
    return result;
  }

  ConfigureArchiveFormats(archive);

  int open_rc = archive_read_open_filename(archive, source_path.c_str(), 64 * 1024);
  if (open_rc != ARCHIVE_OK) {
    const char* err = archive_error_string(archive);
    result.error_code = MapLibarchiveProbeError(err);
    result.error = err ? std::string("Failed to open archive: ") + err
                       : "Failed to open archive";
    result.format = FormatHintFromPath(source_path);
    archive_read_free(archive);
    return result;
  }

  struct archive_entry* entry = nullptr;
  int header_rc = archive_read_next_header(archive, &entry);
  if (header_rc == ARCHIVE_WARN) {
    // Same as the extraction: a warning on a header is logged and the archive stays usable.
    const char* warn = archive_error_string(archive);
    ArchiveLogWarn("probe %s: %s", source_path.c_str(), warn ? warn : "warning");
  } else if (header_rc != ARCHIVE_OK && header_rc != ARCHIVE_EOF) {
    const char* err = archive_error_string(archive);
    result.error_code = MapLibarchiveProbeError(err);
    result.error = err ? std::string("Archive truncated or corrupt: ") + err
                       : "Archive truncated or corrupt";
    result.format = FormatHintFromPath(source_path);
    archive_read_free(archive);
    return result;
  }

  // Prefer path hint; empty archives (EOF with no entries) still count as openable.
  result.format = FormatHintFromPath(source_path);
  if (result.format.empty()) {
    const char* filter = archive_filter_name(archive, 0);
    if (filter) {
      std::string f(filter);
      if (f.find("zstd") != std::string::npos) result.format = "tar.zst";
      else if (f.find("bzip2") != std::string::npos) result.format = "tar.bz2";
      else if (f.find("xz") != std::string::npos) result.format = "tar.xz";
      else if (f.find("gzip") != std::string::npos) result.format = "tar.gz";
    }
  }

  archive_read_free(archive);
  result.ok = true;
  return result;
#endif  // HAVE_LIBARCHIVE
}

// ── Public API — file-based extraction ──────────────────────────

namespace {

/**
 * One extraction at a time per target directory (both platforms): two extractions into the same
 * canonical target would race on the directory, the link pass and the resume state. The second one
 * waits here until the first has finished (it still honours a cancel that arrived meanwhile).
 */
class TargetLock {
 public:
  explicit TargetLock(const std::string& target_path) {
    std::error_code ec;
    std::filesystem::path p = std::filesystem::weakly_canonical(target_path, ec);
    if (ec) p = std::filesystem::path(target_path).lexically_normal();
    key_ = p.string();
    while (key_.size() > 1 && key_.back() == '/') key_.pop_back();
    {
      std::lock_guard<std::mutex> guard(MapMutex());
      auto& slot = Locks()[key_];
      if (!slot) slot = std::make_shared<Slot>();
      slot_ = slot;
      ++slot_->users;
    }
    slot_->mutex.lock();
  }
  ~TargetLock() {
    slot_->mutex.unlock();
    std::lock_guard<std::mutex> guard(MapMutex());
    if (--slot_->users == 0) Locks().erase(key_);
  }
  TargetLock(const TargetLock&) = delete;
  TargetLock& operator=(const TargetLock&) = delete;

 private:
  struct Slot {
    std::mutex mutex;
    int users = 0;  // holders and waiters, guarded by MapMutex()
  };
  static std::mutex& MapMutex() {
    static std::mutex m;
    return m;
  }
  static std::map<std::string, std::shared_ptr<Slot>>& Locks() {
    static std::map<std::string, std::shared_ptr<Slot>> locks;
    return locks;
  }
  std::string key_;
  std::shared_ptr<Slot> slot_;
};

/** A paused result for a cancel that arrived before the extraction started: nothing was touched. */
ExtractionResult CancelledBeforeStart(int skip_entries) {
  ExtractionResult result;
  result.paused = true;
  result.last_entry_index = std::max(skip_entries, 0) - 1;
  return result;
}

ExtractionResult ExtractFile(
    const std::string& source_path,
    const std::string& target_path,
    bool force,
    int skip_entries,
    ArchiveHelper::ProgressCallback on_progress,
    const std::string& operation_id,
    bool skip_integrity_probe) {
  ExtractionResult result;

#ifndef HAVE_LIBARCHIVE
  (void)source_path; (void)target_path; (void)force;
  (void)skip_entries; (void)on_progress; (void)operation_id;
  (void)skip_integrity_probe;
  result.error = kLibarchiveDisabled;
  return result;
#else
  if (!skip_integrity_probe) {
    ArchiveProbeResult probe = ArchiveHelper::Probe(source_path, /*expected_bytes=*/-1);
    if (!probe.ok) {
      result.error = probe.error.empty() ? "Archive integrity check failed"
                                         : probe.error;
      return result;
    }
  }

  // ── Validate source ──
  if (!std::filesystem::exists(source_path)) {
    result.error = "Source file does not exist";
    return result;
  }

  // ── Prepare target directory ──
  std::string canonical_target;
  if (!PrepareTarget(target_path, force, &canonical_target, &result.error)) return result;

  // ── Get archive file size ──
  long long total_bytes = 0;
  try {
    total_bytes = std::filesystem::file_size(source_path);
  } catch (const std::exception& e) {
    result.error = std::string("Failed to get file size: ") + e.what();
    return result;
  }

  // ── Open archive ──
  struct archive* archive = archive_read_new();
  if (!archive) {
    result.error = "Failed to create archive reader";
    return result;
  }

  ConfigureArchiveFormats(archive);

  FileReadContext read_ctx;
  read_ctx.file = fopen(source_path.c_str(), "rb");
  if (!read_ctx.file) {
    result.error = std::string("Failed to open archive file: ") + std::strerror(errno);
    archive_read_free(archive);
    return result;
  }
  sha256_init(&read_ctx.sha_ctx);

  if (archive_read_open(archive, &read_ctx, nullptr, FileReadCallback, FileCloseCallback) != ARCHIVE_OK) {
    const char* err = archive_error_string(archive);
    result.error = err ? std::string("Failed to open archive: ") + err : "Failed to open archive";
    DrainRemainingAndClose(&read_ctx);
    archive_read_free(archive);
    return result;
  }

  struct archive* disk = CreateDiskWriter();
  if (!disk) {
    result.error = "Failed to create disk writer";
    DrainRemainingAndClose(&read_ctx);
    archive_read_free(archive);
    return result;
  }

  // ── Extract ──
  auto get_bytes_read = [&archive]() -> long long {
    return archive_filter_bytes(archive, -1);
  };

  result = ExtractEntries(
      archive, disk, canonical_target, total_bytes,
      skip_entries, on_progress, operation_id, get_bytes_read);

  archive_read_free(archive);
  archive_write_free(disk);
  ApplyLinkPass(&result, canonical_target);

  // ── Finalize SHA-256 ──
  if (result.success) {
    DrainRemainingAndClose(&read_ctx);
    unsigned char digest[32];
    sha256_final(&read_ctx.sha_ctx, digest);
    result.sha256 = ToHex(digest, sizeof(digest));
  } else {
    // Still close the file
    if (read_ctx.file) {
      fclose(read_ctx.file);
      read_ctx.file = nullptr;
    }
  }

  return result;
#endif  // HAVE_LIBARCHIVE
}

}  // namespace

ExtractionResult ArchiveHelper::Extract(
    const std::string& source_path,
    const std::string& target_path,
    bool force,
    int skip_entries,
    ProgressCallback on_progress,
    const std::string& operation_id,
    bool skip_integrity_probe) {
  StartOperation(operation_id);
  ExtractionResult result;
  {
    TargetLock target_lock(target_path);  // a second extraction into this target waits here
    result = IsOperationCancelled(operation_id)
                 ? CancelledBeforeStart(skip_entries)
                 : ExtractFile(source_path, target_path, force, skip_entries,
                               std::move(on_progress), operation_id, skip_integrity_probe);
  }
  FinishOperation(operation_id);
  return result;
}

// ── Public API — stream-based extraction ────────────────────────

namespace {

ExtractionResult ExtractStream(
    ArchiveHelper::StreamReadCallback read_cb,
    void* read_user_data,
    const std::string& target_path,
    bool force,
    int skip_entries,
    ArchiveHelper::ProgressCallback on_progress,
    const std::string& operation_id) {
  ExtractionResult result;

#ifndef HAVE_LIBARCHIVE
  (void)read_cb; (void)read_user_data; (void)target_path; (void)force;
  (void)skip_entries; (void)on_progress; (void)operation_id;
  result.error = kLibarchiveDisabled;
  return result;
#else
  if (!read_cb) {
    result.error = "Stream read callback is null";
    return result;
  }

  // ── Prepare target directory ──
  std::string canonical_target;
  if (!PrepareTarget(target_path, force, &canonical_target, &result.error)) return result;

  // ── Open archive from stream ──
  struct archive* archive = archive_read_new();
  if (!archive) {
    result.error = "Failed to create archive reader";
    return result;
  }

  ConfigureArchiveFormats(archive);

  StreamReadContext stream_ctx;
  stream_ctx.read_cb = read_cb;
  stream_ctx.user_data = read_user_data;
  sha256_init(&stream_ctx.sha_ctx);

  if (archive_read_open(archive, &stream_ctx, nullptr, LibarchiveStreamRead, LibarchiveStreamClose) !=
      ARCHIVE_OK) {
    const char* err = archive_error_string(archive);
    result.error = err ? std::string("Failed to open archive: ") + err : "Failed to open archive";
    archive_read_free(archive);
    return result;
  }

  struct archive* disk = CreateDiskWriter();
  if (!disk) {
    result.error = "Failed to create disk writer";
    archive_read_free(archive);
    return result;
  }

  // ── Extract ──
  auto get_bytes_read = [&stream_ctx]() -> long long {
    return stream_ctx.bytes_read;
  };

  result = ExtractEntries(
      archive, disk, canonical_target, 0 /* total unknown */,
      skip_entries, on_progress, operation_id, get_bytes_read);

  archive_read_free(archive);
  archive_write_free(disk);
  ApplyLinkPass(&result, canonical_target);

  // ── Finalize SHA-256 ──
  if (result.success) {
    unsigned char digest[32];
    sha256_final(&stream_ctx.sha_ctx, digest);
    result.sha256 = ToHex(digest, sizeof(digest));
  }

  return result;
#endif  // HAVE_LIBARCHIVE
}

}  // namespace

ExtractionResult ArchiveHelper::ExtractFromStream(
    StreamReadCallback read_cb,
    void* read_user_data,
    const std::string& target_path,
    bool force,
    int skip_entries,
    ProgressCallback on_progress,
    const std::string& operation_id) {
  StartOperation(operation_id);
  ExtractionResult result;
  {
    TargetLock target_lock(target_path);  // a second extraction into this target waits here
    result = IsOperationCancelled(operation_id)
                 ? CancelledBeforeStart(skip_entries)
                 : ExtractStream(read_cb, read_user_data, target_path, force, skip_entries,
                                 std::move(on_progress), operation_id);
  }
  FinishOperation(operation_id);
  return result;
}

// ── Public API — SHA-256 ────────────────────────────────────────

bool ArchiveHelper::ComputeFileSha256(
    const std::string& file_path,
    std::string* out_error,
    std::string* out_sha256) {
  if (!std::filesystem::exists(file_path)) {
    if (out_error) *out_error = "File does not exist";
    return false;
  }

  FILE* file = fopen(file_path.c_str(), "rb");
  if (!file) {
    if (out_error) *out_error = std::string("Failed to open file: ") + std::strerror(errno);
    return false;
  }

  Sha256Context ctx;
  sha256_init(&ctx);
  std::array<unsigned char, 64 * 1024> buffer{};

  size_t bytes = 0;
  while ((bytes = fread(buffer.data(), 1, buffer.size(), file)) > 0) {
    sha256_update(&ctx, buffer.data(), bytes);
  }

  if (ferror(file)) {
    if (out_error) *out_error = "Read error while hashing file";
    fclose(file);
    return false;
  }

  fclose(file);

  unsigned char digest[32];
  sha256_final(&ctx, digest);
  if (out_sha256) {
    *out_sha256 = ToHex(digest, sizeof(digest));
  }

  return true;
}
