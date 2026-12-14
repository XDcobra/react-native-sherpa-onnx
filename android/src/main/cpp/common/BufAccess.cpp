#include "BufAccess.h"

#include <algorithm>
#include <limits>
#include <mutex>
#include <utility>

using namespace sherpaonnx::buf;

namespace {

constexpr const char *kSpecErrorCode = "PIPELINE_FAILED";

// The kind of the buffer `id` names when it is in a registry other than `self` (or the other
// family of the same kind), else BufKind::Invalid. Each registry lock is taken on its own; runs on
// the failure path only.
BufKind OtherKindOf(const std::string &id, BufKind self) {
  if (id.empty()) return BufKind::Invalid;
  {
    std::lock_guard<std::mutex> lock(g_pa_mutex);
    if (self != BufKind::LiveAudio && g_pa_live.count(id) > 0) return BufKind::LiveAudio;
    if (self != BufKind::OfflineAudio && g_pa_offline.count(id) > 0) return BufKind::OfflineAudio;
  }
  {
    std::lock_guard<std::mutex> lock(g_txt_mutex);
    if (self != BufKind::LiveText && g_txt_live.count(id) > 0) return BufKind::LiveText;
    if (self != BufKind::OfflineText && g_txt_offline.count(id) > 0) return BufKind::OfflineText;
  }
  {
    std::lock_guard<std::mutex> lock(g_seg_mutex);
    if (self != BufKind::LiveSeg && g_seg_live.count(id) > 0) return BufKind::LiveSeg;
    if (self != BufKind::OfflineSeg && g_seg_offline.count(id) > 0) return BufKind::OfflineSeg;
  }
  return BufKind::Invalid;
}

BufFail Missing(const std::string &id, BufKind self) {
  return OtherKindOf(id, self) != BufKind::Invalid ? BufFail::KindMismatch : BufFail::NotFound;
}

template <typename State>
BufFail CheckState(State state, State recording, Need need) {
  if (need == Need::Recording && state != recording) return BufFail::NotRecording;
  if (need == Need::Finished && state == recording) return BufFail::NotRecording;
  return BufFail::None;
}

BufFail CheckFormat(int sampleRate, int channels, AudioExpect expect) {
  if (expect.sampleRate > 0 && sampleRate != expect.sampleRate) return BufFail::SampleRateMismatch;
  if (expect.channels > 0 && channels != expect.channels) return BufFail::ChannelCountMismatch;
  return BufFail::None;
}

BufFail CheckLiveAudioEntry(const PaLiveEntry &live, Need need, AudioExpect expect) {
  const BufFail state =
      CheckState<PaLiveEntry::State>(live.state.load(), PaLiveEntry::RECORDING, need);
  if (state != BufFail::None) return state;
  return CheckFormat(live.sampleRate, live.channelCount, expect);
}

template <typename T>
std::shared_ptr<T> Lookup(std::mutex &mutex,
                          const std::unordered_map<std::string, std::shared_ptr<T>> &map,
                          const std::string &id) {
  std::lock_guard<std::mutex> lock(mutex);
  auto it = map.find(id);
  return it == map.end() ? nullptr : it->second;
}

}  // namespace

// ---------------------------------------------------------------------------------------------
// Per-kind checks
// ---------------------------------------------------------------------------------------------

BufFail buf_check_live_audio(const std::string &id, Need need, AudioExpect expect,
                             std::shared_ptr<PaLiveEntry> *out) {
  std::shared_ptr<PaLiveEntry> live;
  const BufFail found = pa_classify_live(id, &live);
  if (found == BufFail::NotFound) return Missing(id, BufKind::LiveAudio);
  if (found != BufFail::None) return found;
  if (out) *out = live;
  return CheckLiveAudioEntry(*live, need, expect);
}

BufFail buf_check_offline_audio(const std::string &id, AudioExpect expect,
                                std::shared_ptr<PaOfflineEntry> *out) {
  auto entry = pa_get_offline_entry(id);
  if (!entry) return Missing(id, BufKind::OfflineAudio);
  if (out) *out = entry;
  // An offline entry's format is fixed (an adopt that relabels it registers a new entry).
  return CheckFormat(entry->sampleRate, entry->channelCount, expect);
}

BufFail buf_check_live_text(const std::string &id, Need need, std::shared_ptr<TxtLiveEntry> *out) {
  auto live = txt_get_live_entry(id);
  if (!live) return Missing(id, BufKind::LiveText);
  if (out) *out = live;
  return CheckState<TxtLiveEntry::State>(live->state.load(), TxtLiveEntry::RECORDING, need);
}

