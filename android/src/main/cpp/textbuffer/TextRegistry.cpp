#include "TextRegistry.h"
#include "TxtUtf16Codec.h"
#include "../common/CodedSplit.h"
#include "../common/SoNativeEnvLock.h"
#include "../common/SpoolMode.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <sstream>
#include <thread>

namespace {

std::string g_txt_cache_dir;
std::atomic<TxtPartialEmitFn> g_txt_partial_emit{nullptr};
std::atomic<TxtSegmentEmitFn> g_txt_segment_emit{nullptr};

// A leading-only throttle loses the end of a burst when no further write arrives.
// Keep one trailing snapshot per throttled buffer. One lazy timer serves both platforms,
// and neither the timer nor the writer holds the throttle mutex across a callback.
class PartialThrottle {
  using Clock = std::chrono::steady_clock;
  struct Slot {
    Clock::time_point next{};
    std::chrono::milliseconds interval{0};
    int64_t revision = 0;
    int length = 0;
    std::string source;
    bool pending = false;
  };

 public:
  ~PartialThrottle() {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      stopping_ = true;
    }
    changed_.notify_one();
    if (timer_.joinable()) timer_.join();
  }

  bool emitNow(const std::string &id, const char *source, int length, int64_t revision,
               int64_t intervalMs, const std::atomic<bool> *unregistered) {
    std::lock_guard<std::mutex> lock(mutex_);
    // A writer delayed after taking its snapshot must not recreate a released slot.
    if (unregistered && unregistered->load()) return false;
    auto &slot = slots_[id];
    if (revision <= slot.revision) return false;
    slot.revision = revision;
    const auto now = Clock::now();
    // Bound the conversion to clock ticks even for an extreme JS interval.
    const auto limit = std::chrono::duration_cast<std::chrono::milliseconds>(
        Clock::duration::max() / 2);
    slot.interval = std::min(std::chrono::milliseconds(intervalMs), limit);
    if (now >= slot.next) {
      slot.next = now + slot.interval;
      slot.pending = false;
      return true;
    }
    if (!timer_.joinable()) {
      try {
        timer_ = std::thread([this] { run(); });
      } catch (...) {
        // The write already advanced the revision. Let the caller emit after unlocking.
        slot.next = now + slot.interval;
        return true;
      }
    }
    slot.source = source ? source : "unknown";
    slot.length = length;
    if (!slot.pending) {
      slot.pending = true;
      changed_.notify_one();
    }
    return false;
  }

  void forget(const std::string &id) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (slots_.erase(id)) changed_.notify_one();
  }

 private:
  void run() {
    std::unique_lock<std::mutex> lock(mutex_);
    while (!stopping_) {
      auto due = slots_.end();
      for (auto it = slots_.begin(); it != slots_.end(); ++it) {
        if (it->second.pending &&
            (due == slots_.end() || it->second.next < due->second.next)) due = it;
      }
      if (due == slots_.end()) {
        changed_.wait(lock);
        continue;
      }
      const auto deadline = due->second.next;
      const auto now = Clock::now();
      if (now < deadline) {
        changed_.wait_until(lock, deadline);
        continue;
      }
      auto &slot = due->second;
      slot.pending = false;
      slot.next = now + slot.interval;
      try {
        const auto id = due->first;
        const auto snapshot = slot;
        lock.unlock();
        if (auto emit = g_txt_partial_emit.load(std::memory_order_acquire)) {
          emit(id, snapshot.source.c_str(), snapshot.length, snapshot.revision);
        }
      } catch (...) {
        // A failed bridge conversion must not terminate the timer thread.
      }
      if (!lock.owns_lock()) lock.lock();
    }
  }

  std::mutex mutex_;
  std::condition_variable changed_;
  std::unordered_map<std::string, Slot> slots_;
  std::thread timer_;
  bool stopping_ = false;
};

PartialThrottle &partialThrottle() {
  static PartialThrottle throttle;
  return throttle;
}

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

TxtLiveEntry::SpoolingMode toTxtSpoolMode(SoSpoolMode mode) {
  switch (mode) {
    case SoSpoolMode::Off:
      return TxtLiveEntry::SPOOL_OFF;
    case SoSpoolMode::Auto:
      return TxtLiveEntry::SPOOL_AUTO;
    case SoSpoolMode::On:
      break;
  }
  return TxtLiveEntry::SPOOL_ON;
}

