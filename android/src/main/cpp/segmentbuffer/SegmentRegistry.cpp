#include "SegmentRegistry.h"

#include "SegEngine.h"
#include "SegPayloadValidate.h"
#include "../common/SoNativeEnvLock.h"
#include "../common/SpoolMode.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <sstream>

namespace {

std::string g_seg_cache_dir;
std::atomic<SegAppendedEmitFn> g_seg_appended_emit{nullptr};

std::string makeUuidLike() {
  // Match TS dashed UUID; do not use unpadded std::hex.
  static thread_local std::mt19937_64 rng{std::random_device{}()};
  std::uniform_int_distribution<uint64_t> dist;
  const uint64_t a = dist(rng);
  const uint64_t b = dist(rng);
  char buf[40];
  std::snprintf(buf, sizeof(buf), "%08x-%04x-%04x-%04x-%012llx", static_cast<unsigned>(a >> 32),
                static_cast<unsigned>((a >> 16) & 0xffffu), static_cast<unsigned>(a & 0xffffu),
                static_cast<unsigned>((b >> 48) & 0xffffu),
                static_cast<unsigned long long>(b & 0xffffffffffffULL));
  return std::string(buf);
}

SegLiveEntry::SpoolingMode toSegSpoolMode(SoSpoolMode mode) {
  switch (mode) {
    case SoSpoolMode::Off:
      return SegLiveEntry::SPOOL_OFF;
    case SoSpoolMode::Auto:
      return SegLiveEntry::SPOOL_AUTO;
    case SoSpoolMode::On:
      break;
  }
  return SegLiveEntry::SPOOL_ON;
}

void notifyAppended(SegLiveEntry &entry, const SegLiveEntry::Commit &commit) {
  if (!entry.emitSegmentAppended && !commit.forceEmitAppended) return;
  const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::system_clock::now().time_since_epoch())
                          .count();
  std::shared_ptr<const SegLiveEntry::AppendedEmitter> emitter;
  {
    std::lock_guard<std::mutex> guard(entry.lock);
    if (!commit.forceEmitAppended && entry.segmentEventMinIntervalMs > 0 &&
        now - entry.lastSegmentEmitWallMs < entry.segmentEventMinIntervalMs) {
      return;
    }
    entry.lastSegmentEmitWallMs = now;
    emitter = entry.segmentAppendedEmitter;
  }
  if (emitter) {
    (*emitter)(entry.bufferId, commit.record, commit.index, commit.totalSegments);
  }
  if (auto emit = g_seg_appended_emit.load()) {
    emit(entry.bufferId, commit.record, commit.index, commit.totalSegments);
  }
}

}  // namespace

std::unordered_map<std::string, std::shared_ptr<SegOfflineEntry>> g_seg_offline;
std::unordered_map<std::string, std::shared_ptr<SegLiveEntry>> g_seg_live;
std::mutex g_seg_mutex;

#if defined(__GNUC__) || defined(__clang__)
#define SEG_WEAK_ATTR __attribute__((weak))
#else
#define SEG_WEAK_ATTR
#endif

SEG_WEAK_ATTR void seg_engine_on_text_write(const std::string & /*liveBufferId*/) {}
SEG_WEAK_ATTR void seg_engine_on_audio_append(const std::string & /*liveBufferId*/,
                                              const float * /*samples*/, size_t /*count*/,
                                              int /*sampleRate*/,
                                              int64_t /*totalSamplesWritten*/) {}
SEG_WEAK_ATTR void seg_engine_on_buffer_finalized(const std::string & /*bufferId*/) {}
SEG_WEAK_ATTR void seg_engine_on_buffer_released(const std::string & /*bufferId*/) {}
SEG_WEAK_ATTR bool seg_engine_detach(const std::string & /*engineId*/, bool /*flushFinal*/,
                                     std::string * /*error*/) {
  return false;
}
SEG_WEAK_ATTR bool seg_engine_flush(const std::string & /*engineId*/, std::string * /*error*/) {
  return false;
}
SEG_WEAK_ATTR bool seg_engine_peek_annotation(const std::string & /*segmentId*/,
                                              std::string * /*reason*/, std::string * /*source*/,
                                              int64_t * /*createdAtMs*/, int * /*segmentIndex*/) {
  return false;
}
SEG_WEAK_ATTR void seg_engine_record_annotation(const std::string &, const std::string &,
                                                  const std::string &, int64_t, int) {}

void seg_set_appended_emit_fn(SegAppendedEmitFn fn) { g_seg_appended_emit.store(fn); }

void seg_configure_cache_dir(const std::string &cacheDir) { g_seg_cache_dir = cacheDir; }