BufFail buf_check_offline_text(const std::string &id, bool mustBePopulated, bool mustBeEmpty,
                               std::shared_ptr<TxtOfflineEntry> *out) {
  auto entry = txt_get_offline_entry(id);
  if (!entry) return Missing(id, BufKind::OfflineText);
  if (out) *out = entry;
  if (!mustBePopulated && !mustBeEmpty) return BufFail::None;
  bool populated = false;
  {
    std::lock_guard<std::mutex> lock(entry->populateMutex);
    populated = entry->populated;
  }
  if (mustBePopulated && !populated) return BufFail::NotRecording;
  if (mustBeEmpty && populated) return BufFail::NotRecording;
  return BufFail::None;
}

BufFail buf_check_live_seg(const std::string &id, Need need, std::shared_ptr<SegLiveEntry> *out) {
  auto live = seg_get_live_entry(id);
  if (!live) return Missing(id, BufKind::LiveSeg);
  if (out) *out = live;
  if (need == Need::Any) return BufFail::None;
  SegLiveEntry::State state;
  {
    std::lock_guard<std::mutex> lock(live->lock);
    state = live->state;
  }
  return CheckState<SegLiveEntry::State>(state, SegLiveEntry::RECORDING, need);
}

BufFail buf_check_offline_seg(const std::string &id, std::shared_ptr<SegOfflineEntry> *out) {
  auto entry = Lookup(g_seg_mutex, g_seg_offline, id);
  if (!entry) return Missing(id, BufKind::OfflineSeg);
  if (out) *out = entry;
  return BufFail::None;
}

// ---------------------------------------------------------------------------------------------
// Cursors
// ---------------------------------------------------------------------------------------------

BufFail pa_open_live_cursor(const std::string &id, Need need, AudioExpect expect,
                            std::shared_ptr<PaLiveEntry> *out, int *cursorId) {
  if (cursorId) *cursorId = -1;
  std::shared_ptr<PaLiveEntry> live;
  const BufFail found = pa_classify_live(id, &live);
  if (found == BufFail::NotFound) return Missing(id, BufKind::LiveAudio);
  if (found != BufFail::None) return found;
  if (out) *out = live;

  BufFail gate = BufFail::None;
  const int cursor = live->createCursorHandleIf([&]() {
    // Under cursorMutex. A move commits under this lock (commitIfNoCursors) and sets moved_ last,
    // so it is either done (moved_ or the id gone) or cannot start until the cursor exists.
    if (live->moved_) {
      gate = BufFail::Moved;
      return false;
    }
    if (live->released_) {
      gate = BufFail::NotFound;
      return false;
    }
    {
      // cursorMutex -> g_pa_mutex: the move commit's order. The id must still name this entry:
      // a release in between erased it (released_ stays false while anyone holds the entry).
      std::lock_guard<std::mutex> lock(g_pa_mutex);
      auto it = g_pa_live.find(id);
      if (it == g_pa_live.end() || it->second != live) {
        gate = g_pa_invalidated_live_ids.count(id) > 0 ? BufFail::Moved : BufFail::NotFound;
        return false;
      }
    }
    gate = CheckLiveAudioEntry(*live, need, expect);
    return gate == BufFail::None;
  });
  if (cursor < 0) return gate == BufFail::None ? BufFail::Internal : gate;
  if (cursorId) *cursorId = cursor;
  return BufFail::None;
}

BufFail txt_open_live_cursor(const std::string &id, Need need, std::shared_ptr<TxtLiveEntry> *out,
                             int *cursorId) {
  if (cursorId) *cursorId = -1;
  std::shared_ptr<TxtLiveEntry> live;
  const BufFail checked = buf_check_live_text(id, need, &live);
  if (live && out) *out = live;
  if (checked != BufFail::None) return checked;
  const int cursor = live->createSegmentCursor();
  // Text has no move. A release between the check and the cursor took the id away: the cursor
  // goes with it. A release after this is a release mid-run.
  if (Lookup(g_txt_mutex, g_txt_live, id) != live) {
    live->releaseSegmentCursor(cursor);
    return BufFail::NotFound;
  }
  if (cursorId) *cursorId = cursor;
  return BufFail::None;
}

// ---------------------------------------------------------------------------------------------
// Start validation
// ---------------------------------------------------------------------------------------------