std::string liveNotFound(const std::string &bufferId) {
  return "TEXT_BUFFER_NOT_FOUND: Live text buffer not found: " + bufferId;
}

}  // namespace

std::unordered_map<std::string, std::shared_ptr<TxtOfflineEntry>> g_txt_offline;
std::unordered_map<std::string, std::shared_ptr<TxtLiveEntry>> g_txt_live;
std::mutex g_txt_mutex;

#if defined(__GNUC__) || defined(__clang__)
#define TXT_WEAK_ATTR __attribute__((weak))
#else
#define TXT_WEAK_ATTR
#endif

TXT_WEAK_ATTR void seg_engine_on_text_write(const std::string & /*liveBufferId*/) {}
TXT_WEAK_ATTR void seg_engine_on_buffer_finalized(const std::string & /*bufferId*/) {}
TXT_WEAK_ATTR void seg_engine_on_buffer_released(const std::string & /*bufferId*/) {}

void txt_dispatch_pipeline_live_text_partial(const std::string &bufferId, const char *source,
                                             int utf16Length, int64_t revisionValue,
                                             int64_t partialEventMinIntervalMs,
                                             const std::atomic<bool> *unregistered) {
  auto emit = g_txt_partial_emit.load(std::memory_order_acquire);
  if (!emit) return;
  if (partialEventMinIntervalMs > 0 &&
      !partialThrottle().emitNow(bufferId, source, utf16Length, revisionValue,
                                 partialEventMinIntervalMs, unregistered)) {
    return;
  }
  emit(bufferId, source, utf16Length, revisionValue);
}

bool txt_claim_partial_delivery(const std::string &bufferId, int64_t revision) {
  std::lock_guard<std::mutex> lock(g_txt_mutex);
  auto it = g_txt_live.find(bufferId);
  if (it == g_txt_live.end() || !it->second || it->second->unregistered_) return false;
  auto &last = it->second->lastDeliveredPartialRevision;
  if (revision <= last) return false;
  last = revision;
  return true;
}

void txt_forget_partial_throttle(const std::string &bufferId) {
  partialThrottle().forget(bufferId);
}

void txt_emit_pipeline_live_text_segment(TxtLiveEntry &entry, const TextSegment &segment,
                                         int utf16Length, int totalSegments) {
  if (auto emit = g_txt_segment_emit.load()) emit(entry, segment, utf16Length, totalSegments);
}

void txt_set_segment_emit_fn(TxtSegmentEmitFn fn) {
  g_txt_segment_emit.store(fn);
}

void txt_set_partial_emit_fn(TxtPartialEmitFn fn) {
  g_txt_partial_emit.store(fn, std::memory_order_release);
}

void txt_configure_cache_dir(const std::string &cacheDir) { g_txt_cache_dir = cacheDir; }

std::string txt_temp_dir() {
  if (!g_txt_cache_dir.empty()) return g_txt_cache_dir;
  sherpa_onnx::NativeEnvReadLock environment;
  const char *tmp = std::getenv("TMPDIR");
  if (tmp && *tmp) return std::string(tmp);
  return "/tmp";
}

std::string txt_generate_id(const char *prefix) {
  return std::string(prefix) + makeUuidLike();
}

std::shared_ptr<TxtLiveEntry> txt_get_live_entry(const std::string &bufferId) {
  std::lock_guard<std::mutex> lock(g_txt_mutex);
  auto it = g_txt_live.find(bufferId);
  if (it == g_txt_live.end()) return nullptr;
  return it->second;
}

std::shared_ptr<TxtOfflineEntry> txt_get_offline_entry(const std::string &bufferId) {
  std::lock_guard<std::mutex> lock(g_txt_mutex);
  auto it = g_txt_offline.find(bufferId);
  if (it == g_txt_offline.end()) return nullptr;
  return it->second;
}

