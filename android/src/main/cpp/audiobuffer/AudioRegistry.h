#pragma once

/**
 * Shared pipeline AudioBuffer registry (offline + live).
 * Stable C API names (`pa_*`) kept for iOS workers / JSI callers.
 */

#include "PaLiveEntry.h"
#include "PaOfflineEntry.h"
#include "../common/SoError.h"

#include <atomic>
#include <exception>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

extern std::unordered_map<std::string, std::shared_ptr<PaOfflineEntry>> g_pa_offline;
extern std::unordered_map<std::string, std::shared_ptr<PaLiveEntry>> g_pa_live;
extern std::unordered_set<std::string> g_pa_invalidated_live_ids;
/**
 * Registry map lock only — resolve shared_ptr then release; hot append/drain use entry locks.
 * Perf keep: docs/internal/audiobuffer/performance/audiobuffer-perf-plan.md (C #11).
 */
extern std::mutex g_pa_mutex;

/** Configure temp/cache directory for mmap .f32 and live spool paths. */
void pa_configure_cache_dir(const std::string &cacheDir);

/**
 * RAM-class mmap thresholds for offline .f32 (heap vs file origin).
 * Perf keep: docs/internal/audiobuffer/performance/audiobuffer-perf-plan.md (B — mmap threshold).
 */
void pa_configure_threshold(uint64_t totalRamBytes);

std::string pa_generate_id(const char *prefix);
std::string pa_temp_dir();

std::shared_ptr<PaLiveEntry> pa_get_live_entry(const std::string &bufferId);
bool pa_is_live_invalidated(const std::string &bufferId);

/**
 * Lookup and moved test in one g_pa_mutex section: None with `*out` set, Moved for an id that was
 * moved into an offline buffer (also after that offline buffer was released), else NotFound.
 * Telling a wrong-kind id from an unknown one is buf_check_live_audio's job (common/BufAccess.h).
 */
BufFail pa_classify_live(const std::string &bufferId, std::shared_ptr<PaLiveEntry> *out);

/**
 * Fills the coded error of a live id that pa_classify_live did not resolve:
 * `AUDIO_BUFFER_INVALIDATED` with the shared moved message, else `AUDIO_BUFFER_NOT_FOUND`.
 */
void pa_set_live_lookup_error(BufFail fail, const std::string &bufferId, std::string *errorCode,
                              std::string *errorMessage);

/**
 * A refused append (the entry threw): the id is classified again, so a buffer released or moved
 * after the lookup answers `AUDIO_BUFFER_NOT_FOUND` / `AUDIO_BUFFER_INVALIDATED`; only an id still
 * registered (finalized) answers `AUDIO_BUFFER_NOT_RECORDING` with the entry's message.
 */
void pa_set_refused_append_error(const std::string &bufferId, const std::exception &e,
                                 std::string *errorCode, std::string *errorMessage);

std::shared_ptr<PaOfflineEntry> pa_get_offline_entry(const std::string &bufferId);

struct PaOfflineSampleView {
  std::shared_ptr<PaOfflineEntry> entry; // keeps storage alive
  const float *data = nullptr;
  size_t count = 0;
  int sampleRate = 0;
};

/** Acquire a contiguous view into offline PCM. startSample/endSampleExclusive:
 *  use startSample<0 and endSampleExclusive<0 for the full buffer.
 *  Empty buffer → true with count==0 (data may be null). Missing buffer → false.
 *  Pointer valid only while `out->entry` is held. Releasing the buffer id drops
 *  the registry entry; storage stays alive until the last view is destroyed. */
bool pa_acquire_offline_sample_view(const std::string &bufferId, int startSample,
                                    int endSampleExclusive, PaOfflineSampleView *out,
                                    std::string *errorCode, std::string *errorMessage);

bool pa_read_offline_samples(const std::string &bufferId, std::vector<float> *samples,
                             int *sampleRate);

bool pa_create_offline_from_samples(const float *samples, size_t count, int sampleRate,
                                    int channelCount, std::string *json, std::string *errorCode,
                                    std::string *errorMessage);

