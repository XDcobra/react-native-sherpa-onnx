#pragma once

/**
 * Shared buffer access for pipeline starts (both platforms): one function per buffer kind
 * decides lookup, moved / released, kind, state, sample rate and channels, and one call checks
 * every buffer of a start and opens its cursors (buf_acquire_start).
 *
 * Locking: each kind reads its state its own way, inside these functions (live audio: atomic
 * state, cursor gate under cursorMutex; live text: atomic state; live segment: entry->lock;
 * offline text: populateMutex). No registry lock is held across another, and none is held
 * when a function returns, so a bridge never rejects a promise under a lock.
 *
 * Lock order of the cursor gate: cursorMutex -> g_pa_mutex, the order of the move commit
 * (PaResample.cpp, commitIfNoCursors). Taking cursorMutex while holding g_pa_mutex is
 * forbidden.
 */

#include "SoError.h"
#include "../audiobuffer/AudioRegistry.h"
#include "../segmentbuffer/SegmentRegistry.h"
#include "../textbuffer/TextRegistry.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace sherpaonnx::buf {

/** State a role needs. For offline text: Recording = still empty, Finished = populated. */
enum class Need : uint8_t { Any, Recording, Finished };

/** Expected audio format; 0 accepts any. */
struct AudioExpect {
  int sampleRate = 0;
  int channels = 0;
};

/** Invalid is only what StartLease::kind returns for an index out of range; never a spec kind. */
enum class BufKind : uint8_t {
  LiveAudio,
  OfflineAudio,
  LiveText,
  OfflineText,
  LiveSeg,
  OfflineSeg,
  Invalid
};
/** Only for the message and SoError::bufferRole (userInfo.bufferRole). */
enum class Role : uint8_t { In, Out, Aux };

}  // namespace sherpaonnx::buf

namespace sobuf = sherpaonnx::buf;

// pa_classify_live (lookup + moved in one g_pa_mutex section) is declared in AudioRegistry.h.

/**
 * The checks of one buffer. Each returns None with `*out` set, or why it failed; `*out` is set
 * whenever the id resolved (also when a later check failed, so a caller can describe it).
 * A missing id is KindMismatch when another registry (or the other family of the same kind)
 * holds it, else NotFound.
 */
BufFail buf_check_live_audio(const std::string &id, sobuf::Need need, sobuf::AudioExpect expect,
                             std::shared_ptr<PaLiveEntry> *out);
BufFail buf_check_offline_audio(const std::string &id, sobuf::AudioExpect expect,
                                std::shared_ptr<PaOfflineEntry> *out);
BufFail buf_check_live_text(const std::string &id, sobuf::Need need,
                            std::shared_ptr<TxtLiveEntry> *out);
/** Populated state read under populateMutex; a failed requirement is NotRecording. */
BufFail buf_check_offline_text(const std::string &id, bool mustBePopulated, bool mustBeEmpty,
                               std::shared_ptr<TxtOfflineEntry> *out);
BufFail buf_check_live_seg(const std::string &id, sobuf::Need need,
                           std::shared_ptr<SegLiveEntry> *out);
BufFail buf_check_offline_seg(const std::string &id, std::shared_ptr<SegOfflineEntry> *out);

/**
 * The `bufferKind` name (`liveAudio`, `offlineAudio`, ...) of the buffer `id` names when it is
 * not of the kind `expected` (the kind a KindMismatch reports); `expected`'s name when no other
 * registry holds the id.
 */
const char *so_actual_kind_name(const std::string &id, sobuf::BufKind expected);

/**
 * buf_check_live_audio and a new cursor, atomic against a move and a release before the
 * cursor: under the entry's cursorMutex the id is looked up again (g_pa_mutex), so the cursor
 * is made only on the entry the id still names. A release after that is a release mid-run.
 * On failure no cursor exists and `*cursorId` is -1.
 */
BufFail pa_open_live_cursor(const std::string &id, sobuf::Need need, sobuf::AudioExpect expect,
                            std::shared_ptr<PaLiveEntry> *out, int *cursorId);
/** Same for a live text buffer (segment cursor); a release before the cursor is NotFound. */
BufFail txt_open_live_cursor(const std::string &id, sobuf::Need need,
                             std::shared_ptr<TxtLiveEntry> *out,
                             int *cursorId);

// ---------------------------------------------------------------------------------------------
// Start validation: one spec per buffer, one code table per module.
// ---------------------------------------------------------------------------------------------

/**
 * The codes of one module: one code per condition, whatever buffer failed (the role travels in
 * the message and in SoError::bufferRole / bufferKind / bufferId).
 */
struct StartCodes {
  const char *notFound;
  const char *kindMismatch;
  const char *notRecording;
  const char *sampleRate;
  const char *channels;
};

/** `<P>_BUFFER_NOT_FOUND` etc. by compile-time literal concatenation (the X-17 rule). */
#define SO_START_CODES(P)                                                                   \
  StartCodes {                                                                              \
    P "_BUFFER_NOT_FOUND", P "_BUFFER_KIND_MISMATCH", P "_BUFFER_NOT_RECORDING",            \
        P "_SAMPLE_RATE_MISMATCH", P "_CHANNEL_COUNT_MISMATCH"                              \
  }

/** Every field set: a table never leaves a check without a code. */
constexpr bool so_start_codes_complete(const StartCodes &c) {
  return c.notFound && c.kindMismatch && c.notRecording && c.sampleRate && c.channels;
}