bool txt_acquire_offline_text_view(const std::string &bufferId, bool allowEmpty,
                                   TxtOfflineTextView *out, std::string *errorCode,
                                   std::string *errorMessage) {
  if (!out) {
    if (errorCode) *errorCode = "TEXT_INVALID_ARGUMENT";
    if (errorMessage) *errorMessage = "out must be non-null";
    return false;
  }
  *out = TxtOfflineTextView{};
  auto entry = txt_get_offline_entry(bufferId);
  if (!entry) {
    if (errorCode) *errorCode = "TEXT_BUFFER_NOT_FOUND";
    if (errorMessage) *errorMessage = "Offline text buffer not found";
    return false;
  }
  out->entry = std::move(entry);
  out->populated = out->entry->populated;
  out->lang = out->entry->lang.c_str();
  if (!out->entry->populated || out->entry->text.empty()) {
    if (!allowEmpty) {
      if (errorCode) *errorCode = "TEXT_BUFFER_EMPTY";
      if (errorMessage) *errorMessage = "Text buffer is empty or not populated";
      *out = TxtOfflineTextView{};
      return false;
    }
    out->data = nullptr;
    out->bytes = 0;
    return true;
  }
  out->data = out->entry->text.data();
  out->bytes = out->entry->text.size();
  return true;
}

// Splits a coded "TEXT_X: message" error into code and message; false when it is not coded.
static bool txt_split_coded_error(const std::string &raw, std::string *code, std::string *message) {
  return so_coded_split(raw, {"TEXT_"}, code, message);
}

bool txt_create_live_from_offline(const std::string &offlineBufferId, int windowMaxChars,
                                  int maxSegments, bool emitPartialEvents,
                                  int64_t partialEventMinIntervalMs, const std::string &spoolMode,
                                  const std::string &spoolPathOrEmpty, bool spoolTemporary,
                                  std::string *liveBufferIdOut, std::string *errorCode,
                                  std::string *errorMessage) {
  TxtOfflineTextView view;
  if (!txt_acquire_offline_text_view(offlineBufferId, /*allowEmpty=*/true, &view, errorCode,
                                     errorMessage)) {
    return false;
  }
  std::string liveId;
  std::string createErr;
  if (!txt_create_live(windowMaxChars, maxSegments, emitPartialEvents, partialEventMinIntervalMs,
                       spoolMode, spoolPathOrEmpty, spoolTemporary, /*spoolThresholdBytes=*/0, &liveId,
                       &createErr)) {
    // The create path reports coded errors ("TEXT_SPOOL_UNAVAILABLE: ..."); keep their code.
    std::string code, message;
    if (!txt_split_coded_error(createErr, &code, &message)) {
      code = "TEXT_INTERNAL_ERROR";
      message = createErr.empty() ? "Failed to create live text buffer" : createErr;
    }
    if (errorCode) *errorCode = code;
    if (errorMessage) *errorMessage = message;
    return false;
  }
  if (view.bytes > 0 && view.data != nullptr) {
    auto live = txt_get_live_entry(liveId);
    std::string writeErr;
    if (!txt_live_write_partial(live, std::string(view.data, view.bytes), &writeErr)) {
      txt_release_buffer(liveId);
      std::string code, message;
      if (!txt_split_coded_error(writeErr, &code, &message)) {
        code = "TEXT_INTERNAL_ERROR";
        message = writeErr.empty() ? "Failed to seed live text from offline" : writeErr;
      }
      if (errorCode) *errorCode = code;
      if (errorMessage) *errorMessage = message;
      return false;
    }
  }
  if (liveBufferIdOut) *liveBufferIdOut = liveId;
  return true;
}

bool txt_live_is_recording(const std::shared_ptr<TxtLiveEntry> &entry) {
  return entry && entry->state == TxtLiveEntry::RECORDING;
}

int txt_live_input_state(const std::string &bufferId) {
  auto entry = txt_get_live_entry(bufferId);
  if (!entry) return -1;
  return entry->state == TxtLiveEntry::FINISHED ? 1 : 0;
}

int txt_live_entry_input_state(const std::shared_ptr<TxtLiveEntry> &entry,
                               const std::string &bufferId) {
  (void)bufferId;
  // The flag is set under g_txt_mutex before the id leaves the registry: no lookup needed.
  if (!entry || entry->unregistered_) return -1;
  return entry->state == TxtLiveEntry::FINISHED ? 1 : 0;
}

