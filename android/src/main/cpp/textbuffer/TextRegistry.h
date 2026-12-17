#pragma once

/**
 * Shared pipeline TextBuffer registry (offline + live).
 * Stable `txt_*` API kept for iOS workers / Android JNI.
 */

#include "TxtLiveEntry.h"
#include "TxtOfflineEntry.h"

#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

extern std::unordered_map<std::string, std::shared_ptr<TxtOfflineEntry>> g_txt_offline;
extern std::unordered_map<std::string, std::shared_ptr<TxtLiveEntry>> g_txt_live;
extern std::mutex g_txt_mutex;

void txt_configure_cache_dir(const std::string &cacheDir);
std::string txt_temp_dir();
std::string txt_generate_id(const char *prefix);

std::shared_ptr<TxtLiveEntry> txt_get_live_entry(const std::string &bufferId);
std::shared_ptr<TxtOfflineEntry> txt_get_offline_entry(const std::string &bufferId);

struct TxtOfflineTextView {
  std::shared_ptr<TxtOfflineEntry> entry; // keeps storage alive
  const char *data = nullptr;
  size_t bytes = 0;
  const char *lang = nullptr; // points into entry->lang; may be ""
  bool populated = false;
};

/**
 * Acquire a view into offline UTF-8 text. Missing buffer → false.
 * Empty / not populated → true with bytes==0 (data may be null) when allowEmpty;
 * when allowEmpty is false, empty/not populated → false with error.
 * Pointers valid only while `out->entry` is held.
 */
bool txt_acquire_offline_text_view(const std::string &bufferId, bool allowEmpty,
                                   TxtOfflineTextView *out, std::string *errorCode,
                                   std::string *errorMessage);

/** Create a live text buffer seeded from offline SoT (no Kotlin/ObjC full string hop). */
bool txt_create_live_from_offline(const std::string &offlineBufferId, int windowMaxChars,
                                  int maxSegments, bool emitPartialEvents,
                                  int64_t partialEventMinIntervalMs, const std::string &spoolMode,
                                  const std::string &spoolPathOrEmpty, bool spoolTemporary,
                                  std::string *liveBufferIdOut, std::string *errorCode,
                                  std::string *errorMessage);

bool txt_live_is_recording(const std::shared_ptr<TxtLiveEntry> &entry);
/**
 * The live text input of a running worker: 1 when finished, 0 while it records, -1 when its id
 * was released (a release clears the cursors, so nothing more can be read; finished or not).
 * The entry overload is for a caller that holds the entry: it must still be the one under `id`.
 */
int txt_live_input_state(const std::string &bufferId);
int txt_live_entry_input_state(const std::shared_ptr<TxtLiveEntry> &entry,
                               const std::string &bufferId);
bool txt_live_write_partial(const std::shared_ptr<TxtLiveEntry> &entry, const std::string &text,
                            std::string *error = nullptr);
bool txt_live_append_text(const std::shared_ptr<TxtLiveEntry> &entry, const std::string &text,
                          std::string *error = nullptr);
bool txt_live_commit_segment(const std::shared_ptr<TxtLiveEntry> &entry, const std::string &text,
                             const std::vector<std::string> &tokens,
                             const std::vector<int64_t> &timestamps, const std::string &source,
                             const std::string &metaJson = {}, std::string *error = nullptr,
                             int64_t startTimeUs = -1);
/**
 * The live text buffer API by id, for both bridges. A failure is reported in `error` as coded
 * text, "TEXT_<X>: message" (TEXT_BUFFER_NOT_FOUND, TEXT_ALREADY_FINALIZED, TEXT_SPOOL_*, ...);
 * the bridges hand it on through `so_coded_error_of(error, {"TEXT_"}, "TEXT_INTERNAL_ERROR", ...)`.
 * The same holds for every `txt_*` create, finalize and live-to-offline call below.
 */
bool txt_write_partial(const std::string &liveBufferId, const std::string &text, std::string *error);
bool txt_append_text(const std::string &liveBufferId, const std::string &text, std::string *error);
/** Commits a segment; returns its index, or -1 with `error` set. */
int txt_commit_segment(const std::string &liveBufferId, const std::string &text,
                       const std::vector<std::string> &tokens,
                       const std::vector<int64_t> &timestamps, const std::string &source,
                       const std::string &metaJson, int64_t startTimeUs, std::string *error);
bool txt_live_snapshot_text(const std::shared_ptr<TxtLiveEntry> &entry, std::string *textOut,
                            std::string *error = nullptr);
/** UTF-16 length of the current live partial window (no string materialize). */
int txt_live_partial_utf16_length(const std::shared_ptr<TxtLiveEntry> &entry);