const char *so_start_code(const StartCodes &codes, BufFail fail) {
  switch (fail) {
    case BufFail::None:
      return nullptr;
    case BufFail::NotFound:
      return codes.notFound;
    case BufFail::Moved:
      return kSoBufferInvalidatedCode;
    case BufFail::KindMismatch:
      return codes.kindMismatch;
    case BufFail::NotRecording:
      return codes.notRecording;
    case BufFail::SampleRateMismatch:
      return codes.sampleRate;
    case BufFail::ChannelCountMismatch:
      return codes.channels;
    case BufFail::Empty:           // the offline run checks (OfflineRunCodes.h) own these two
    case BufFail::OutputNotEmpty:
    case BufFail::Internal:
      break;
  }
  return kSpecErrorCode;
}

StartLease::StartLease(StartLease &&other) noexcept { *this = std::move(other); }

StartLease &StartLease::operator=(StartLease &&other) noexcept {
  if (this == &other) return *this;
  reset();
  for (size_t i = 0; i < other.count_; ++i) {
    slots_[i] = std::move(other.slots_[i]);
    other.slots_[i].cursorId = -1;
  }
  count_ = other.count_;
  other.count_ = 0;
  return *this;
}

std::shared_ptr<PaLiveEntry> StartLease::liveAudio(size_t i) const {
  return entryAs<PaLiveEntry>(i, BufKind::LiveAudio);
}
std::shared_ptr<PaOfflineEntry> StartLease::offlineAudio(size_t i) const {
  return entryAs<PaOfflineEntry>(i, BufKind::OfflineAudio);
}
std::shared_ptr<TxtLiveEntry> StartLease::liveText(size_t i) const {
  return entryAs<TxtLiveEntry>(i, BufKind::LiveText);
}
std::shared_ptr<TxtOfflineEntry> StartLease::offlineText(size_t i) const {
  return entryAs<TxtOfflineEntry>(i, BufKind::OfflineText);
}
std::shared_ptr<SegLiveEntry> StartLease::liveSeg(size_t i) const {
  return entryAs<SegLiveEntry>(i, BufKind::LiveSeg);
}
std::shared_ptr<SegOfflineEntry> StartLease::offlineSeg(size_t i) const {
  return entryAs<SegOfflineEntry>(i, BufKind::OfflineSeg);
}

int StartLease::claimCursor(size_t i) {
  if (i >= count_) return -1;
  const int cursor = slots_[i].cursorId;
  slots_[i].cursorId = -1;
  return cursor;
}

void StartLease::reset() {
  for (size_t i = 0; i < count_; ++i) {
    Slot &slot = slots_[i];
    if (slot.cursorId >= 0 && slot.entry) {
      if (slot.kind == BufKind::LiveAudio) {
        std::static_pointer_cast<PaLiveEntry>(slot.entry)->releaseCursor(slot.cursorId);
      } else if (slot.kind == BufKind::LiveText) {
        std::static_pointer_cast<TxtLiveEntry>(slot.entry)->releaseSegmentCursor(slot.cursorId);
      }
    }
    slot = Slot{};
  }
  count_ = 0;
}