bool txt_live_write_partial(const std::shared_ptr<TxtLiveEntry> &entry, const std::string &text,
                            std::string *error) {
  if (!entry) {
    if (error) *error = "TEXT_BUFFER_NOT_FOUND: Live text buffer not found";
    return false;
  }
  try {
    entry->writePartial(text);
    return true;
  } catch (const std::exception &e) {
    if (error) *error = e.what();
    return false;
  } catch (...) {
    if (error) *error = "Unknown live text writePartial error";
    return false;
  }
}

bool txt_live_append_text(const std::shared_ptr<TxtLiveEntry> &entry, const std::string &text,
                          std::string *error) {
  if (!entry) {
    if (error) *error = "TEXT_BUFFER_NOT_FOUND: Live text buffer not found";
    return false;
  }
  try {
    entry->appendText(text);
    return true;
  } catch (const std::exception &e) {
    if (error) *error = e.what();
    return false;
  } catch (...) {
    if (error) *error = "Unknown live text appendText error";
    return false;
  }
}

bool txt_live_commit_segment(const std::shared_ptr<TxtLiveEntry> &entry, const std::string &text,
                             const std::vector<std::string> &tokens,
                             const std::vector<int64_t> &timestamps, const std::string &source,
                             const std::string &metaJson, std::string *error,
                             int64_t startTimeUs) {
  if (!entry) {
    if (error) *error = "TEXT_BUFFER_NOT_FOUND: Live text buffer not found";
    return false;
  }
  try {
    entry->commitSegment(text, tokens, timestamps, source, metaJson, startTimeUs);
    return true;
  } catch (const std::exception &e) {
    if (error) *error = e.what();
    return false;
  } catch (...) {
    if (error) *error = "Unknown live text commitSegment error";
    return false;
  }
}

bool txt_write_partial(const std::string &liveBufferId, const std::string &text,
                       std::string *error) {
  auto entry = txt_get_live_entry(liveBufferId);
  if (!entry) {
    if (error) *error = liveNotFound(liveBufferId);
    return false;
  }
  return txt_live_write_partial(entry, text, error);
}

bool txt_append_text(const std::string &liveBufferId, const std::string &text,
                     std::string *error) {
  auto entry = txt_get_live_entry(liveBufferId);
  if (!entry) {
    if (error) *error = liveNotFound(liveBufferId);
    return false;
  }
  return txt_live_append_text(entry, text, error);
}

int txt_commit_segment(const std::string &liveBufferId, const std::string &text,
                       const std::vector<std::string> &tokens,
                       const std::vector<int64_t> &timestamps, const std::string &source,
                       const std::string &metaJson, int64_t startTimeUs, std::string *error) {
  auto entry = txt_get_live_entry(liveBufferId);
  if (!entry) {
    if (error) *error = liveNotFound(liveBufferId);
    return -1;
  }
  try {
    return entry->commitSegment(text, tokens, timestamps, source, metaJson, startTimeUs);
  } catch (const std::exception &e) {
    if (error) *error = e.what();
    return -1;
  } catch (...) {
    if (error) *error = "Unknown live text commitSegment error";
    return -1;
  }
}

bool txt_live_snapshot_text(const std::shared_ptr<TxtLiveEntry> &entry, std::string *textOut,
                            std::string *error) {
  if (!entry || !textOut) {
    if (error) *error = "TEXT_BUFFER_NOT_FOUND: Live text buffer not found";
    return false;
  }
  try {
    *textOut = entry->snapshotText();
    return true;
  } catch (const std::exception &e) {
    if (error) *error = e.what();
    return false;
  } catch (...) {
    if (error) *error = "Unknown live text snapshotText error";
    return false;
  }
}

int txt_live_partial_utf16_length(const std::shared_ptr<TxtLiveEntry> &entry) {
  if (!entry) return -1;
  try {
    return entry->partialUtf16Length();
  } catch (...) {
    return -1;
  }
}