bool txt_read_offline_text(const std::string &bufferId, std::string *text,
                           std::string *error = nullptr);
bool txt_read_offline_text_with_lang(const std::string &bufferId, std::string *text,
                                     std::string *lang, std::string *error = nullptr);
bool txt_copy_offline_text_utf16_slice(const std::string &bufferId, int utf16Start, int maxUtf16,
                                       std::string *out, std::string *error = nullptr);
bool txt_copy_live_snapshot_utf16_slice(const std::string &liveBufferId, int utf16Start,
                                        int maxUtf16, std::string *out,
                                        std::string *error = nullptr);
/** UTF-16 units for mid-slice (JNI NewString without UTF-8 re-encode).
 * Perf keep: docs/internal/textbuffer/performance/textbuffer-perf-plan.md (D-A2). */
bool txt_copy_offline_text_utf16_units(const std::string &bufferId, int utf16Start, int maxUtf16,
                                       std::vector<uint16_t> *out, std::string *error = nullptr);
bool txt_copy_live_snapshot_utf16_units(const std::string &liveBufferId, int utf16Start,
                                        int maxUtf16, std::vector<uint16_t> *out,
                                        std::string *error = nullptr);

bool txt_populate_offline_if_empty(const std::string &bufferId, const std::string &text,
                                   const std::vector<std::string> &tokens,
                                   const std::vector<int64_t> &timestamps,
                                   const std::vector<int64_t> &durations, const std::string &lang,
                                   const std::string &emotion, const std::string &event,
                                   std::string *error = nullptr);

bool txt_populate_offline_if_empty(const std::string &bufferId, const std::string &text,
                                   const std::vector<std::string> &tokens,
                                   const std::vector<int64_t> &timestamps,
                                   const std::vector<int64_t> &durations, const std::string &lang,
                                   const std::string &emotion, const std::string &event,
                                   const std::vector<TxtSpatialSpan> &spatialSpans,
                                   std::string *error = nullptr);

/** Attaches a reading structure to a populated offline buffer (once). */
bool txt_set_offline_structure(const std::string &bufferId,
                               std::shared_ptr<const TxtStructure> structure,
                               std::string *error = nullptr);

/** Reading structure of an offline buffer, or nullptr. */
std::shared_ptr<const TxtStructure> txt_get_offline_structure(const std::string &bufferId);

/** Attaches the OCR layout to a populated offline buffer (once). */
bool txt_set_offline_ocr_layout(const std::string &bufferId,
                                std::shared_ptr<const TxtOcrLayout> layout,
                                std::string *error = nullptr);

/** OCR layout of an offline buffer, or nullptr. */
std::shared_ptr<const TxtOcrLayout> txt_get_offline_ocr_layout(const std::string &bufferId);

bool txt_create_empty_offline(std::string *bufferIdOut, std::string *error = nullptr);
bool txt_create_offline_from_text(const std::string &text, const std::string &lang,
                                  const std::string &emotion, const std::string &event,
                                  std::string *bufferIdOut, std::string *error = nullptr);
bool txt_create_live(int windowMaxChars, int maxSegments, bool emitPartialEvents,
                     int64_t partialEventMinIntervalMs, const std::string &spoolMode,
                     const std::string &spoolPathOrEmpty, bool spoolTemporary,
                     int64_t spoolThresholdBytes, std::string *bufferIdOut,
                     std::string *error = nullptr);
bool txt_finalize_live(const std::string &liveBufferId, std::string *error = nullptr);
bool txt_release_buffer(const std::string &bufferId);
bool txt_create_offline_from_live(const std::string &liveBufferId, const std::string &mode,
                                  std::string *bufferIdOut, std::string *error = nullptr);

void txt_release_all_entries();

/**
 * Optional: the bridge (iOS and Android) installs the callback that delivers
 * pipelineLiveTextPartial. The buffer's partialEventMinIntervalMs is applied before the call
 * (txt_dispatch_pipeline_live_text_partial), so the callback only delivers.
 */
using TxtPartialEmitFn = void (*)(const std::string &bufferId, const char *source,
                                  int utf16Length, int64_t revision);
void txt_set_partial_emit_fn(TxtPartialEmitFn fn);

using TxtSegmentEmitFn = void (*)(TxtLiveEntry &entry, const TextSegment &segment, int utf16Length,
                                  int totalSegments);
void txt_set_segment_emit_fn(TxtSegmentEmitFn fn);
/** Claim a revision on a serial delivery queue. Reject stale events and released buffers. */
bool txt_claim_partial_delivery(const std::string &bufferId, int64_t revision);
/** Drops the interval state of a buffer (on release); the next partial emits at once. */
void txt_forget_partial_throttle(const std::string &bufferId);
