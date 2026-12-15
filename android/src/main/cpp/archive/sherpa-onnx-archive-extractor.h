#pragma once

#include <cstddef>
#include <string>
#include <functional>
#include <map>
#include <mutex>

/**
 * Archive extraction helper using libarchive: the one extractor of both platforms (the Android JNI
 * binding and the iOS Objective-C wrapper are thin converters around it).
 *
 * Supports .tar.bz2, .tar.zst, .tar.gz, .tar.xz — libarchive auto-detects.
 * Resumable via skip_entries: on resume, headers are read and skipped until
 * the saved entry index, then extraction continues from there.
 *
 * Hardened against hostile archives. Every entry name (and hard link name) is normalized first
 * ("." and empty parts dropped) and the checks and the write both use that one name. An entry may
 * only be a regular file, a directory, a symlink or a hard link; an absolute or ".." path is refused,
 * as is any non-directory entry whose name is the target itself ("." / "./"); a symlink's text and a
 * hard link's target must stay inside the target; nothing is written through a symlink
 * (ARCHIVE_EXTRACT_SECURE_SYMLINKS) and no owner, ACL or file flags are restored (directories get at
 * least u+rwx, files at least u+rw, all within the umask).
 *
 * Guarantee: after every extraction (success, pause or failure) and at the start of one into an
 * existing directory (resume), the tree under the target is walked without following links and every
 * symbolic link is resolved through its whole chain (hop limit 32); a link that leads outside the
 * canonical target, a loop or a chain over the limit is removed and the extraction fails. So no link
 * under a target this extractor wrote points outside it — in-tree links such as "../x" stay. A
 * refusal reads "Blocked ...: <path>"; one by libarchive itself reads "Failed to write entry:
 * <libarchive message>".
 *
 * A symlink the archive creates inside the target is kept; a later extraction that would write
 * through ANY symlink already on disk (even an in-tree one) is refused with that libarchive error.
 * Real model archives contain no symlinks. Storage that cannot hold symlinks (Android external or
 * shared storage) fails for an archive that contains one: extract into app-internal storage.
 * Deleting such a tree must not follow links either: see sherpa-onnx-archive-remove-tree.h.
 */

struct ExtractionResult {
  bool success = false;
  bool paused = false;             // true if stopped by cancel (not error)
  int last_entry_index = -1;       // index of last fully extracted entry
  std::string last_entry_path;     // path of last fully extracted entry
  long long bytes_extracted = 0;
  std::string sha256;              // archive SHA-256 hex (only valid on success)
  std::string error;               // error message (on failure)
};

/**
 * Pre-extract integrity check (stat + libarchive open + first header).
 * Does not extract.
 */
struct ArchiveProbeResult {
  bool ok = false;
  long long file_size = 0;
  std::string format;       // e.g. tar.zst / tar.bz2 when known
  std::string error_code;   // DOWNLOAD_INTEGRITY_TRUNCATED / DOWNLOAD_EXTRACT_UNSUPPORTED_FORMAT
  std::string error;
};

class ArchiveHelper {
 public:
  /** Callback to read bytes from a stream (e.g. Java InputStream via JNI). */
  using StreamReadCallback = std::ptrdiff_t (*)(void* buf, size_t len, void* user_data);

  /**
   * Probe a filesystem archive before extract.
   * @param expected_bytes  When > 0 and file is smaller → truncated. Pass -1 to skip.
   */
  static ArchiveProbeResult Probe(
      const std::string& source_path,
      long long expected_bytes = -1);

  /**
   * Progress callback.
   * @param bytes_extracted  Compressed bytes read so far (aligns with archive file size)
   * @param total_bytes      Total archive file size (0 if unknown)
   * @param percent          Progress 0–100
   * @param entry_index      Index of the entry currently being extracted
   */
  using ProgressCallback = std::function<void(long long bytes_extracted, long long total_bytes,
                                               double percent, int entry_index)>;

  /**
   * Extract a tar archive (bz2/zst/gz/xz — auto-detected) to target directory.
   *
   * @param source_path   Path to the archive file
   * @param target_path   Destination directory path
   * @param force         Whether to overwrite existing target directory
   * @param skip_entries  Number of entries to skip (0 = fresh, N = resume after entry N-1)
   * @param on_progress   Progress callback (nullable)
   * @param operation_id  Unique ID for per-operation cancellation
   * @param skip_integrity_probe  When true, skip Probe() before extract
   *
   * Internal contract of the operation id: the public API (TypeScript `extractArchive`, through the
   * platform wrappers) always registers the id with BeginOperation first, and this call takes that
   * registration over and ends it. A direct call without BeginOperation (a host test, native code)
   * registers the id itself and ends that registration only. Two extractions running under the
   * same id at once is not a supported use: they share one cancel flag, and the first to finish
   * ends the registration. Both Extract and ExtractFromStream end the registration on every way
   * out, an exception included.
   */
  static ExtractionResult Extract(
      const std::string& source_path,
      const std::string& target_path,
      bool force,
      int skip_entries,
      ProgressCallback on_progress,
      const std::string& operation_id,
      bool skip_integrity_probe = false);

  /**
   * Extract a tar archive from a stream (e.g. Android AssetManager).
   * Same semantics as Extract() but reads from a callback instead of a file.
   */
  static ExtractionResult ExtractFromStream(
      StreamReadCallback read_cb,
      void* read_user_data,
      const std::string& target_path,
      bool force,
      int skip_entries,
      ProgressCallback on_progress,
      const std::string& operation_id);

  /**
   * Registers an operation id before its extraction starts — called by the platform wrapper on the
   * calling thread, before the work is queued — so a cancel that arrives while the extraction waits
   * for its worker is honoured (the extraction then returns paused before its first entry). Resets an
   * earlier cancel of an id no extraction is using. Extract / ExtractFromStream take one such
   * registration over; when there is none (a direct call) they register the id themselves. Every
   * BeginOperation must be followed by an extraction with that id or by EndOperation.
   */
  static void BeginOperation(const std::string& operation_id);

  /** Drops one registration of BeginOperation whose extraction never ran (e.g. the source failed to open). */
  static void EndOperation(const std::string& operation_id);

  /**
   * Cancel an extraction by operation ID: a running one returns paused at the next entry or data
   * block, a registered one that has not started returns paused before its first entry. An id that
   * is neither (finished or never started) has no effect on a run: the next registration drops the
   * remembered cancel, so a late cancel cannot stop the next run with the same id. The registry is
   * the one native cancel registry (common/SoCancel.h).
   */
  static void CancelOperation(const std::string& operation_id);

  /**
   * Check if an operation has been cancelled.
   */
  static bool IsOperationCancelled(const std::string& operation_id);

  /**
   * Compute SHA-256 of a file.
   */
  static bool ComputeFileSha256(
      const std::string& file_path,
      std::string* out_error,
      std::string* out_sha256);

 private:
  /**
   * Extraction start: the registration of BeginOperation is the extraction's own; a direct call
   * without one registers the id itself. True when the call registered.
   */
  static bool StartOperation(const std::string& operation_id);
  /** Extraction end: ends the extraction's one registration (the one StartOperation relied on). */
  static void FinishOperation(const std::string& operation_id);
};