bool pa_get_offline_samples_slice(const std::string &bufferId, int startFrame, int frameCount,
                                  std::vector<float> *out, std::string *errorCode,
                                  std::string *errorMessage);

/**
 * Copy up to maxSamples from offline into caller-owned dest (mmap or RAM).
 * Perf keep: docs/internal/audiobuffer/performance/audiobuffer-perf-plan.md (B — drain-into-dest).
 */
bool pa_copy_offline_samples(const std::string &bufferId, int startSample, float *dest,
                             int maxSamples, int *outCopied, std::string *errorCode,
                             std::string *errorMessage);

/**
 * Copy whole frames from offline into caller-owned dest: frames start at
 * `startFrame`, a frame is `channelCount` interleaved floats, at most
 * `destFloats / channelCount` frames fit. `outFrames` is the frames copied
 * (fewer near the end of the buffer; 0 past it).
 */
bool pa_copy_offline_frames(const std::string &bufferId, int64_t startFrame, float *dest,
                            int64_t destFloats, int64_t *outFrames, std::string *errorCode,
                            std::string *errorMessage);

/** Channel count of an offline buffer (frames are this many interleaved floats). */
bool pa_get_offline_channel_count(const std::string &bufferId, int *channelCount,
                                  std::string *errorCode, std::string *errorMessage);

bool pa_get_live_samples_slice(const std::string &bufferId, int startFrame, int frameCount,
                               std::vector<float> *out, std::string *errorCode,
                               std::string *errorMessage);

/**
 * Copy live ring slice into caller-owned dest (non-advancing peek).
 * Perf keep: docs/internal/audiobuffer/performance/audiobuffer-perf-plan.md (B — drain-into-dest).
 */
bool pa_copy_live_samples_slice(const std::string &bufferId, int startFrame, int frameCount,
                                float *dest, int maxSamples, int *outCopied,
                                std::string *errorCode, std::string *errorMessage);

bool pa_append_samples_to_live(const std::string &bufferId, const float *samples, size_t count,
                               int sampleRate, std::string *errorCode, std::string *errorMessage,
                               size_t *written = nullptr);

/**
 * Append from a producer that waits for room behind the slowest cursor (backpressure 'block',
 * see PaLiveEntry::tryAppendSamples), e.g. a file ingest. Fails like pa_append_samples_to_live
 * when the buffer is (or while waiting becomes) finalized, released or moved. When `abort` is
 * set while waiting, nothing is appended, `*cancelled` is true and the call returns false.
 * It can block: never call it holding a lock or a pinned JNI array. `written` (optional) gets
 * the samples this call put into the buffer, also when it ends early.
 */
bool pa_append_samples_to_live_waiting(const std::string &bufferId, const float *samples,
                                       size_t count, int sampleRate, PaLiveAppendOrigin origin,
                                       const std::atomic<bool> *abort, bool *cancelled,
                                       std::string *errorCode, std::string *errorMessage,
                                       size_t *written = nullptr);

/**
 * Convert Int16 PCM (÷32768) then append to live ring — same semantics as float append.
 * Perf keep: docs/internal/audiobuffer/performance/audiobuffer-perf-plan.md (C #4).
 */
bool pa_append_int16_samples_to_live(const std::string &bufferId, const int16_t *samples,
                                     size_t count, int sampleRate, std::string *errorCode,
                                     std::string *errorMessage);

#if defined(__APPLE__)
/**
 * Accelerate vDSP int16→f32 then append (iOS/macOS only; portable path is pa_append_int16_samples_to_live).
 * Perf keep: docs/internal/audiobuffer/performance/audiobuffer-perf-plan.md (D-I1).
 */
bool pa_append_int16_samples_to_live_vdsp(const std::string &bufferId, const int16_t *samples,
                                          size_t count, int sampleRate, std::string *errorCode,
                                          std::string *errorMessage);
#endif

/**
 * Append offline→live from floatPtr in chunks (no full readAllSamples materialize).
 * Perf keep: docs/internal/audiobuffer/performance/audiobuffer-perf-plan.md (C #16).
 */