bool txt_read_offline_text(const std::string &bufferId, std::string *text, std::string *error) {
  auto entry = txt_get_offline_entry(bufferId);
  if (!entry) {
    if (error) *error = "Offline text buffer not found";
    return false;
  }
  if (!entry->populated || entry->text.empty()) {
    if (error) *error = "Text buffer is empty or not populated";
    return false;
  }
  if (text) *text = entry->text;
  return true;
}

bool txt_read_offline_text_with_lang(const std::string &bufferId, std::string *text,
                                     std::string *lang, std::string *error) {
  auto entry = txt_get_offline_entry(bufferId);
  if (!entry) {
    if (error) *error = "Offline text buffer not found";
    return false;
  }
  if (!entry->populated || entry->text.empty()) {
    if (error) *error = "Text buffer is empty or not populated";
    return false;
  }
  if (text) *text = entry->text;
  if (lang) *lang = entry->lang;
  return true;
}

bool txt_copy_offline_text_utf16_slice(const std::string &bufferId, int utf16Start, int maxUtf16,
                                       std::string *out, std::string *error) {
  if (!out) {
    if (error) *error = "Output string is null";
    return false;
  }
  auto entry = txt_get_offline_entry(bufferId);
  if (!entry) {
    if (error) *error = "Offline text buffer not found";
    return false;
  }
  *out = txt_utf16_slice(entry->text, utf16Start, maxUtf16);
  return true;
}

bool txt_copy_live_snapshot_utf16_slice(const std::string &liveBufferId, int utf16Start,
                                        int maxUtf16, std::string *out, std::string *error) {
  if (!out) {
    if (error) *error = "Output string is null";
    return false;
  }
  auto live = txt_get_live_entry(liveBufferId);
  if (!live) {
    if (error) *error = liveNotFound(liveBufferId);
    return false;
  }
  try {
    *out = txt_utf16_slice(live->snapshotText(), utf16Start, maxUtf16);
    return true;
  } catch (const std::exception &e) {
    if (error) *error = e.what();
    return false;
  } catch (...) {
    if (error) *error = "Unknown live text snapshot slice error";
    return false;
  }
}

bool txt_copy_offline_text_utf16_units(const std::string &bufferId, int utf16Start, int maxUtf16,
                                       std::vector<uint16_t> *out, std::string *error) {
  if (!out) {
    if (error) *error = "Output vector is null";
    return false;
  }
  auto entry = txt_get_offline_entry(bufferId);
  if (!entry) {
    if (error) *error = "Offline text buffer not found";
    return false;
  }
  *out = txt_utf16_slice_units(entry->text, utf16Start, maxUtf16);
  return true;
}

bool txt_copy_live_snapshot_utf16_units(const std::string &liveBufferId, int utf16Start,
                                        int maxUtf16, std::vector<uint16_t> *out,
                                        std::string *error) {
  if (!out) {
    if (error) *error = "Output vector is null";
    return false;
  }
  auto live = txt_get_live_entry(liveBufferId);
  if (!live) {
    if (error) *error = liveNotFound(liveBufferId);
    return false;
  }
  try {
    *out = txt_utf16_slice_units(live->snapshotText(), utf16Start, maxUtf16);
    return true;
  } catch (const std::exception &e) {
    if (error) *error = e.what();
    return false;
  } catch (...) {
    if (error) *error = "Unknown live text snapshot utf16 units error";
    return false;
  }
}

bool txt_set_offline_structure(const std::string &bufferId,
                               std::shared_ptr<const TxtStructure> structure,
                               std::string *error) {
  std::shared_ptr<TxtOfflineEntry> entry = txt_get_offline_entry(bufferId);
  if (!entry) {
    if (error) *error = "Offline text buffer not found";
    return false;
  }
  if (!entry->trySetStructure(std::move(structure))) {
    if (error) *error = "Text buffer not populated or structure already set";
    return false;
  }
  return true;
}

std::shared_ptr<const TxtStructure> txt_get_offline_structure(const std::string &bufferId) {
  std::shared_ptr<TxtOfflineEntry> entry = txt_get_offline_entry(bufferId);
  return entry ? entry->getStructure() : nullptr;
}

