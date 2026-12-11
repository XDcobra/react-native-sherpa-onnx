#pragma once

/**
 * PaLiveEntry — Live audio buffer entry for the pipeline audio registry (iOS).
 *
 * Extracted to a header so that streaming pipeline workers (EnhancementPipelineWorker, etc.)
 * can access PaLiveEntry members. The actual registry globals live in SherpaOnnx+PipelineAudioGlobals.h.
 */

#include "PaFileIdentity.h"
#include "../common/SoError.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <functional>
#include <mutex>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

#ifdef __OBJC__
#import <Foundation/Foundation.h>
#include <CoreFoundation/CoreFoundation.h>
#endif

inline uint64_t pa_now_ms() {
#ifdef __OBJC__
  return (uint64_t)(CFAbsoluteTimeGetCurrent() * 1000.0);
#else
  return (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
#endif
}

// ==================== Append origin types ====================

enum class PaLiveIngressSource { Mic, Append, AppendOffline, FileIngest };
enum class PaLivePipelineWriter { Enhancement, Tts, Separation };
enum class PaLiveAppendKind { Ingress, Pipeline, Mixed };

inline const char *pa_live_ingress_wire(PaLiveIngressSource s) {
  switch (s) {
    case PaLiveIngressSource::Mic: return "mic";
    case PaLiveIngressSource::Append: return "append";
    case PaLiveIngressSource::AppendOffline: return "append_offline";
    case PaLiveIngressSource::FileIngest: return "file_ingest";
  }
  return "mic";
}

inline const char *pa_live_pipeline_writer_wire(PaLivePipelineWriter w) {
  switch (w) {
    case PaLivePipelineWriter::Enhancement: return "enhancement";
    case PaLivePipelineWriter::Tts: return "tts";
    case PaLivePipelineWriter::Separation: return "separation";
  }
  return "enhancement";
}

inline const char *pa_live_append_kind_wire(PaLiveAppendKind k) {
  switch (k) {
    case PaLiveAppendKind::Ingress: return "ingress";
    case PaLiveAppendKind::Pipeline: return "pipeline";
    case PaLiveAppendKind::Mixed: return "mixed";
  }
  return "mixed";
}

struct PaLiveAppendOrigin {
  enum class Tag { Ingress, Pipeline } tag;
  // Named `source` (not `ingress`) to avoid clashing with static factory ingress().
  PaLiveIngressSource source = PaLiveIngressSource::Mic;
  PaLivePipelineWriter writer = PaLivePipelineWriter::Enhancement;

  static PaLiveAppendOrigin ingress(PaLiveIngressSource s) {
    PaLiveAppendOrigin o;
    o.tag = Tag::Ingress;
    o.source = s;
    return o;
  }

  static PaLiveAppendOrigin pipeline(PaLivePipelineWriter w) {
    PaLiveAppendOrigin o;
    o.tag = Tag::Pipeline;
    o.writer = w;
    return o;
  }

  bool operator==(const PaLiveAppendOrigin &other) const {
    if (tag != other.tag) return false;
    if (tag == Tag::Ingress) return source == other.source;
    return writer == other.writer;
  }

  bool operator!=(const PaLiveAppendOrigin &other) const { return !(*this == other); }
};

struct PaLiveFramesAppendedPayload {
  PaLiveAppendKind appendKind = PaLiveAppendKind::Mixed;
  PaLiveIngressSource ingressSource = PaLiveIngressSource::Mic;
  PaLivePipelineWriter pipelineWriter = PaLivePipelineWriter::Enhancement;
  int frameCount = 0;
  int64_t totalSamplesWritten = 0;

  static PaLiveFramesAppendedPayload fromOrigin(
    const PaLiveAppendOrigin &origin,
    int frameCount,
    int64_t totalSamplesWritten
  ) {
    PaLiveFramesAppendedPayload payload;
    payload.frameCount = frameCount;
    payload.totalSamplesWritten = totalSamplesWritten;
    if (origin.tag == PaLiveAppendOrigin::Tag::Ingress) {
      payload.appendKind = PaLiveAppendKind::Ingress;
      payload.ingressSource = origin.source;
    } else {
      payload.appendKind = PaLiveAppendKind::Pipeline;
      payload.pipelineWriter = origin.writer;
    }
    return payload;
  }

  static PaLiveFramesAppendedPayload mixed(int frameCount, int64_t totalSamplesWritten) {
    PaLiveFramesAppendedPayload payload;
    payload.appendKind = PaLiveAppendKind::Mixed;
    payload.frameCount = frameCount;
    payload.totalSamplesWritten = totalSamplesWritten;
    return payload;
  }
};

// Segmentation engine hooks are implemented in segmentbuffer bridge.
void seg_engine_on_audio_append(
  const std::string &liveBufferId,
  const float *samples,
  size_t count,
  int sampleRate,
  int64_t totalSamplesWritten
);
void seg_engine_on_buffer_finalized(const std::string &bufferId);
void seg_engine_on_buffer_released(const std::string &bufferId);

// ==================== Inline utility functions ====================

// Prefer matched SR (C #6); this scalar path is the fallback when rates differ (C #5 skipped).
// Perf keep: docs/internal/audiobuffer/performance/audiobuffer-perf-plan.md (C #6).
inline std::vector<float> pa_resampleLinear(const float *input, size_t inputSize, int inputRate, int outputRate) {
  if (inputSize == 0 || inputRate <= 0 || outputRate <= 0 || inputRate == outputRate) {
    return std::vector<float>(input, input + inputSize);
  }
  size_t outputSize = std::max((size_t)1, (size_t)((int64_t)inputSize * outputRate / inputRate));
  std::vector<float> out(outputSize);
  double ratio = (double)inputRate / (double)outputRate;
  for (size_t i = 0; i < outputSize; i++) {
    double src = i * ratio;
    size_t left = std::min((size_t)src, inputSize > 0 ? inputSize - 1 : 0);
    size_t right = std::min(left + 1, inputSize > 0 ? inputSize - 1 : 0);
    float frac = (float)(src - left);
    out[i] = input[left] + (input[right] - input[left]) * frac;
  }
  return out;
}

inline void pa_writeWavHeaderToStream(std::ostream &f, int sampleRate, int bitsPerSample, int audioFormat, int dataSize) {
  auto writeU32LE = [&](uint32_t v) { f.write(reinterpret_cast<char*>(&v), 4); };
  auto writeU16LE = [&](uint16_t v) { f.write(reinterpret_cast<char*>(&v), 2); };
  int fileSize = 44 + dataSize;
  f.write("RIFF", 4);
  writeU32LE(fileSize - 8);
  f.write("WAVE", 4);
  f.write("fmt ", 4);
  writeU32LE(16);
  writeU16LE(audioFormat);
  writeU16LE(1); // mono
  writeU32LE(sampleRate);
  int bytesPerSample = bitsPerSample / 8;
  writeU32LE(sampleRate * bytesPerSample);
  writeU16LE(bytesPerSample);
  writeU16LE(bitsPerSample);
  f.write("data", 4);
  writeU32LE(dataSize);
}

// Set while an append whose caller sends the framesAppended event itself runs (Android:
// the Kotlin LiveEntry, which knows the mic / pipeline origin): the entry sends none.
inline thread_local bool pa_live_append_event_from_caller = false;

// ==================== PaLiveEntry ====================

struct PaLiveEntry {
  enum State { RECORDING, FINISHED };
  // Set once the storage is freed. Read and written under cursorMutex where it gates cursors.
  std::atomic<bool> released_{false};
  // Set under cursorMutex when a move into an offline buffer commits: no cursor can be made
  // any more, and the entry only waits for its last holder to let go.
  std::atomic<bool> moved_{false};
  // Set under g_pa_mutex when the id leaves the registry (pa_release_buffer, a committed move),
  // before any holder could see the id gone (cleared only when a failed move puts the id back). A holder reads it without a lock: a
  // producer that holds the entry (iOS mic and file ingest, a worker writing its output) stops
  // feeding it (tryAppendSamples answers BUFFER_FINALIZED, as an append by id does), and a
  // worker's look at its input (pa_live_entry_input_*) needs no registry lookup.
  std::atomic<bool> unregistered_{false};
  // CANCELLED only for an append that waited for room (backpressure) and was given an abort
  // flag that was set meanwhile: nothing of it was written.
  enum class AppendResult { APPENDED, BUFFER_FINALIZED, CANCELLED };

  std::string bufferId;
  int sampleRate;
  int channelCount;
  std::atomic<State> state{RECORDING};

  // Ring buffer
  int windowCapacity;
  // Fixed-size live ring (RSS ≈ 4 × sr × windowSec).
  // Perf keep: docs/internal/audiobuffer/performance/audiobuffer-perf-plan.md (B — live ring).
  std::vector<float> ring;
  int writePos = 0;
  std::atomic<int64_t> totalSamplesWritten{0};
  int64_t totalSamplesDropped = 0;
  std::mutex ringMutex;

  /**
   * Write n samples into the ring at writePos via contiguous memcpy (caller holds ringMutex).
   * Perf keep: docs/internal/audiobuffer/performance/audiobuffer-perf-plan.md (C #1).
   */
  void writeRingContiguous(const float *src, int n) {
    if (!src || n <= 0 || windowCapacity <= 0) return;
    const int cap = windowCapacity;
    while (n > 0) {
      const int first = std::min(n, cap - writePos);
      std::memcpy(ring.data() + writePos, src, (size_t)first * sizeof(float));
      writePos = (writePos + first) % cap;
      src += first;
      n -= first;
    }
  }

  /**
   * Read n samples from ringOffset into a linear dest via ≤2 memcpy spans (caller holds ringMutex).
   * Perf keep: docs/internal/audiobuffer/performance/audiobuffer-perf-plan.md (C #2).
   */
  void readRingContiguous(int ringOffset, float *dest, int n) const {
    if (!dest || n <= 0 || windowCapacity <= 0) return;
    const int cap = windowCapacity;
    int off = ringOffset % cap;
    if (off < 0) off += cap;
    const int first = std::min(n, cap - off);
    std::memcpy(dest, ring.data() + off, (size_t)first * sizeof(float));
    const int second = n - first;
    if (second > 0) {
      std::memcpy(dest + first, ring.data(), (size_t)second * sizeof(float));
    }
  }

  // Backpressure
  std::mutex backpressureMutex;
  // Serialises the final room check and the write of backpressured producers (see tryAppendSamples).
  std::mutex backpressureProducerMutex_;
  std::condition_variable backpressureCV;

  // F32 WAV spool = lossless authority behind the fixed ring.
  // Perf keep: docs/internal/audiobuffer/performance/audiobuffer-perf-plan.md (B — live spool).
  std::atomic<bool> hasActiveSpool{false};
  std::string spoolPath;
  std::fstream spoolFile;
  // The spool file holds the samples [spoolBaseSample, spoolBaseSample + spoolSamplesWritten)
  // of the session: a spool enabled mid-session starts later, a capped one drops its oldest.
  std::atomic<int64_t> spoolSamplesWritten{0};
  std::atomic<int64_t> spoolBaseSample{0};
  /**
   * Retention cap (`{ mode: 'maxDuration', maxMs }`, `{ mode: 'path', trim: { maxMs } }`;
   * in seconds here): the spool keeps at least the newest spoolMaxSeconds and deletes older samples once a
   * quarter of the cap more has piled up (so it holds up to 1.25 x the cap). 0 keeps all.
   */
  double spoolMaxSeconds = 0;
  bool isTemporarySpool = false;
  /**
   * A write to the spool failed (full disk, quota, the file went away): the file stops at the
   * last good sample, the entry keeps recording into the ring and no longer counts or writes
   * spool samples. A moved or exported "whole session" would be incomplete, so the move is
   * refused (`AUDIO_TRANSFER_SPOOL_UNAVAILABLE`) and `info.spoolFailed` reports it.
   */
  std::atomic<bool> spoolFailed{false};
  // Spool writes, trims and the close at finalize / release. Taken before ringMutex.
  std::mutex spoolWriteMutex;

  // Spool reader (for cursor reads behind the ring)
  std::mutex spoolReadMutex;
  std::ifstream spoolReadFile;
  bool spoolReadFileOpen = false;

  // Cursors
  struct CursorHandle {
    int cursorId;
    int64_t absoluteReadPos;
  };
  int nextCursorId = 0;
  std::unordered_map<int, CursorHandle> cursors;
  std::mutex cursorMutex;

  // Append events (JS callback), fixed at construction; minInterval coalesces bridge rate.
  // Perf keep: docs/internal/audiobuffer/performance/audiobuffer-perf-plan.md (B — append-event coalesce).
  bool appendEventsEnabled = false;
  int appendEventMinIntervalMs = 0;
  std::function<void(const PaLiveFramesAppendedPayload &)> onFramesAppended;
  std::mutex appendEventMutex;
  uint64_t lastAppendEventAtMs = 0;
  int pendingFrames = 0;
  bool pendingHasOrigin = false;
  PaLiveAppendOrigin pendingOrigin{};
  bool pendingIsMixed = false;

  // Token-based native append listener system for pipeline workers.
  struct NativeAppendListener {
    int token;
    std::function<void()> callback;
  };
  std::vector<NativeAppendListener> nativeAppendListeners;
  std::mutex nativeAppendListenerMutex;
  int nextListenerToken_ = 0;

  /** Add a listener and return a unique token for removal. */
  int addAppendListener(std::function<void()> listener) {
    std::lock_guard<std::mutex> lock(nativeAppendListenerMutex);
    int token = nextListenerToken_++;
    nativeAppendListeners.push_back({token, std::move(listener)});
    return token;
  }

  /** Remove a listener by its token. Safe even if index shifts. */
  void removeAppendListener(int token) {
    std::lock_guard<std::mutex> lock(nativeAppendListenerMutex);
    for (auto it = nativeAppendListeners.begin(); it != nativeAppendListeners.end(); ++it) {
      if (it->token == token) {
        nativeAppendListeners.erase(it);
        return;
      }
    }
  }

  size_t appendListenerCount() {
    std::lock_guard<std::mutex> lock(nativeAppendListenerMutex);
    return nativeAppendListeners.size();
  }

  /**
   * Snapshot append listeners under lock, invoke after unlock (avoids nested deadlock).
   * Perf keep: docs/internal/audiobuffer/performance/audiobuffer-perf-plan.md (C #13).
   */
  void notifyAppendListeners() {
    std::vector<std::function<void()>> callbacks;
    {
      std::lock_guard<std::mutex> lock(nativeAppendListenerMutex);
      callbacks.reserve(nativeAppendListeners.size());
      for (auto &entry : nativeAppendListeners) {
        callbacks.push_back(entry.callback);
      }
    }
    for (auto &cb : callbacks) {
      if (cb) cb();
    }
  }

  PaLiveEntry(const std::string &bid, int sr, int ch, double windowSec,
              const std::string &spoolPathArg,
              bool emitAppendedEvents,
              int appendEventMinIntervalMsArg,
              std::function<void(const PaLiveFramesAppendedPayload &)> onFramesAppendedArg)
    : bufferId(bid), sampleRate(sr), channelCount(ch) {
    appendEventsEnabled = emitAppendedEvents;
    appendEventMinIntervalMs = std::max(0, appendEventMinIntervalMsArg);
    onFramesAppended = std::move(onFramesAppendedArg);

    windowCapacity = std::max(sr, (int)(windowSec * sr));
    ring.resize(windowCapacity, 0.0f);

    if (!spoolPathArg.empty()) {
      spoolPath = spoolPathArg;
      if (openSpoolFileLocked_(sr)) {
        hasActiveSpool = true;
        openSpoolReader();
      } else {
        spoolPath.clear();
      }
    }
  }

  /**
   * Creates (truncates) the spool file at spoolPath and writes the WAV header, flushed, so
   * a full disk or an unwritable location shows up here and not at the first append.
   * Leaves nothing open on failure.
   */
  bool openSpoolFileLocked_(int rate) {
    // An offline buffer may map the file that was recorded to this path before: unlink it so
    // this recording gets a new inode and the buffer keeps the old one.
    if (pa_prepare_path_for_overwrite(spoolPath) == PaPrepareResult::Refused) return false;
    spoolFile.open(spoolPath, std::ios::binary | std::ios::in | std::ios::out | std::ios::trunc);
    if (!spoolFile) return false;
    pa_writeWavHeaderToStream(spoolFile, rate, 32, 3, 0); // always F32
    spoolFile.flush();
    if (!spoolFile) {
      spoolFile.close();
      spoolFile.clear();
      // Nothing usable was written: do not leave an empty or partial file at the path.
      std::remove(spoolPath.c_str());
      return false;
    }
    return true;
  }

  /**
   * Activate a spool on a live buffer that was created without one.
   * Must be called while still in RECORDING state and when no spool is active.
   *
   * @param path     Output WAV file path.
   * @param isFloat  true = WAV FLOAT, false = WAV PCM S16LE.
   * @param temporary  If true, the spool file is deleted on release().
   */
  void enableSpool(const std::string &path, bool temporary = false) {
    if (state != RECORDING) return;
    if (hasActiveSpool) return;

    std::lock_guard<std::mutex> writeLock(spoolWriteMutex);
    spoolPath = path;
    isTemporarySpool = temporary;
    if (!openSpoolFileLocked_(sampleRate)) {
      spoolPath.clear();
      isTemporarySpool = false;
      return;
    }
    // The spool starts with the next sample, not with the session's first one.
    spoolBaseSample = totalSamplesWritten.load();
    spoolSamplesWritten = 0;
    hasActiveSpool = true;
    openSpoolReader();
  }

  /** Caps the spool (0 = keep all). Call before the first append. */
  void setSpoolMaxSeconds(double seconds) { spoolMaxSeconds = seconds > 0 ? seconds : 0; }

  /**
   * The oldest sample a read can still get: from the ring, or from the spool behind it. A
   * spool that failed stopped taking samples, so what lies behind the ring is not retained
   * (the spool ends before the ring's start, and a read across the gap would skip samples).
   */
  int64_t oldestRetainedPos() const {
    const int64_t written = totalSamplesWritten.load();
    const int64_t ringOldest = written > windowCapacity ? written - windowCapacity : 0;
    if (!hasActiveSpool || spoolFailed) return ringOldest;
    return std::min(ringOldest, spoolBaseSample.load());
  }

  /** Open the spool file for reading (cursor slow path). */
  void openSpoolReader() {
    std::lock_guard<std::mutex> lock(spoolReadMutex);
    if (spoolReadFileOpen) return;
    if (spoolPath.empty()) return;
    spoolReadFile.open(spoolPath, std::ios::binary);
    spoolReadFileOpen = spoolReadFile.is_open();
  }

  /**
   * Copies up to [maxCount] spool samples from absolute position *pos into dest. A position
   * the spool no longer holds (a capped spool dropped it) moves *pos to the spool's oldest
   * sample first. Returns the samples copied (0 at the end or on a read failure).
   * Thread-safe against appends and trims.
   */
  int readSpoolInto(int64_t *pos, float *dest, int maxCount) {
    if (!pos || !dest || maxCount <= 0) return 0;
    std::lock_guard<std::mutex> lock(spoolReadMutex);
    if (!spoolReadFileOpen) {
      // Retry open — file may have been created after construction
      if (!spoolPath.empty()) {
        spoolReadFile.open(spoolPath, std::ios::binary);
        spoolReadFileOpen = spoolReadFile.is_open();
      }
      if (!spoolReadFileOpen) return 0;
    }
    const int64_t base = spoolBaseSample.load();
    if (*pos < base) *pos = base;

    const int64_t WAV_HEADER_SIZE = 44;
    const int BYTES_PER_SAMPLE = 4;
    spoolReadFile.clear(); // clear any eof/fail bits
    spoolReadFile.seekg(0, std::ios::end);
    if (!spoolReadFile) return 0;

    std::streamoff fileSize = spoolReadFile.tellg();
    if (fileSize < WAV_HEADER_SIZE) return 0;

    int64_t availableSamplesOnDisk =
        (static_cast<int64_t>(fileSize) - WAV_HEADER_SIZE) / BYTES_PER_SAMPLE;
    int64_t committedEnd = base + std::min(spoolSamplesWritten.load(), availableSamplesOnDisk);

    // Clamp to samples that are both logically written and actually readable on disk.
    int64_t safeEnd = std::min(*pos + (int64_t)maxCount, committedEnd);
    int safeCount = (int)std::max((int64_t)0, safeEnd - *pos);
    if (safeCount <= 0) return 0;

    int64_t byteOffset = WAV_HEADER_SIZE + (*pos - base) * BYTES_PER_SAMPLE;

    spoolReadFile.clear(); // clear any eof/fail bits
    spoolReadFile.seekg(byteOffset, std::ios::beg);
    if (!spoolReadFile) return 0;

    spoolReadFile.read(reinterpret_cast<char*>(dest), safeCount * BYTES_PER_SAMPLE);
    return (int)(spoolReadFile.gcount() / BYTES_PER_SAMPLE);
  }

  /**
   * Capped spool: once more than 1.25 x the cap is on disk, rewrites the file with the
   * newest cap seconds (a temporary file renamed over it, so a reader never sees half a
   * file). Caller holds spoolWriteMutex.
   */
  void trimSpoolIfOverCapLocked_() {
    if (spoolMaxSeconds <= 0 || !hasActiveSpool || spoolFailed || !spoolFile.is_open()) return;
    const int64_t cap =
        std::max<int64_t>(1, (int64_t)std::ceil(spoolMaxSeconds * (double)sampleRate));
    const int64_t slack = std::max<int64_t>(1, cap / 4);
    const int64_t count = spoolSamplesWritten.load();
    if (count <= cap + slack) return;
    const int64_t drop = count - cap;
    spoolFile.flush();
    if (!spoolFile) return;

    const std::string tmp = spoolPath + ".trim";
    bool ok = false;
    {
      std::ifstream in(spoolPath, std::ios::binary);
      std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
      if (in && out) {
        pa_writeWavHeaderToStream(out, sampleRate, 32, 3, 0);
        in.seekg(44 + drop * 4, std::ios::beg);
        std::vector<char> buf(256 * 1024);
        int64_t left = cap * 4;
        while (left > 0 && in) {
          const std::streamsize want =
              (std::streamsize)std::min<int64_t>(left, (int64_t)buf.size());
          in.read(buf.data(), want);
          const std::streamsize got = in.gcount();
          if (got <= 0) break;
          out.write(buf.data(), got);
          left -= got;
        }
        out.flush();
        ok = left == 0 && (bool)out;
      }
    }
    if (!ok) {
      std::remove(tmp.c_str());
      return;
    }
    std::lock_guard<std::mutex> lock(spoolReadMutex);
    if (std::rename(tmp.c_str(), spoolPath.c_str()) != 0) {
      std::remove(tmp.c_str());
      return;
    }
    spoolFile.close();
    spoolFile.clear();
    spoolFile.open(spoolPath, std::ios::binary | std::ios::in | std::ios::out);
    spoolFile.seekp(0, std::ios::end);
    const bool reopened = spoolFile.is_open() && (bool)spoolFile;
    if (spoolReadFile.is_open()) spoolReadFile.close();
    spoolReadFile.open(spoolPath, std::ios::binary);
    spoolReadFileOpen = spoolReadFile.is_open();
    spoolBaseSample += drop;
    spoolSamplesWritten = cap;
    if (!reopened) {
      // The trimmed file is in place but cannot be appended to: stop writing, and seal its
      // header (the temporary file carried a zero size) so what it holds stays a valid WAV.
      spoolFailed = true;
      if (spoolFile.is_open()) spoolFile.close();
      spoolFile.clear();
      writeSpoolHeaderSizes_(sealedDataSize_(cap));
    }
  }

  int64_t numSamples() const {
    const int64_t written = totalSamplesWritten.load();
    if (state == FINISHED) return written;
    return std::min(written, (int64_t)windowCapacity);
  }

  /** Retained length in microseconds, from the frames (int64: no overflow for long sessions). */
  int64_t durationUs() const {
    return sampleRate > 0 ? numSamples() * int64_t{1000000} / sampleRate : 0;
  }

#ifdef __OBJC__
  NSDictionary *toDict() {
    return @{
      @"bufferId": [NSString stringWithUTF8String:bufferId.c_str()],
      @"kind": @"livePcmBuffer",
      @"state": (state == RECORDING) ? @"recording" : @"finished",
      @"sampleRate": @(sampleRate),
      @"channelCount": @(channelCount),
      @"numSamples": @((double)numSamples()),
      @"durationUs": @((double)durationUs()),
      @"totalSamplesWritten": @((double)totalSamplesWritten.load()),
      @"ringEvictedSamples": @((double)totalSamplesDropped),
      @"hasActiveSpool": @(hasActiveSpool.load()),
      @"spoolFailed": @(spoolFailed.load())
    };
  }
#endif

  /**
   * `backpressure`: wait until the slowest cursor leaves room for the append in the ring (a
   * producer that must not outrun its readers, e.g. a file ingest with backpressure 'block').
   * Without cursors there is no wait. An append longer than the ring goes in ring-sized parts,
   * each waiting for its room (one part at once could never fit behind a reader). `abort`
   * (optional) ends the wait: what was not yet written is dropped and CANCELLED returned, so a
   * cancelled producer never hangs behind a reader that stopped. `written` (optional) gets the
   * samples this call appended at the buffer's rate, also when it ends early (a part of a long
   * append went in before the abort, the finalize or the release).
   */
  AppendResult tryAppendSamples(const float *data, size_t count, int inputRate,
                                PaLiveAppendOrigin origin,
                                bool backpressure = false,
                                const std::atomic<bool> *abort = nullptr,
                                size_t *written = nullptr) {
    if (written) *written = 0;
    // A released (or moved) id takes no more samples, whoever still holds the entry.
    if (state != RECORDING || unregistered_) return AppendResult::BUFFER_FINALIZED;
    std::vector<float> resampled;
    const float *toAppend = data;
    size_t appendCount = count;
    // Skip resample when ingress SR already matches live (C #6 policy).
    // Perf keep: docs/internal/audiobuffer/performance/audiobuffer-perf-plan.md (C #6).
    if (inputRate != sampleRate) {
      resampled = pa_resampleLinear(data, count, inputRate, sampleRate);
      toAppend = resampled.data();
      appendCount = resampled.size();
    }

    if (backpressure && appendCount > (size_t)windowCapacity) {
      size_t total = 0;
      for (size_t off = 0; off < appendCount; off += (size_t)windowCapacity) {
        const size_t n = std::min((size_t)windowCapacity, appendCount - off);
        size_t partWritten = 0;
        const AppendResult part =
            tryAppendSamples(toAppend + off, n, sampleRate, origin, true, abort, &partWritten);
        total += partWritten;
        if (written) *written = total;
        if (part != AppendResult::APPENDED) return part;
      }
      return AppendResult::APPENDED;
    }

    // Backpressure: wait until the slowest cursor has room for this append in the ring, then
    // check again and write under backpressureProducerMutex_: two backpressured producers that
    // both saw room would otherwise both write and overrun the slowest reader. The wait itself
    // holds no producer lock, so a producer waiting for room never blocks another one's cancel.
    std::unique_lock<std::mutex> producerLock(backpressureProducerMutex_, std::defer_lock);
    if (backpressure) {
      for (;;) {
        {
          std::unique_lock<std::mutex> bpLock(backpressureMutex);
          while (state == RECORDING && !unregistered_) {
            if (abort && abort->load()) return AppendResult::CANCELLED;
            if (hasBackpressureRoom_(appendCount)) break;
            // A cursor read notifies this condition variable; the 20 ms timeout bounds how
            // long the events that do not (the caller's cancel flag is a plain atomic, a
            // finalize or release changes state) take to be seen.
            backpressureCV.wait_for(bpLock, std::chrono::milliseconds(20));
          }
          if (state != RECORDING || unregistered_) return AppendResult::BUFFER_FINALIZED;
        }
        producerLock.lock();
        if (hasBackpressureRoom_(appendCount)) break;
        producerLock.unlock();
      }
    }

    // The spool lock is held across the ring write and the spool write, and the state is
    // read again under it: finalize_() seals the file and publishes FINISHED under this
    // mutex, so an append that lost the race to it writes to neither the ring nor the file
    // (a ring sample the sealed spool lacks would make a move read an incomplete session).
    {
      std::lock_guard<std::mutex> writeLock(spoolWriteMutex);
      if (state != RECORDING) return AppendResult::BUFFER_FINALIZED;
      // The spool first, the ring (and so the published sample count) second: whoever reads
      // totalSamplesWritten finds every sample below it already counted in the spool, so a
      // reader that goes to the spool for a sample the ring has evicted never misses it.
      if (hasActiveSpool && spoolFile.is_open() && !spoolFailed) {
        spoolFile.write(reinterpret_cast<const char*>(toAppend), appendCount * 4);
        // The readers see the file through their own handle: push the bytes out before they
        // are counted, so a counted sample is always on disk.
        if (spoolFile) spoolFile.flush();
        if (!spoolFile) {
          // Stop counting and writing: the file keeps its last good samples. The recording
          // goes on in the ring; info.spoolFailed tells the caller. The header is sealed with
          // the last good count now, so a file the caller keeps is a valid WAV of what it holds.
          spoolFailed = true;
          sealSpoolFileLocked_();
        } else {
          spoolSamplesWritten += (int64_t)appendCount;
          trimSpoolIfOverCapLocked_();
        }
      }
      {
        std::lock_guard<std::mutex> lock(ringMutex);
        writeRingContiguous(toAppend, (int)appendCount);
        const int64_t prevTotal = totalSamplesWritten.load();
        totalSamplesWritten.store(prevTotal + (int64_t)appendCount);
        if (prevTotal >= windowCapacity) {
          totalSamplesDropped += (int64_t)appendCount;
        } else {
          int64_t overflow = (prevTotal + (int64_t)appendCount) - windowCapacity;
          if (overflow > 0) totalSamplesDropped += overflow;
        }
      }
    }

    producerLock = std::unique_lock<std::mutex>();  // unlock before listeners run
    if (written) *written = appendCount;
    dispatchFramesAppended(appendCount, origin);

    // Notify native pipeline listeners (immediate, no throttling)
    notifyAppendListeners();
    seg_engine_on_audio_append(bufferId, toAppend, appendCount, sampleRate,
                               totalSamplesWritten.load());
    return AppendResult::APPENDED;
  }

  /**
   * True when appending `appendCount` (at most the ring) samples evicts nothing a cursor has
   * still to read from the ring. A cursor counts from where its next read starts (never before
   * the oldest sample kept).
   */
  bool hasBackpressureRoom_(size_t appendCount) {
    std::lock_guard<std::mutex> cLock(cursorMutex);
    if (cursors.empty()) return true;
    const int64_t oldest = oldestRetainedPos();
    int64_t slowest = INT64_MAX;
    for (auto &kv : cursors) {
      slowest = std::min(slowest, std::max(kv.second.absoluteReadPos, oldest));
    }
    return totalSamplesWritten.load() - slowest + (int64_t)appendCount <= windowCapacity;
  }

  void appendSamples(const float *data, size_t count, int inputRate,
                     PaLiveAppendOrigin origin,
                     bool backpressure = false) {
    auto result = tryAppendSamples(data, count, inputRate, origin, backpressure);
    if (result != AppendResult::APPENDED) {
      throw std::runtime_error("Cannot append to finalized LiveBuffer");
    }
  }

  /** Called after cursor advancement to wake blocked producers. */
  void notifyCursorAdvanced() {
    backpressureCV.notify_all();
  }

  void mergePendingOrigin(const PaLiveAppendOrigin &origin) {
    if (pendingIsMixed) {
      return;
    }
    if (!pendingHasOrigin) {
      pendingOrigin = origin;
      pendingHasOrigin = true;
      return;
    }
    if (pendingOrigin == origin) {
      return;
    }
    pendingIsMixed = true;
    pendingHasOrigin = false;
  }

  PaLiveFramesAppendedPayload buildPendingPayloadLocked() {
    if (pendingIsMixed) {
      return PaLiveFramesAppendedPayload::mixed(pendingFrames, totalSamplesWritten);
    }
    if (!pendingHasOrigin) {
      return PaLiveFramesAppendedPayload::mixed(pendingFrames, totalSamplesWritten);
    }
    return PaLiveFramesAppendedPayload::fromOrigin(
      pendingOrigin,
      pendingFrames,
      totalSamplesWritten
    );
  }

  void resetPendingAppendStateLocked() {
    pendingFrames = 0;
    pendingHasOrigin = false;
    pendingIsMixed = false;
  }

  void dispatchFramesAppended(size_t appendedCount, PaLiveAppendOrigin origin) {
    if (pa_live_append_event_from_caller) return;
    if (!appendEventsEnabled || !onFramesAppended) return;

    PaLiveFramesAppendedPayload payload;
    bool shouldEmit = false;

    {
      std::lock_guard<std::mutex> lock(appendEventMutex);
      pendingFrames += (int)appendedCount;
      mergePendingOrigin(origin);

      uint64_t nowMs = pa_now_ms();
      bool intervalReached = appendEventMinIntervalMs <= 0 ||
                             lastAppendEventAtMs == 0 ||
                             (nowMs - lastAppendEventAtMs) >= (uint64_t)appendEventMinIntervalMs;

      if (intervalReached && pendingFrames > 0) {
        payload = buildPendingPayloadLocked();
        resetPendingAppendStateLocked();
        lastAppendEventAtMs = nowMs;
        shouldEmit = true;
      }
    }

    if (shouldEmit && onFramesAppended) {
      onFramesAppended(payload);
    }
  }

  void flushPendingFramesAppended() {
    if (!appendEventsEnabled || !onFramesAppended) return;

    PaLiveFramesAppendedPayload payload;
    bool shouldEmit = false;

    {
      std::lock_guard<std::mutex> lock(appendEventMutex);
      if (pendingFrames <= 0) return;

      payload = buildPendingPayloadLocked();
      resetPendingAppendStateLocked();
      lastAppendEventAtMs = pa_now_ms();
      shouldEmit = true;
    }

    if (shouldEmit) {
      onFramesAppended(payload);
    }
  }

  void finalize_() {
    {
      // FINISHED is published only once the spool header is written and the file closed (both
      // under spoolWriteMutex): whoever sees FINISHED, and takes the mutex, finds a sealed file.
      std::lock_guard<std::mutex> writeLock(spoolWriteMutex);
      if (state == FINISHED) return;
      sealSpoolFileLocked_();
      state = FINISHED;
    }

    flushPendingFramesAppended();

    // Wake any blocked producers (backpressure)
    notifyCursorAdvanced();

    // Wake pipeline workers so they detect the FINISHED state immediately
    notifyAppendListeners();

    seg_engine_on_buffer_finalized(bufferId);
  }

  /** Writes the WAV sizes into the spool header and closes it. */
  void finalizeSpoolFile_() {
    std::lock_guard<std::mutex> writeLock(spoolWriteMutex);
    sealSpoolFileLocked_();
  }

  /**
   * Closes the spool and writes the WAV sizes into its header. Also after a failed write: the
   * header then carries the last good byte count (`spoolSamplesWritten` only counts samples
   * that were written), so the file is a valid WAV of what it holds. Caller holds
   * spoolWriteMutex.
   */
  void sealSpoolFileLocked_() {
    if (!hasActiveSpool || !spoolFile.is_open()) return;
    spoolFile.flush();
    if (!spoolFile) spoolFailed = true;
    spoolFile.close();
    if (!spoolFile) spoolFailed = true;
    if (!writeSpoolHeaderSizes_(sealedDataSize_(spoolSamplesWritten.load()))) spoolFailed = true;
  }

  /**
   * The data size the header may claim for `samples` counted samples: never more than the file
   * holds past its 44-byte header (a failed write can leave less than was counted, and a header
   * that claims bytes the file lacks makes readers reject or overrun it). Read from the file after
   * it is closed, whole samples only.
   */
  int64_t sealedDataSize_(int64_t samples) const {
    int64_t size = samples * 4;
    struct stat st {};
    if (::stat(spoolPath.c_str(), &st) == 0) {
      const int64_t onDisk = std::max<int64_t>(0, (int64_t)st.st_size - 44);
      size = std::min(size, onDisk & ~int64_t{3});
    }
    return size;
  }

  /**
   * Writes the RIFF and data sizes into the spool header through a stream of its own: the
   * recording's stream may be in a failed state with unwritten bytes buffered.
   */
  bool writeSpoolHeaderSizes_(int64_t dataSize) {
    std::fstream header(spoolPath, std::ios::binary | std::ios::in | std::ios::out);
    if (!header) return false;
    const uint32_t riffSize = (uint32_t)(44 + dataSize - 8);
    header.seekp(4, std::ios::beg);
    header.write(reinterpret_cast<const char*>(&riffSize), 4);
    const uint32_t dataSz = (uint32_t)dataSize;
    header.seekp(40, std::ios::beg);
    header.write(reinterpret_cast<const char*>(&dataSz), 4);
    header.flush();
    return (bool)header;
  }

  void releaseStorage_() {
    if (released_.exchange(true)) return;
    {
      // Under cursorMutex so a cursor request either finishes before the storage goes or
      // sees released_ and is refused.
      std::lock_guard<std::mutex> cLock(cursorMutex);
      cursors.clear();
    }
    {
      std::lock_guard<std::mutex> writeLock(spoolWriteMutex);
      if (spoolFile.is_open()) spoolFile.close();
    }
    {
      std::lock_guard<std::mutex> lock(spoolReadMutex);
      if (spoolReadFile.is_open()) spoolReadFile.close();
      spoolReadFileOpen = false;
    }
    if (isTemporarySpool && !spoolPath.empty()) {
      std::remove(spoolPath.c_str());
    }
    seg_engine_on_buffer_released(bufferId);
  }

  std::vector<float> snapshotRing() {
    std::lock_guard<std::mutex> lock(ringMutex);
    int used = (int)std::min(totalSamplesWritten.load(), (int64_t)windowCapacity);
    if (used == 0) return {};
    std::vector<float> out(used);
    if (totalSamplesWritten <= windowCapacity) {
      readRingContiguous(0, out.data(), used);
    } else {
      // Oldest sample is at writePos after wrap.
      readRingContiguous(writePos, out.data(), used);
    }
    return out;
  }

  /** Caller must hold ringMutex. */
  int copySamplesSliceIntoLocked(int startFrame, int frameCount, float *dest, int maxSamples) {
    if (!dest || maxSamples <= 0 || frameCount <= 0) return 0;
    int used = (int)std::min(totalSamplesWritten.load(), (int64_t)windowCapacity);
    if (startFrame >= used) return 0;
    int actualCount = std::min(frameCount, used - startFrame);
    actualCount = std::min(actualCount, maxSamples);
    if (actualCount <= 0) return 0;
    int ringStart =
        (totalSamplesWritten <= windowCapacity) ? startFrame : (writePos + startFrame) % windowCapacity;
    readRingContiguous(ringStart, dest, actualCount);
    return actualCount;
  }

  /** Non-advancing ring peek into caller dest; same clamp math as getSamplesSlice. */
  int copySamplesSliceInto(int startFrame, int frameCount, float *dest, int maxSamples) {
    if (!dest || maxSamples <= 0 || frameCount <= 0) return 0;
    std::lock_guard<std::mutex> lock(ringMutex);
    return copySamplesSliceIntoLocked(startFrame, frameCount, dest, maxSamples);
  }

  std::vector<float> getSamplesSlice(int startFrame, int frameCount) {
    if (frameCount <= 0) return {};
    std::lock_guard<std::mutex> lock(ringMutex);
    std::vector<float> out((size_t)frameCount);
    int n = copySamplesSliceIntoLocked(startFrame, frameCount, out.data(), frameCount);
    out.resize((size_t)n);
    return out;
  }

  /** A new cursor, or -1 when the buffer was moved into an offline buffer or released. */
  int createCursorHandle() {
    return createCursorHandleIf([this] { return !(moved_ || released_); });
  }

  /**
   * A new cursor when `admit()` (run under cursorMutex) returns true, else -1. `admit` checks
   * moved_ / released_ itself and may take g_pa_mutex: cursorMutex -> g_pa_mutex is the order
   * of the move commit (commitIfNoCursors), so a move cannot interleave with the check and the
   * cursor (pa_open_live_cursor in common/BufAccess.cpp). Never call it holding g_pa_mutex.
   */
  template <typename F>
  int createCursorHandleIf(F &&admit) {
    std::lock_guard<std::mutex> cLock(cursorMutex);
    if (!admit()) return -1;
    int id = nextCursorId++;
    // The oldest sample still held: the spool's first one (all of a session spool, the
    // newest seconds of a capped one) or the ring's oldest.
    cursors[id] = { id, oldestRetainedPos() };
    return id;
  }

  /**
   * Runs `commit` while no cursor can be created or closed; returns false, without running
   * it, when a cursor is open. Keeps a check for "no cursors" true until the commit is done.
   * The move's commit takes g_pa_mutex inside: the lock order cursorMutex -> g_pa_mutex is
   * shared with createCursorHandleIf.
   */
  template <typename F>
  bool commitIfNoCursors(F &&commit) {
    std::lock_guard<std::mutex> cLock(cursorMutex);
    if (!cursors.empty()) return false;
    commit();
    return true;
  }

  /**
   * One atomic look at a cursor: -1 when the buffer was moved or released or the cursor is
   * unknown (gone), 1 when the recording is FINISHED and the cursor has read all of it,
   * 0 otherwise. FINISHED and "read all" never revert, so 1 is final.
   */
  int cursorAtEnd(int cursorId) {
    std::lock_guard<std::mutex> cLock(cursorMutex);
    if (moved_ || released_) return -1;
    auto it = cursors.find(cursorId);
    if (it == cursors.end()) return -1;
    if (state != FINISHED) return 0;
    const int64_t readPos = std::max(it->second.absoluteReadPos, oldestRetainedPos());
    return readPos >= totalSamplesWritten ? 1 : 0;
  }

  int activeCursorCount() {
    std::lock_guard<std::mutex> cLock(cursorMutex);
    return (int)cursors.size();
  }

  /**
   * One read of a cursor (cursorMutex held): from the spool while the cursor is behind the
   * ring and a spool holds it, else from the ring. The ring-or-spool decision uses the sample
   * count read before the ring lock, and the producer can overrun the reader in between: the
   * ring path re-checks under the ring lock and, when what it was going to read is gone from
   * the ring, hands back to the spool (retry) instead of skipping samples the spool still has.
   * Returns the samples copied into dest (0 at the end); throws AUDIO_CURSOR_LAG_EXCEEDED when
   * the retained data no longer holds the cursor's next sample. advanceTo gets the new read
   * position (unchanged when nothing was copied and nothing moved).
   */
  int readCursorLocked_(int64_t startPos, float *dest, int maxSamples, int64_t *advanceTo) {
    for (;;) {
      // Samples nobody holds any more (behind the ring and a capped spool) are gone:
      // go on from the oldest one kept.
      const int64_t readPos = std::max(startPos, oldestRetainedPos());
      const int64_t written = totalSamplesWritten;
      const int64_t oldestInRing = (written > windowCapacity) ? written - windowCapacity : 0;

      if (readPos < oldestInRing && hasActiveSpool) {
        // Slow path: cursor is behind ring - read from spool (no ring lock). The producer
        // counts a sample in the spool before it publishes it, so `written` is covered.
        int64_t pos = readPos;
        const int want =
            (int)std::min<int64_t>(maxSamples, std::max<int64_t>(0, written - readPos));
        const int n = want > 0 ? readSpoolInto(&pos, dest, want) : 0;
        if (n > 0) {
          *advanceTo = pos + (int64_t)n;
          return n;
        }
        if (pos > readPos) {
          // A trim moved the spool on meanwhile: the next call reads from there.
          *advanceTo = pos;
          return 0;
        }
        if (want > 0) {
          throw SoCodedError("AUDIO_CURSOR_LAG_EXCEEDED",
                             "Cursor has fallen behind retained data");
        }
        return 0;
      }

      // Within the ring (or snapped forward to it): read from RAM under the ring lock
      std::lock_guard<std::mutex> lock(ringMutex);
      const int64_t oldestInRingLocked =
          (totalSamplesWritten > windowCapacity) ? totalSamplesWritten - windowCapacity : 0;
      if (readPos < oldestInRingLocked && hasActiveSpool) {
        startPos = readPos;  // overrun since the decision: the spool still has these samples
        continue;
      }
      const int64_t rp = std::max(readPos, oldestInRingLocked);
      const int available = (int)std::max((int64_t)0, totalSamplesWritten - rp);
      if (available == 0) return 0;
      const int count = std::min(maxSamples, available);
      readRingContiguous((int)(rp % windowCapacity), dest, count);
      *advanceTo = rp + count;
      return count;
    }
  }

  /** Copy up to maxSamples into dest and advance cursor; returns samples written. */
  int drainCursorInto(int cursorId, float *dest, int maxSamples) {
    if (!dest || maxSamples <= 0) return 0;
    int copied = 0;
    {
      std::lock_guard<std::mutex> cLock(cursorMutex);
      auto it = cursors.find(cursorId);
      if (it == cursors.end()) return 0;
      int64_t next = it->second.absoluteReadPos;
      copied = readCursorLocked_(it->second.absoluteReadPos, dest, maxSamples, &next);
      if (copied > 0 || next > it->second.absoluteReadPos) it->second.absoluteReadPos = next;
    } // release cursorMutex

    if (copied > 0) {
      notifyCursorAdvanced();
    }
    return copied;
  }

  std::vector<float> drainCursor(int cursorId, int maxSamples) {
    if (maxSamples <= 0) return {};
    std::vector<float> result((size_t)maxSamples);
    int n = drainCursorInto(cursorId, result.data(), maxSamples);
    result.resize((size_t)n);
    return result;
  }

  std::vector<float> peekCursor(int cursorId, int maxSamples) {
    if (maxSamples <= 0) return {};
    std::lock_guard<std::mutex> cLock(cursorMutex);
    auto it = cursors.find(cursorId);
    if (it == cursors.end()) return {};
    const int64_t pending = totalSamplesWritten -
                            std::max(it->second.absoluteReadPos, oldestRetainedPos());
    if (pending <= 0) return {};
    std::vector<float> out((size_t)std::min<int64_t>(maxSamples, pending));
    int64_t next = it->second.absoluteReadPos;
    const int n =
        readCursorLocked_(it->second.absoluteReadPos, out.data(), (int)out.size(), &next);
    out.resize((size_t)n);
    return out;
  }

  void releaseCursor(int cursorId) {
    {
      std::lock_guard<std::mutex> cLock(cursorMutex);
      cursors.erase(cursorId);
    }
    // A reader less (or one moved on) can make room for a producer waiting on backpressure.
    notifyCursorAdvanced();
  }

  void seekCursor(int cursorId, int64_t absolutePos) {
    {
      std::lock_guard<std::mutex> cLock(cursorMutex);
      auto it = cursors.find(cursorId);
      if (it != cursors.end()) {
        it->second.absoluteReadPos = absolutePos;
      }
    }
    notifyCursorAdvanced();
  }

  int64_t oldestAvailablePos() {
    return (totalSamplesWritten > windowCapacity) ? totalSamplesWritten - windowCapacity : 0;
  }

  void release() {
    if (released_) return;
    if (state == RECORDING) finalize_();
    flushPendingFramesAppended();
    releaseStorage_();
  }

  // pa_release_buffer frees an entry only when the registry held the last reference.
  // When another holder (a view, an ingest worker) outlives the id, the last one frees
  // the storage here: the spool is closed as a valid WAV and a temporary spool deleted.
  // No events: the buffer was already released.
  ~PaLiveEntry() {
    if (released_) return;
    if (state == RECORDING) {
      state = FINISHED;
      finalizeSpoolFile_();
    }
    releaseStorage_();
  }

  void detachSpoolForTransfer() {
    {
      std::lock_guard<std::mutex> writeLock(spoolWriteMutex);
      if (spoolFile.is_open()) {
        spoolFile.close();
      }
      hasActiveSpool = false;
    }
    {
      std::lock_guard<std::mutex> lock(spoolReadMutex);
      if (spoolReadFile.is_open()) {
        spoolReadFile.close();
      }
      spoolReadFileOpen = false;
    }
    isTemporarySpool = false;
  }
};