bool pa_append_offline_to_live(const std::string &liveBufferId, const std::string &offlineBufferId,
                               std::string *errorCode, std::string *errorMessage);

/**
 * New offline id with one PCM copy from source floatPtr (same SR/channels; avoids double copy).
 * Perf keep: docs/internal/audiobuffer/performance/audiobuffer-perf-plan.md (C #16).
 */
bool pa_clone_offline(const std::string &sourceBufferId, std::string *offlineBufferIdOut,
                      std::string *errorCode, std::string *errorMessage);

/**
 * New offline id holding `mix - gain * part`, sample by sample. Both sources need the same
 * sample rate and channel count; the shorter one counts as silence past its end, so the
 * result has the length of the longer one. Values are not clamped.
 * Error codes: AUDIO_BUFFER_NOT_FOUND, AUDIO_SAMPLE_RATE_MISMATCH,
 * AUDIO_CHANNEL_COUNT_MISMATCH, AUDIO_INVALID_ARGUMENT (gain not finite), AUDIO_INTERNAL_ERROR.
 */
bool pa_create_offline_from_difference(const std::string &mixBufferId,
                                       const std::string &partBufferId, float gain,
                                       std::string *offlineBufferIdOut, std::string *errorCode,
                                       std::string *errorMessage);

/**
 * Drain live cursor into caller-owned dest (no allocating drainCursor vector).
 * Perf keep: docs/internal/audiobuffer/performance/audiobuffer-perf-plan.md (B — drain-into-dest).
 * A cursor that fell behind the retained data fails with `AUDIO_CURSOR_LAG_EXCEEDED`.
 */
bool pa_drain_cursor_into(const std::string &liveBufferId, int cursorId, float *dest,
                          int maxSamples, int *outCopied, std::string *errorCode,
                          std::string *errorMessage);

/** Same drain through an entry the caller holds (it no longer needs the id to be registered). */
bool pa_drain_entry_cursor_into(const std::shared_ptr<PaLiveEntry> &live, int cursorId,
                                float *dest, int maxSamples, int *outCopied,
                                std::string *errorCode, std::string *errorMessage);

/**
 * State of a live cursor (under the entry's cursor lock): 1 when the recording is finished and the
 * cursor has read all of it (final, whatever happens to the id afterwards), -1 when the cursor is
 * unknown or the buffer is gone from the registry (released or moved) before that, 0 otherwise.
 */
int pa_live_cursor_at_end(const std::string &liveBufferId, int cursorId);

/**
 * Same for a caller that holds the entry: the entry outlives its id (storage is only torn down
 * with the last reference), so a finished recording read to its end still reports 1 after the id
 * was released; every other state of a released id reports -1.
 */
int pa_live_entry_cursor_at_end(const std::shared_ptr<PaLiveEntry> &live,
                                const std::string &liveBufferId, int cursorId);

/**
 * The live audio input of a worker that reads it without a cursor (segment-driven pipelines),
 * for a caller that holds the entry: 1 when the recording is finished (final: the held entry
 * keeps its samples after the id is released or moved), 0 while it records under its id, -1
 * when the id was released (or the entry is gone) before the recording finished.
 */
int pa_live_entry_input_state(const std::shared_ptr<PaLiveEntry> &live,
                              const std::string &liveBufferId);

/**
 * A pipeline worker's look at its held live audio input after a drain that gave nothing: 1 when
 * the recording is finished and the cursor read all of it, 0 while more may come (still
 * recording under its id, or finished with samples left: the held entry keeps them after the id
 * is released), -1 when the id was released (or moved) while it was still recording, or the
 * cursor is unknown. Unlike pa_live_entry_cursor_at_end (the PCM player's strict look), a
 * finished recording is always read to its end.
 */
int pa_live_entry_input_at_end(const std::shared_ptr<PaLiveEntry> &live,
                               const std::string &liveBufferId, int cursorId);

bool pa_get_offline_metadata(const std::string &bufferId, int *sampleRate, int *numSamples,
                             std::string *errorCode, std::string *errorMessage);