bool txt_set_offline_ocr_layout(const std::string &bufferId,
                                std::shared_ptr<const TxtOcrLayout> layout,
                                std::string *error) {
  std::shared_ptr<TxtOfflineEntry> entry = txt_get_offline_entry(bufferId);
  if (!entry) {
    if (error) *error = "Offline text buffer not found";
    return false;
  }
  if (!entry->trySetOcrLayout(std::move(layout))) {
    if (error) *error = "Text buffer not populated or OCR layout already set";
    return false;
  }
  return true;
}

std::shared_ptr<const TxtOcrLayout> txt_get_offline_ocr_layout(const std::string &bufferId) {
  std::shared_ptr<TxtOfflineEntry> entry = txt_get_offline_entry(bufferId);
  return entry ? entry->getOcrLayout() : nullptr;
}

bool txt_populate_offline_if_empty(const std::string &bufferId, const std::string &text,
                                   const std::vector<std::string> &tokens,
                                   const std::vector<int64_t> &timestamps,
                                   const std::vector<int64_t> &durations, const std::string &lang,
                                   const std::string &emotion, const std::string &event,
                                   std::string *error) {
  return txt_populate_offline_if_empty(bufferId, text, tokens, timestamps, durations, lang, emotion,
                                       event, std::vector<TxtSpatialSpan>{}, error);
}

bool txt_populate_offline_if_empty(const std::string &bufferId, const std::string &text,
                                   const std::vector<std::string> &tokens,
                                   const std::vector<int64_t> &timestamps,
                                   const std::vector<int64_t> &durations, const std::string &lang,
                                   const std::string &emotion, const std::string &event,
                                   const std::vector<TxtSpatialSpan> &spatialSpans,
                                   std::string *error) {
  // Hold g_txt_mutex only for map lookup; copy under entry populateMutex.
  // Perf keep: docs/internal/textbuffer/performance/textbuffer-perf-plan.md (C5).
  std::shared_ptr<TxtOfflineEntry> entry;
  {
    std::lock_guard<std::mutex> lock(g_txt_mutex);
    auto it = g_txt_offline.find(bufferId);
    if (it == g_txt_offline.end() || !it->second) {
      if (error) *error = "Offline text buffer not found";
      return false;
    }
    entry = it->second;
  }
  if (!entry->tryPopulate(text, tokens, timestamps, durations, lang, emotion, event, spatialSpans)) {
    if (error) *error = "Text buffer already populated";
    return false;
  }
  return true;
}

bool txt_create_empty_offline(std::string *bufferIdOut, std::string *error) {
  (void)error;
  auto entry = std::make_shared<TxtOfflineEntry>();
  entry->bufferId = txt_generate_id("txt_off_");
  {
    std::lock_guard<std::mutex> lock(g_txt_mutex);
    g_txt_offline[entry->bufferId] = entry;
  }
  if (bufferIdOut) *bufferIdOut = entry->bufferId;
  return true;
}

bool txt_create_offline_from_text(const std::string &text, const std::string &lang,
                                  const std::string &emotion, const std::string &event,
                                  std::string *bufferIdOut, std::string *error) {
  (void)error;
  auto entry = std::make_shared<TxtOfflineEntry>();
  entry->bufferId = txt_generate_id("txt_off_");
  entry->populate(text, {}, {}, {}, lang, emotion, event, {});
  {
    std::lock_guard<std::mutex> lock(g_txt_mutex);
    g_txt_offline[entry->bufferId] = entry;
  }
  if (bufferIdOut) *bufferIdOut = entry->bufferId;
  return true;
}