namespace {

const char *RoleLabel(Role role) {
  switch (role) {
    case Role::In:
      return "Input";
    case Role::Out:
      return "Output";
    case Role::Aux:
      break;
  }
  return "Auxiliary";
}

// SoError::bufferRole / bufferKind (userInfo of the rejection): stable names for JS.
const char *RoleName(Role role) {
  switch (role) {
    case Role::In:
      return "input";
    case Role::Out:
      return "output";
    case Role::Aux:
      break;
  }
  return "auxiliary";
}

const char *KindName(BufKind kind) {
  switch (kind) {
    case BufKind::LiveAudio:
      return "liveAudio";
    case BufKind::OfflineAudio:
      return "offlineAudio";
    case BufKind::LiveText:
      return "liveText";
    case BufKind::OfflineText:
      return "offlineText";
    case BufKind::LiveSeg:
      return "liveSegment";
    case BufKind::OfflineSeg:
      return "offlineSegment";
    case BufKind::Invalid:
      break;
  }
  return "invalid";
}

const char *KindLabel(BufKind kind) {
  switch (kind) {
    case BufKind::LiveAudio:
      return "live audio";
    case BufKind::OfflineAudio:
      return "offline audio";
    case BufKind::LiveText:
      return "live text";
    case BufKind::OfflineText:
      return "offline text";
    case BufKind::LiveSeg:
      return "live segment";
    case BufKind::OfflineSeg:
      return "offline segment";
    case BufKind::Invalid:
      break;
  }
  return "invalid";
}

bool IsOffline(BufKind kind) {
  return kind == BufKind::OfflineAudio || kind == BufKind::OfflineText ||
         kind == BufKind::OfflineSeg;
}

// Failure path only: builds the one message per condition.
std::string FailureMessage(const BufSpec &spec, const std::string &id, BufFail fail,
                           int actualRate, int actualChannels) {
  const std::string what = std::string(RoleLabel(spec.role)) + " " + KindLabel(spec.kind) + " buffer";
  switch (fail) {
    case BufFail::NotFound:
      return what + " not found: " + id;
    case BufFail::Moved:
      return so_moved_message(what.c_str(), id);
    case BufFail::KindMismatch:
      return std::string(RoleLabel(spec.role)) + " buffer " + id + " is not a " +
             KindLabel(spec.kind) + " buffer";
    case BufFail::NotRecording:
      if (IsOffline(spec.kind)) {
        return what + " " + id +
               (spec.need == Need::Recording ? " is already populated" : " is empty");
      }
      return what + " " + id +
             (spec.need == Need::Recording ? " is not recording" : " is still recording");
    case BufFail::SampleRateMismatch:
      return what + " " + id + " has sample rate " + std::to_string(actualRate) +
             " Hz, expected " + std::to_string(spec.expect.sampleRate) + " Hz";
    case BufFail::ChannelCountMismatch:
      return what + " " + id + " has channel count " + std::to_string(actualChannels) +
             ", expected " + std::to_string(spec.expect.channels);
    case BufFail::None:
    case BufFail::Empty:
    case BufFail::OutputNotEmpty:
    case BufFail::Internal:
      break;
  }
  return what + " " + id + " could not be acquired";
}

/** The sample of a start time: truncated, clamped to [0, INT64_MAX] (a huge time never overflows the cast). */
int64_t StartSampleOf(double startUs, int sampleRate) {
  const double samples = (startUs / 1e6) * static_cast<double>(sampleRate);
  if (!(samples > 0.0)) return 0;  // negative, zero or NaN
  // 2^63 is the first double above INT64_MAX.
  if (samples >= 9223372036854775808.0) return std::numeric_limits<int64_t>::max();
  return static_cast<int64_t>(samples);
}

SoError SpecError(size_t index, const char *why) {
  SoError err;
  err.fail = BufFail::Internal;
  err.code = kSpecErrorCode;
  err.message = std::string("Invalid buffer spec ") + std::to_string(index) + ": " + why;
  err.specIndex = static_cast<int>(index);
  return err;
}

}  // namespace

const char *so_actual_kind_name(const std::string &id, sobuf::BufKind expected) {
  const BufKind actual = OtherKindOf(id, expected);
  return KindName(actual == BufKind::Invalid ? expected : actual);
}