std::string seg_temp_dir() {
  if (!g_seg_cache_dir.empty()) return g_seg_cache_dir;
  sherpa_onnx::NativeEnvReadLock environment;
  const char *tmp = std::getenv("TMPDIR");
  if (tmp && *tmp) return std::string(tmp);
  return "/tmp";
}

std::string seg_uuid() { return makeUuidLike(); }

std::string seg_generate_id(const char *prefix) {
  return std::string(prefix) + "_" + makeUuidLike();
}

bool seg_is_valid_kind(const std::string &kind) {
  return kind == "speech" || kind == "alignment" || kind == "diarization";
}

std::shared_ptr<SegLiveEntry> seg_get_live_entry(const std::string &bufferId) {
  std::lock_guard<std::mutex> lock(g_seg_mutex);
  auto it = g_seg_live.find(bufferId);
  if (it == g_seg_live.end()) return nullptr;
  return it->second;
}

std::shared_ptr<SegOfflineEntry> seg_get_offline_entry(const std::string &bufferId) {
  std::lock_guard<std::mutex> lock(g_seg_mutex);
  auto it = g_seg_offline.find(bufferId);
  if (it == g_seg_offline.end()) return nullptr;
  return it->second;
}

int seg_live_add_commit_listener(
    const std::string &liveBufferId,
    std::function<void(const std::string &, int, const SegRecord &)> listener, std::string *error) {
  auto entry = seg_get_live_entry(liveBufferId);
  if (!entry) {
    if (error) *error = "SEGMENT_BUFFER_NOT_FOUND: Live segment buffer not found: " + liveBufferId;
    return -1;
  }
  try {
    return entry->addCommitListener(std::move(listener));
  } catch (const std::exception &e) {
    if (error) *error = e.what();
    return -1;
  }
}

void seg_live_remove_commit_listener(const std::string &liveBufferId, int token) {
  auto entry = seg_get_live_entry(liveBufferId);
  if (!entry) return;
  entry->removeCommitListener(token);
}

int seg_live_create_cursor(const std::string &liveBufferId, std::string *error) {
  auto entry = seg_get_live_entry(liveBufferId);
  if (!entry) {
    if (error) *error = "SEGMENT_BUFFER_NOT_FOUND: Live segment buffer not found: " + liveBufferId;
    return -1;
  }
  try {
    return entry->createSegmentCursor();
  } catch (const std::exception &e) {
    if (error) *error = e.what();
    return -1;
  }
}

std::vector<SegRecord> seg_live_drain_segments(const std::string &liveBufferId, int cursorId,
                                               int maxCount, int *startIndex, std::string *error) {
  auto entry = seg_get_live_entry(liveBufferId);
  if (!entry) {
    if (error) *error = "SEGMENT_BUFFER_NOT_FOUND: Live segment buffer not found: " + liveBufferId;
    if (startIndex) *startIndex = -1;
    return {};
  }
  try {
    return entry->drainSegments(cursorId, maxCount, startIndex);
  } catch (const std::exception &e) {
    if (error) *error = e.what();
    if (startIndex) *startIndex = -1;
    return {};
  }
}

void seg_live_release_cursor(const std::string &liveBufferId, int cursorId) {
  auto entry = seg_get_live_entry(liveBufferId);
  if (!entry) return;
  entry->releaseSegmentCursor(cursorId);
}

int seg_live_input_state(const std::string &liveBufferId) {
  auto entry = seg_get_live_entry(liveBufferId);
  if (!entry) return -1;
  std::lock_guard<std::mutex> lock(entry->lock);
  return entry->state == SegLiveEntry::FINISHED ? 1 : 0;
}