bool txt_create_live(int windowMaxChars, int maxSegments, bool emitPartialEvents,
                     int64_t partialEventMinIntervalMs, const std::string &spoolMode,
                     const std::string &spoolPathOrEmpty, bool spoolTemporary,
                     int64_t spoolThresholdBytes, std::string *bufferIdOut, std::string *error) {
  try {
    auto entry = std::make_shared<TxtLiveEntry>();
    entry->bufferId = txt_generate_id("txt_live_");
    entry->windowMaxChars = windowMaxChars > 0 ? windowMaxChars : 65536;
    entry->maxSegments = maxSegments > 0 ? maxSegments : 1000;
    entry->emitPartialEvents = emitPartialEvents;
    entry->partialEventMinIntervalMs = partialEventMinIntervalMs;
    SoSpoolMode parsedMode = SoSpoolMode::On;
    if (!so_parse_spool_mode(spoolMode, &parsedMode)) {
      if (error) {
        *error = "TEXT_INVALID_ARGUMENT: Invalid text spooling mode: " + spoolMode +
                 ". Use 'off', 'auto', or 'on'.";
      }
      return false;
    }
    const TxtLiveEntry::SpoolingMode mode = toTxtSpoolMode(parsedMode);
    std::string spoolPath;
    if (mode != TxtLiveEntry::SPOOL_OFF) {
      spoolPath = spoolPathOrEmpty.empty()
                      ? (txt_temp_dir() + "/txt_spool_" + makeUuidLike() + ".bin")
                      : spoolPathOrEmpty;
    }
    // Same as the iOS create: the spool mode, path and threshold are set in one call, and a
    // spool that is on opens its writer now (a failure rejects the create with its code).
    entry->configureSpooling(mode, spoolPath, spoolTemporary, spoolThresholdBytes);
    {
      std::lock_guard<std::mutex> lock(g_txt_mutex);
      g_txt_live[entry->bufferId] = entry;
    }
    if (bufferIdOut) *bufferIdOut = entry->bufferId;
    return true;
  } catch (const std::exception &e) {
    if (error) *error = e.what();
    return false;
  }
}

bool txt_finalize_live(const std::string &liveBufferId, std::string *error) {
  auto entry = txt_get_live_entry(liveBufferId);
  if (!entry) {
    if (error) *error = liveNotFound(liveBufferId);
    return false;
  }
  try {
    entry->finalize_();
    return true;
  } catch (const std::exception &e) {
    if (error) *error = e.what();
    return false;
  }
}

bool txt_release_buffer(const std::string &bufferId) {
  std::shared_ptr<TxtLiveEntry> live;
  {
    std::lock_guard<std::mutex> lock(g_txt_mutex);
    auto o = g_txt_offline.find(bufferId);
    if (o != g_txt_offline.end()) {
      g_txt_offline.erase(o);
      return true;
    }
    auto l = g_txt_live.find(bufferId);
    if (l != g_txt_live.end()) {
      live = l->second;
      // Under g_txt_mutex, before the erase: a holder that sees the id gone also sees the flag.
      if (live) live->unregistered_ = true;
      g_txt_live.erase(l);
    } else {
      return false;
    }
  }
  if (live) {
    try {
      live->release();
    } catch (...) {
    }
    txt_forget_partial_throttle(bufferId);
  }
  return true;
}

bool txt_create_offline_from_live(const std::string &liveBufferId, const std::string &mode,
                                  std::string *bufferIdOut, std::string *error) {
  auto live = txt_get_live_entry(liveBufferId);
  if (!live) {
    if (error) *error = liveNotFound(liveBufferId);
    return false;
  }
  std::string text;
  try {
    if (mode == "windowSnapshot") {
      text = live->snapshotText();
    } else if (mode == "fullIfSpooled") {
      text = live->snapshotFullTextIfSpooled();
    } else {
      if (error) {
        *error = "TEXT_INVALID_ARGUMENT: Unknown mode: " + mode +
                 ". Use 'fullIfSpooled' or 'windowSnapshot'.";
      }
      return false;
    }
  } catch (const std::exception &e) {
    if (error) *error = e.what();
    return false;
  }
  return txt_create_offline_from_text(text, "", "", "", bufferIdOut, error);
}

void txt_release_all_entries() {
  std::unordered_map<std::string, std::shared_ptr<TxtLiveEntry>> liveToRelease;
  {
    std::lock_guard<std::mutex> lock(g_txt_mutex);
    liveToRelease = std::move(g_txt_live);
    g_txt_live.clear();
    for (auto &pair : liveToRelease) {
      if (pair.second) pair.second->unregistered_ = true;
    }
    g_txt_offline.clear();
  }
  for (auto &pair : liveToRelease) {
    try {
      if (pair.second) pair.second->release();
    } catch (...) {
    }
    txt_forget_partial_throttle(pair.first);
  }
}