/// Moves `samples` into an empty offline buffer. `producerSampleRate` > 0 relabels the buffer with the
/// rate the samples were produced at (e.g. a denoiser's model rate); 0 keeps the buffer's own rate.
bool pa_adopt_offline_samples_if_empty(const std::string &bufferId, std::vector<float> &&samples,
                                       std::string *errorCode, std::string *errorMessage,
                                       int producerSampleRate = 0);

void pa_sweepOrphanedTempFiles(int maxAgeSec = 3600);
void pa_sweepOrphanedOrchestrationFiles(int maxAgeSec = 3600);
void pa_cleanupOrphanedOrchestrationFiles(int maxAgeSec = 3600);

void pa_upgradeToMmapIfNeeded(const std::string &bufferId);

void pa_register_decode_cancel(const std::string &opId, std::shared_ptr<std::atomic<bool>> flag);
void pa_unregister_decode_cancel(const std::string &opId);
std::shared_ptr<std::atomic<bool>> pa_get_decode_cancel(const std::string &opId);

bool pa_create_offline_from_f32_file(const std::string &f32Path, int sampleRate, int channelCount,
                                     std::string *bufferIdOut, std::string *errorCode,
                                     std::string *errorMessage);

/**
 * Offline entry: RAM under threshold, else one mmap .f32.
 * Perf keep: docs/internal/audiobuffer/performance/audiobuffer-perf-plan.md (B — mmap threshold).
 */
std::shared_ptr<PaOfflineEntry> pa_create_entry_with_threshold(const std::string &bufferId,
                                                               int sampleRate, int channelCount,
                                                               std::vector<float> &samples);

bool pa_create_empty_offline(int sampleRate, int channelCount, std::string *bufferIdOut,
                             std::string *errorCode, std::string *errorMessage);

bool pa_create_live(int sampleRate, int channelCount, double windowSec,
                    const std::string &spoolPathOrEmpty, bool emitAppendEvents,
                    int appendEventMinIntervalMs, std::string *bufferIdOut,
                    std::string *errorCode, std::string *errorMessage);

/** The spool of a live buffer: where, whether the SDK owns the file, how much it keeps. */
struct PaLiveSpoolOptions {
  /** Empty: no spool (ring only). */
  std::string path;
  /** Delete the file on release (a path the SDK chose). */
  bool temporary = false;
  /** 0: keep everything; > 0: keep at least the newest maxSeconds (see PaLiveEntry). */
  double maxSeconds = 0;
};

/**
 * Receives the framesAppended events of live buffers made with pa_create_live (Android:
 * the JNI forwards them to Kotlin; iOS gives each entry its own callback instead).
 */
using PaLiveFramesAppendedSink =
    std::function<void(const std::string &bufferId, int sampleRate,
                       const PaLiveFramesAppendedPayload &payload)>;
void pa_set_live_frames_appended_sink(PaLiveFramesAppendedSink sink);

/** A spool cap is 0 (none) or a finite number > 0. */
bool pa_valid_spool_max_seconds(double maxSeconds);

/**
 * `AUDIO_INVALID_ARGUMENT` for a bad rate, channel count, window or cap;
 * `AUDIO_SPOOL_UNAVAILABLE` when a spool path was given and the file cannot be created or
 * its header written (nothing is created then).
 */
bool pa_create_live(int sampleRate, int channelCount, double windowSec,
                    const PaLiveSpoolOptions &spool, bool emitAppendEvents,
                    int appendEventMinIntervalMs, std::string *bufferIdOut,
                    std::string *errorCode, std::string *errorMessage);

bool pa_finalize_live(const std::string &liveBufferId, std::string *errorCode,
                      std::string *errorMessage);

bool pa_release_buffer(const std::string &bufferId);

bool pa_populate_offline_from_source_if_empty(const std::string &targetBufferId,
                                              const std::string &sourceBufferId,
                                              std::string *errorCode, std::string *errorMessage);

/** Bytes threshold for FILE_ORIGIN mmap decisions (after pa_configure_threshold). */
long pa_file_origin_threshold_bytes();

/** Bytes threshold for HEAP_ORIGIN mmap decisions (after pa_configure_threshold). */
long pa_heap_origin_threshold_bytes();