bool seg_live_append_segment(const std::string &liveBufferId, const std::string &kind,
                             const std::string &sourceAudioBufferId, int startSample, int endSample,
                             int sampleRate, int64_t durationUs, bool hasConfidence, double confidence,
                             const std::string &payloadJson, std::string *segmentId,
                             int *segmentIndex, std::string *error,
                             const SegAppendAnnotation *annotation, bool forceEmitAppended) {
  auto entry = seg_get_live_entry(liveBufferId);
  if (!entry) {
    if (error) *error = "SEGMENT_BUFFER_NOT_FOUND: Live segment buffer not found: " + liveBufferId;
    return false;
  }
  decltype(entry->commitQueue)::Ticket notification;
  const auto notify = [&entry](const SegLiveEntry::Commit &commit) {
    entry->commitQueue.invokeObserver([&] { notifyAppended(*entry, commit); });
    entry->notifyCommitListeners(commit.record.id, commit.index, commit.record);
  };
  try {
    SegRecord seg;
    seg.id = "seg_" + seg_uuid();
    seg.kind = kind.empty() ? "speech" : kind;
    if (!seg_is_valid_kind(seg.kind)) {
      if (error)
        *error =
            "SEGMENT_INVALID_ARGUMENT: kind must be one of speech, alignment, or diarization";
      return false;
    }
    if (sampleRate <= 0) {
      if (error) *error = "SEGMENT_INVALID_ARGUMENT: sampleRate must be > 0";
      return false;
    }
    if (endSample < startSample) {
      if (error) *error = "SEGMENT_INVALID_ARGUMENT: endSample must be >= startSample";
      return false;
    }
    seg.sourceAudioBufferId =
        sourceAudioBufferId.empty() ? entry->sourceAudioBufferId : sourceAudioBufferId;
    seg.startSample = startSample;
    seg.endSample = endSample;
    seg.sampleRate = sampleRate;
    seg.durationUs = durationUs > 0
                         ? durationUs
                         : seg_frames_to_us(static_cast<int64_t>(seg.endSample) - seg.startSample,
                                            seg.sampleRate);
    seg.hasConfidence = hasConfidence;
    if (hasConfidence) seg.confidence = confidence;
    seg.payloadJson = payloadJson;

    int idx = 0;
    const SegRecord *record = nullptr;
    {
      // Serialize writers through publication, including finalize and release.
      // Window readers need only the inner lock, even during checkpoint I/O.
      std::lock_guard<std::mutex> writer(entry->spoolLock);
      std::unique_lock<std::mutex> window(entry->lock);
      if (entry->unregistered_) {
        if (error) *error = "SEGMENT_BUFFER_NOT_FOUND: Live segment buffer not found: " + liveBufferId;
        return false;
      }
      if (entry->state == SegLiveEntry::FINISHED) {
        if (error) *error = "SEGMENT_ALREADY_FINALIZED: Live segment buffer is finalized";
        return false;
      }
      if (seg.kind == "speech") {
        std::string payloadErr;
        if (!seg_validate_speech_payload_json(payloadJson, &payloadErr)) {
          if (error)
            *error = payloadErr.empty() ? "SEGMENT_INVALID_ARGUMENT: Invalid speech payload"
                                        : payloadErr;
          return false;
        }
      }
      idx = static_cast<int>(entry->evictedCount + static_cast<int64_t>(entry->segments.size()));
      // Prepare all window allocations before writing the spool. Once the write
      // succeeds, publishing the record and advancing the counters cannot allocate.
      SegRecord pending = seg;
      if (entry->segments.size() == entry->segments.capacity()) {
        entry->segments.reserve(std::max<size_t>(1, entry->segments.size() * 2));
      }
      const int appendedSize = static_cast<int>(entry->segments.size() + 1);
      const bool evicts = appendedSize > entry->maxSegments;
      const auto &commit = entry->commitQueue.reserve(
          notification, {std::move(seg), idx, appendedSize - evicts, forceEmitAppended});
      record = &commit.record;
      window.unlock();
      entry->appendSegmentToSpoolLocked(pending);
      window.lock();
      entry->publishSpoolInfoLocked();
      entry->segments.push_back(std::move(pending));
      if (evicts) {
        entry->segments.erase(entry->segments.begin());
        entry->evictedCount++;
      }
      entry->totalSegmentsWritten++;
    }
    if (annotation) {
      seg_engine_record_annotation(record->id, annotation->reason, annotation->source,
                                   annotation->createdAtMs, idx);
    }
    if (segmentId) *segmentId = record->id;
    if (segmentIndex) *segmentIndex = idx;
    entry->commitQueue.complete(entry->lock, notification, true, notify);
    return true;
  } catch (const std::exception &e) {
    entry->commitQueue.complete(entry->lock, notification, false, notify);
    if (error) *error = e.what();
    return false;
  } catch (...) {
    entry->commitQueue.complete(entry->lock, notification, false, notify);
    throw;
  }
}

bool seg_create_empty_offline(const std::string &sourceAudioBufferIdOrEmpty, std::string *bufferIdOut,
                              std::string *error) {
  (void)error;
  auto entry = std::make_shared<SegOfflineEntry>();
  entry->bufferId = seg_generate_id("seg_off");
  entry->sourceAudioBufferId = sourceAudioBufferIdOrEmpty;
  entry->populated = false;
  {
    std::lock_guard<std::mutex> lock(g_seg_mutex);
    g_seg_offline[entry->bufferId] = entry;
  }
  if (bufferIdOut) *bufferIdOut = entry->bufferId;
  return true;
}

