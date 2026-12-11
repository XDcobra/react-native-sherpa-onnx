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

/** State a role needs. For offline text: Recording = still empty, Finished = populated. */
enum class Need : uint8_t { Any, Recording, Finished };

/** Expected audio format; 0 accepts any. */
struct AudioExpect {
  int sampleRate = 0;
  int channels = 0;
};

// pa_classify_live (lookup + moved in one g_pa_mutex section) is declared in AudioRegistry.h.

/**
 * The checks of one buffer. Each returns None with `*out` set, or why it failed; `*out` is set
 * whenever the id resolved (also when a later check failed, so a caller can describe it).
 * A missing id is KindMismatch when another registry (or the other family of the same kind)
 * holds it, else NotFound.
 */
BufFail buf_check_live_audio(const std::string &id, Need need, AudioExpect expect,
                             std::shared_ptr<PaLiveEntry> *out);
BufFail buf_check_offline_audio(const std::string &id, AudioExpect expect,
                                std::shared_ptr<PaOfflineEntry> *out);
BufFail buf_check_live_text(const std::string &id, Need need, std::shared_ptr<TxtLiveEntry> *out);
/** Populated state read under populateMutex; a failed requirement is NotRecording. */
BufFail buf_check_offline_text(const std::string &id, bool mustBePopulated, bool mustBeEmpty,
                               std::shared_ptr<TxtOfflineEntry> *out);
BufFail buf_check_live_seg(const std::string &id, Need need, std::shared_ptr<SegLiveEntry> *out);
BufFail buf_check_offline_seg(const std::string &id, std::shared_ptr<SegOfflineEntry> *out);

/**
 * buf_check_live_audio and a new cursor, atomic against a move and a release before the
 * cursor: under the entry's cursorMutex the id is looked up again (g_pa_mutex), so the cursor
 * is made only on the entry the id still names. A release after that is a release mid-run.
 * On failure no cursor exists and `*cursorId` is -1.
 */
BufFail pa_open_live_cursor(const std::string &id, Need need, AudioExpect expect,
                            std::shared_ptr<PaLiveEntry> *out, int *cursorId);
/** Same for a live text buffer (segment cursor); a release before the cursor is NotFound. */
BufFail txt_open_live_cursor(const std::string &id, Need need, std::shared_ptr<TxtLiveEntry> *out,
                             int *cursorId);

// ---------------------------------------------------------------------------------------------
// Start validation: one spec per buffer, one code table per module.
// ---------------------------------------------------------------------------------------------

enum class BufKind : uint8_t { LiveAudio, OfflineAudio, LiveText, OfflineText, LiveSeg, OfflineSeg };
/** Only for the message (and later userInfo). */
enum class Role : uint8_t { In, Out, Aux };

/** The codes of one module (or of one role of a module while today's codes differ per role). */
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
  BufKind kind;
  Role role;
  Need need = Need::Any;
  /** Live and offline audio only. */
  AudioExpect expect{};
  /** Live audio and live text only: the lease holds a cursor for this buffer. */
  bool openCursor = false;
  /** An empty id skips the buffer (the lease slot stays empty). */
  bool optional = false;
  /**
   * Codes for this buffer instead of the module table. Only for keeping today's per-role codes
   * while starters migrate; the code rename drops it.
   */
  const StartCodes *codes = nullptr;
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
  BufKind kind(size_t i) const { return slots_[i].kind; }

  std::shared_ptr<PaLiveEntry> liveAudio(size_t i) const;
  std::shared_ptr<PaOfflineEntry> offlineAudio(size_t i) const;
  std::shared_ptr<TxtLiveEntry> liveText(size_t i) const;
  std::shared_ptr<TxtOfflineEntry> offlineText(size_t i) const;
  std::shared_ptr<SegLiveEntry> liveSeg(size_t i) const;
  std::shared_ptr<SegOfflineEntry> offlineSeg(size_t i) const;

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
    BufKind kind = BufKind::LiveAudio;
    int cursorId = -1;
  };
  template <typename T>
  std::shared_ptr<T> entryAs(size_t i, BufKind k) const {
    if (i >= count_ || slots_[i].kind != k) return nullptr;
    return std::static_pointer_cast<T>(slots_[i].entry);
  }

  std::array<Slot, kMaxSpecs> slots_{};
  size_t count_ = 0;
};

/**
 * Checks the buffers of a start in spec order (in-roles first) and opens the requested cursors.
 * Per buffer: not found / moved -> kind -> state -> sample rate -> channels; the first failure
 * is reported (with specIndex) and the lease is reset. On success `*lease` holds every buffer.
 * A required spec with an empty id is NotFound. A malformed spec (cursor on a kind without
 * cursors, a state need on offline audio or segments, more than kMaxSpecs) is Internal
 * (`PIPELINE_FAILED`). Success allocates nothing (no message, no code string).
 */
SoError buf_acquire_start(const StartCodes &codes, const BufSpec *specs, const std::string *ids,
                          size_t n, StartLease *lease);