/** Code of a failure: the table's, except Moved (`AUDIO_BUFFER_INVALIDATED`) and Internal. */
const char *so_start_code(const StartCodes &codes, BufFail fail);

struct BufSpec {
  sobuf::BufKind kind;
  sobuf::Role role;
  sobuf::Need need = sobuf::Need::Any;
  /** Live and offline audio only. */
  sobuf::AudioExpect expect{};
  /** Live audio and live text only: the lease holds a cursor for this buffer. */
  bool openCursor = false;
  /** An empty id skips the buffer (the lease slot stays empty). */
  bool optional = false;
  /**
   * Audio only: the index of an earlier audio spec whose buffer's sample rate this buffer must
   * have (an output that follows its input's rate); -1 = none. Replaces expect.sampleRate.
   */
  int rateOf = -1;
  /**
   * Live audio only: a role that takes a live or an offline audio buffer. The id is classified
   * first; when it names an offline audio buffer the slot is acquired as offline audio (no
   * cursor, no state need), and StartLease::kind reports which one it became.
   */
  bool acceptOffline = false;
  /**
   * Where the reader starts, in microseconds; negative or NaN means no start position. Live
   * audio with a cursor: the cursor is moved to that sample, clamped to the retained window.
   * Offline audio: clamped to its length. StartLease::startSample reports the sample.
   */
  double startUs = -1.0;
};

/**
 * The buffers of a successful start: one slot per spec with the entry (keeps it alive) and its
 * cursor. Cursors the caller has not claimed are released when the lease is reset or
 * destroyed, so a start that fails after acquisition leaves no cursor behind (a later move
 * would fail with AUDIO_TRANSFER_CURSORS_ACTIVE). Movable (hand it to the worker), not copyable.
 */
class StartLease {
 public:
  static constexpr size_t kMaxSpecs = 16;

  StartLease() = default;
  ~StartLease() { reset(); }
  StartLease(const StartLease &) = delete;
  StartLease &operator=(const StartLease &) = delete;
  StartLease(StartLease &&other) noexcept;
  StartLease &operator=(StartLease &&other) noexcept;

  size_t size() const { return count_; }
  /** False for an optional spec given an empty id. */
  bool has(size_t i) const { return i < count_ && slots_[i].entry != nullptr; }
  /** The kind of slot i; BufKind::Invalid when i is out of range. */
  sobuf::BufKind kind(size_t i) const {
    return i < count_ ? slots_[i].kind : sobuf::BufKind::Invalid;
  }

  std::shared_ptr<PaLiveEntry> liveAudio(size_t i) const;
  std::shared_ptr<PaOfflineEntry> offlineAudio(size_t i) const;
  std::shared_ptr<TxtLiveEntry> liveText(size_t i) const;
  std::shared_ptr<TxtOfflineEntry> offlineText(size_t i) const;
  std::shared_ptr<SegLiveEntry> liveSeg(size_t i) const;
  std::shared_ptr<SegOfflineEntry> offlineSeg(size_t i) const;

  /** The start sample of slot i (BufSpec::startUs resolved), or -1 when none was asked. */
  int64_t startSample(size_t i) const { return i < count_ ? slots_[i].startSample : -1; }

  /** The cursor of slot i (-1 when none), still owned by the lease. */
  int cursor(size_t i) const { return i < count_ ? slots_[i].cursorId : -1; }
  /** Hands the cursor of slot i to the caller, who releases it from now on; -1 when none. */
  int claimCursor(size_t i);

  /** Releases unclaimed cursors and drops the entries. */
  void reset();

 private:
  friend SoError buf_acquire_start(const StartCodes &, const BufSpec *, const std::string *,
                                   size_t, StartLease *);
  struct Slot {
    std::shared_ptr<void> entry;
    sobuf::BufKind kind = sobuf::BufKind::LiveAudio;
    int cursorId = -1;
    int64_t startSample = -1;
  };
  template <typename T>
  std::shared_ptr<T> entryAs(size_t i, sobuf::BufKind k) const {
    if (i >= count_ || slots_[i].kind != k) return nullptr;
    return std::static_pointer_cast<T>(slots_[i].entry);
  }

  std::array<Slot, kMaxSpecs> slots_{};
  size_t count_ = 0;
};

/**
 * Precedence of a start, the same on both platforms: 1 arguments (empty ids), 2 instance,
 * 3 buffers (this function), 4 busy, 5 engine or stream creation, 6 worker start. A bridge
 * therefore keeps its own empty-id argument checks AHEAD of buf_acquire_start: the shared
 * `NotFound` for a required empty id would otherwise replace a platform's argument code (the
 * iOS `*_INVALID_ARGUMENT` codes) without anyone noticing. Only an optional spec may pass an
 * empty id on.
 */
/**
 * Checks the buffers of a start in spec order (in-roles first) and opens the requested cursors.
 * Per buffer: not found / moved -> kind -> state -> sample rate -> channels; the first failure
 * is reported (with specIndex) and the lease is reset. On success `*lease` holds every buffer.
 * A required spec with an empty id is NotFound. A malformed spec (cursor on a kind without
 * cursors, a state need on offline audio or segments, acceptOffline off live audio, a start
 * position without a live cursor or an offline buffer, a rateOf that names no earlier audio
 * spec, more than kMaxSpecs) is Internal (`PIPELINE_FAILED`). Success allocates nothing (no message, no code string).
 */
SoError buf_acquire_start(const StartCodes &codes, const BufSpec *specs, const std::string *ids,
                          size_t n, StartLease *lease);