bool seg_create_live(const std::string &sourceAudioBufferIdOrEmpty, int maxSegments,
                     const std::string &spoolMode, const std::string &spoolPathOrEmpty,
                     bool spoolTemporary, int64_t spoolThresholdBytes, bool emitSegmentAppended,
                     int64_t segmentEventMinIntervalMs, std::string *bufferIdOut,
                     std::string *error) {
  SoSpoolMode parsedMode = SoSpoolMode::On;
  if (!so_parse_spool_mode(spoolMode, &parsedMode)) {
    if (error) {
      *error = "SEGMENT_INVALID_ARGUMENT: Invalid segment spooling mode: " + spoolMode +
               ". Use 'off', 'auto', or 'on'.";
    }
    return false;
  }
  try {
    auto entry = std::make_shared<SegLiveEntry>();
    entry->bufferId = seg_generate_id("seg_live");
    entry->sourceAudioBufferId = sourceAudioBufferIdOrEmpty;
    entry->maxSegments = std::max(1, maxSegments);
    entry->spoolingMode = toSegSpoolMode(parsedMode);
    entry->spoolTemporary = spoolTemporary;
    entry->spoolThresholdBytes = spoolThresholdBytes;
    entry->emitSegmentAppended = emitSegmentAppended;
    entry->segmentEventMinIntervalMs = segmentEventMinIntervalMs;
    if (entry->spoolingMode != SegLiveEntry::SPOOL_OFF) {
      entry->spoolPath = spoolPathOrEmpty.empty()
                             ? (seg_temp_dir() + "/seg_spool_" + makeUuidLike())
                             : spoolPathOrEmpty;
    }
    entry->activateSpoolIfNeeded();
    {
      std::lock_guard<std::mutex> lock(g_seg_mutex);
      g_seg_live[entry->bufferId] = entry;
    }
    if (bufferIdOut) *bufferIdOut = entry->bufferId;
    return true;
  } catch (const std::exception &e) {
    if (error) *error = e.what();
    return false;
  }
}

bool seg_finalize_live(const std::string &liveBufferId, std::string *error) {
  auto entry = seg_get_live_entry(liveBufferId);
  if (!entry) {
    if (error) *error = "SEGMENT_BUFFER_NOT_FOUND: Live segment buffer not found: " + liveBufferId;
    return false;
  }
  try {
    entry->finalize_();
    seg_engine_on_buffer_finalized(liveBufferId);
    return true;
  } catch (const std::exception &e) {
    if (error) *error = e.what();
    return false;
  }
}

bool seg_release_buffer(const std::string &bufferId) {
  std::shared_ptr<SegLiveEntry> live;
  {
    std::lock_guard<std::mutex> lock(g_seg_mutex);
    auto lit = g_seg_live.find(bufferId);
    if (lit != g_seg_live.end()) {
      live = lit->second;
      // Under g_seg_mutex, before the erase: a holder that sees the id gone also sees the flag.
      if (live) live->unregistered_ = true;
      g_seg_live.erase(lit);
    }
    g_seg_offline.erase(bufferId);
  }
  if (live) {
    try {
      live->release();
    } catch (...) {
    }
    seg_engine_on_buffer_released(bufferId);
    return true;
  }
  return true;
}

bool seg_create_offline_from_live(const std::string &liveBufferId, const std::string &mode,
                                  std::string *bufferIdOut, std::string *error) {
  auto live = seg_get_live_entry(liveBufferId);
  if (!live) {
    if (error) *error = "SEGMENT_BUFFER_NOT_FOUND: Live segment buffer not found: " + liveBufferId;
    return false;
  }
  try {
    std::vector<SegRecord> records;
    if (mode == "windowSnapshot") {
      records = live->snapshotWindow();
    } else if (mode == "fullIfSpooled" || mode.empty()) {
      records = live->snapshotFullIfSpooled();
    } else {
      if (error)
        *error =
            "SEGMENT_INVALID_ARGUMENT: Unknown mode: " + mode +
            ". Use 'fullIfSpooled' or 'windowSnapshot'.";
      return false;
    }
    auto off = std::make_shared<SegOfflineEntry>();
    off->bufferId = seg_generate_id("seg_off");
    off->sourceAudioBufferId = live->sourceAudioBufferId;
    off->segments = std::move(records);
    off->populated = true;
    {
      std::lock_guard<std::mutex> lock(g_seg_mutex);
      g_seg_offline[off->bufferId] = off;
    }
    if (bufferIdOut) *bufferIdOut = off->bufferId;
    return true;
  } catch (const std::exception &e) {
    if (error) *error = e.what();
    return false;
  }
}