SoError buf_acquire_start(const StartCodes &codes, const BufSpec *specs, const std::string *ids,
                          size_t n, StartLease *lease) {
  if (lease == nullptr) return SpecError(0, "no lease");
  lease->reset();
  if (n > StartLease::kMaxSpecs) return SpecError(StartLease::kMaxSpecs, "too many buffers");
  if (n > 0 && (specs == nullptr || ids == nullptr)) return SpecError(0, "no specs or ids");

  for (size_t i = 0; i < n; ++i) {
    // A copy: a role that takes live or offline audio is rewritten once the id is classified.
    BufSpec spec = specs[i];
    const std::string &id = ids[i];
    StartLease::Slot &slot = lease->slots_[i];
    slot = StartLease::Slot{};
    slot.kind = spec.kind;
    lease->count_ = i + 1;
    if (spec.optional && id.empty()) continue;

    if (spec.kind == BufKind::Invalid) {
      lease->reset();
      return SpecError(i, "invalid buffer kind");
    }
    if (spec.acceptOffline) {
      if (spec.kind != BufKind::LiveAudio) {
        lease->reset();
        return SpecError(i, "only a live audio buffer may accept an offline one");
      }
      // Classify first, then check: an offline audio id takes the offline spec (no cursor, no
      // state). Anything else stays live audio, whose check reports not found, moved or kind.
      if (pa_get_offline_entry(id)) {
        spec.kind = BufKind::OfflineAudio;
        spec.need = Need::Any;
        spec.openCursor = false;
        slot.kind = spec.kind;
      }
    }
    const bool hasStart = spec.startUs >= 0.0;  // NaN compares false: no start position
    if (hasStart && !(spec.kind == BufKind::OfflineAudio ||
                      (spec.kind == BufKind::LiveAudio && spec.openCursor))) {
      lease->reset();
      return SpecError(i, "a start position needs a live audio cursor or an offline audio buffer");
    }
    const bool cursorKind = spec.kind == BufKind::LiveAudio || spec.kind == BufKind::LiveText;
    if (spec.openCursor && !cursorKind) {
      lease->reset();
      return SpecError(i, "a cursor needs a live audio or live text buffer");
    }
    if (spec.need != Need::Any &&
        (spec.kind == BufKind::OfflineAudio || spec.kind == BufKind::OfflineSeg)) {
      lease->reset();
      return SpecError(i, "offline audio and segment buffers have no state to require");
    }
    if (spec.rateOf >= 0) {
      // The rate of an earlier audio buffer of this start (an output that follows its input).
      const bool audio = spec.kind == BufKind::LiveAudio || spec.kind == BufKind::OfflineAudio;
      const size_t ref = static_cast<size_t>(spec.rateOf);
      int refRate = 0;
      if (audio && ref < i) {
        if (auto live = lease->liveAudio(ref)) {
          refRate = live->sampleRate;
        } else if (auto offline = lease->offlineAudio(ref)) {
          refRate = offline->sampleRate;
        }
      }
      if (refRate <= 0) {
        lease->reset();
        return SpecError(i, "rateOf names no earlier audio buffer");
      }
      spec.expect.sampleRate = refRate;
    }

    BufFail fail = BufFail::None;
    int rate = 0;
    int channels = 0;
    switch (spec.kind) {
      case BufKind::LiveAudio: {
        std::shared_ptr<PaLiveEntry> e;
        fail = spec.openCursor ? pa_open_live_cursor(id, spec.need, spec.expect, &e, &slot.cursorId)
                               : buf_check_live_audio(id, spec.need, spec.expect, &e);
        if (e) {
          rate = e->sampleRate;
          channels = e->channelCount;
          if (fail == BufFail::None && hasStart && slot.cursorId >= 0) {
            // Clamped to the retained window: older samples are gone, newer ones not written yet.
            const int64_t oldest = e->oldestAvailablePos();
            const int64_t newest = std::max<int64_t>(oldest, e->totalSamplesWritten.load());
            slot.startSample =
                std::min(std::max(StartSampleOf(spec.startUs, rate), oldest), newest);
            e->seekCursor(slot.cursorId, slot.startSample);
          }
        }
        slot.entry = std::move(e);
        break;
      }
      case BufKind::OfflineAudio: {
        std::shared_ptr<PaOfflineEntry> e;
        fail = buf_check_offline_audio(id, spec.expect, &e);
        if (e) {
          rate = e->sampleRate;
          channels = e->channelCount;
          if (fail == BufFail::None && hasStart) {
            slot.startSample = std::min<int64_t>(StartSampleOf(spec.startUs, rate),
                                                 static_cast<int64_t>(e->numSamples()));
          }
        }
        slot.entry = std::move(e);
        break;
      }
      case BufKind::LiveText: {
        std::shared_ptr<TxtLiveEntry> e;
        fail = spec.openCursor ? txt_open_live_cursor(id, spec.need, &e, &slot.cursorId)
                               : buf_check_live_text(id, spec.need, &e);
        slot.entry = std::move(e);
        break;
      }
      case BufKind::OfflineText: {
        std::shared_ptr<TxtOfflineEntry> e;
        fail = buf_check_offline_text(id, spec.need == Need::Finished,
                                      spec.need == Need::Recording, &e);
        slot.entry = std::move(e);
        break;
      }
      case BufKind::LiveSeg: {
        std::shared_ptr<SegLiveEntry> e;
        fail = buf_check_live_seg(id, spec.need, &e);
        slot.entry = std::move(e);
        break;
      }
      case BufKind::OfflineSeg: {
        std::shared_ptr<SegOfflineEntry> e;
        fail = buf_check_offline_seg(id, &e);
        slot.entry = std::move(e);
        break;
      }
      case BufKind::Invalid:
        break;  // rejected above
    }

    if (fail != BufFail::None) {
      SoError err;
      err.fail = fail;
      err.code = so_start_code(codes, fail);
      err.message = fail == BufFail::Internal ? std::string("Could not open a cursor on ") + id
                                              : FailureMessage(spec, id, fail, rate, channels);
      err.specIndex = static_cast<int>(i);
      err.bufferId = id;
      err.bufferRole = RoleName(spec.role);
      // The kind the buffer is when the role got another one; else the kind the role asked for
      // (an accept-offline role reports live audio).
      err.bufferKind = fail == BufFail::KindMismatch ? so_actual_kind_name(id, specs[i].kind)
                                                     : KindName(specs[i].kind);
      lease->reset();
      return err;
    }
  }
  return SoError{};
}