bool seg_populate_offline_from_live_if_empty(const std::string &offlineBufferId,
                                             const std::string &liveBufferId,
                                             const std::string &mode, std::string *error) {
  auto live = seg_get_live_entry(liveBufferId);
  auto off = seg_get_offline_entry(offlineBufferId);
  if (!live) {
    if (error) *error = "SEGMENT_BUFFER_NOT_FOUND: Live segment buffer not found: " + liveBufferId;
    return false;
  }
  if (!off) {
    if (error)
      *error = "SEGMENT_BUFFER_NOT_FOUND: Offline segment buffer not found: " + offlineBufferId;
    return false;
  }
  if (off->populated || !off->segments.empty()) {
    return true;
  }
  try {
    std::vector<SegRecord> records;
    if (mode == "windowSnapshot") {
      records = live->snapshotWindow();
    } else if (mode == "fullIfSpooled" || mode.empty()) {
      records = live->snapshotFullIfSpooled();
    } else {
      if (error)
        *error =
            "SEGMENT_INVALID_ARGUMENT: Unknown mode: " + mode +
            ". Use 'fullIfSpooled' or 'windowSnapshot'.";
      return false;
    }
    off->segments = std::move(records);
    off->populated = true;
    if (off->sourceAudioBufferId.empty()) {
      off->sourceAudioBufferId = live->sourceAudioBufferId;
    }
    return true;
  } catch (const std::exception &e) {
    if (error) *error = e.what();
    return false;
  }
}

int seg_offline_segment_count(const std::string &offlineBufferId) {
  auto off = seg_get_offline_entry(offlineBufferId);
  if (!off) return -1;
  return static_cast<int>(off->segments.size());
}

std::vector<SegRecord> seg_offline_get_segments(const std::string &offlineBufferId, int start,
                                                int maxCount) {
  auto off = seg_get_offline_entry(offlineBufferId);
  if (!off || start < 0 || maxCount < 0) return {};
  const int total = static_cast<int>(off->segments.size());
  if (start >= total || maxCount == 0) return {};
  const int64_t end64 = std::min<int64_t>(static_cast<int64_t>(start) + maxCount, total);
  const int end = static_cast<int>(end64);
  return std::vector<SegRecord>(off->segments.begin() + start, off->segments.begin() + end);
}

std::vector<SegRecord> seg_live_get_window_segments(const std::string &liveBufferId, int start,
                                                    int maxCount) {
  auto live = seg_get_live_entry(liveBufferId);
  if (!live || start < 0 || maxCount < 0) return {};
  std::lock_guard<std::mutex> lock(live->lock);
  const int total = static_cast<int>(live->segments.size());
  if (start >= total || maxCount == 0) return {};
  const int64_t end64 = std::min<int64_t>(static_cast<int64_t>(start) + maxCount, total);
  const int end = static_cast<int>(end64);
  return std::vector<SegRecord>(live->segments.begin() + start, live->segments.begin() + end);
}

bool seg_offline_populate(const std::string &offlineBufferId,
                          std::vector<SegRecord> records, std::string *error) {
  std::lock_guard<std::mutex> lock(g_seg_mutex);
  auto it = g_seg_offline.find(offlineBufferId);
  if (it == g_seg_offline.end() || !it->second) {
    if (error)
      *error = "SEGMENT_BUFFER_NOT_FOUND: Offline segment buffer not found: " + offlineBufferId;
    return false;
  }
  const auto &off = it->second;
  if (off->populated || !off->segments.empty()) {
    if (error)
      *error = "SEGMENT_INVALID_STATE: Offline segment buffer already populated: " + offlineBufferId;
    return false;
  }
  // Readers that already took a shared pointer can finish using the empty snapshot.
  auto populated = std::make_shared<SegOfflineEntry>();
  populated->bufferId = off->bufferId;
  populated->sourceAudioBufferId = off->sourceAudioBufferId;
  populated->segments = std::move(records);
  populated->populated = true;
  it->second = std::move(populated);
  return true;
}

int seg_clamp_tm_page_count(int requested) {
  if (requested <= 0) return 0;
  return std::min(requested, SEG_TM_MAX_PAGE_COUNT);
}

void seg_release_all_entries() {
  std::vector<std::shared_ptr<SegLiveEntry>> liveEntries;
  {
    std::lock_guard<std::mutex> lock(g_seg_mutex);
    for (auto &kv : g_seg_live) {
      if (kv.second) kv.second->unregistered_ = true;
      liveEntries.push_back(kv.second);
    }
    g_seg_live.clear();
    g_seg_offline.clear();
  }
  for (auto &e : liveEntries) {
    try {
      e->release();
    } catch (...) {
    }
  }
}
