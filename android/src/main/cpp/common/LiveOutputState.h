#pragma once

/**
 * The live output of a running pipeline (both platforms). A write into an output can be refused
 * for two reasons, and each has one outcome on every pipeline:
 *
 * - the output went away (its id was released, a live audio buffer also: moved into an offline
 *   buffer): the pipeline fails with the module's start code for a missing buffer
 *   (`<MODULE>_BUFFER_NOT_FOUND`; a moved audio buffer `AUDIO_BUFFER_INVALIDATED`), and the
 *   failure names the buffer (`userInfo` bufferId, bufferRole `output`, bufferKind);
 * - the output was finalized (and is still registered): the pipeline ends normally (status
 *   outputFinalized, completion reason `outputFinalized`).
 *
 * A gone output wins over a finalized one. The look goes by id on both platforms: a holder's
 * write (iOS) is refused once the entry's `unregistered_` flag is set, which happens under the
 * registry mutex in the same step that erases the id, so a holder and a writer by id (Android,
 * every segment output) answer alike. The look runs only after a refused write.
 */

#include "BufAccess.h"
#include "LiveInputState.h"
#include "LiveStartCodes.h"
#include "SoError.h"
#include "../audiobuffer/AudioRegistry.h"
#include "../segmentbuffer/SegmentRegistry.h"
#include "../textbuffer/TextRegistry.h"

#include <memory>
#include <string>
#include <utility>
#include <vector>

/** "Output live <audio|text|segment> buffer <id> was released while the pipeline ran". */
inline std::string so_output_gone_message(SoInputKind kind, const std::string &id) {
  std::string m = "Output live ";
  m += kind == SoInputKind::Text ? "text" : kind == SoInputKind::Segment ? "segment" : "audio";
  m += " buffer ";
  m += id;
  m += " was released while the pipeline ran";
  return m;
}

namespace so_output_detail {

inline const char *KindName(SoInputKind kind) {
  switch (kind) {
    case SoInputKind::Text:
      return "liveText";
    case SoInputKind::Segment:
      return "liveSegment";
    case SoInputKind::Audio:
    default:
      return "liveAudio";
  }
}

/** The coded failure of an output `id` of `kind` that went away. */
inline SoError Gone(const StartCodes &codes, SoInputKind kind, const std::string &id) {
  SoError err;
  // A moved live audio buffer keeps its cross-module code, as at a start.
  const bool moved = kind == SoInputKind::Audio && pa_is_live_invalidated(id);
  err.fail = moved ? BufFail::Moved : BufFail::NotFound;
  err.code = moved ? kSoBufferInvalidatedCode : codes.notFound;
  err.message = moved ? so_moved_message("Output live audio buffer", id)
                      : so_output_gone_message(kind, id);
  err.bufferId = id;
  err.bufferRole = "output";
  err.bufferKind = KindName(kind);
  return err;
}

}  // namespace so_output_detail

/**
 * The look after a refused write into the live output `id` of `kind` (the write by id or into a
 * held entry answered "not found" / "finalized"): the coded failure when the output went away
 * (its id is no longer registered); otherwise empty, with `*finished` true when the output is
 * finalized (the pipeline ends normally) and false while it still records (the refusal had
 * another cause: the caller keeps it). An empty id is never an output: empty, not finished.
 */
inline SoError so_live_output_look(const StartCodes &codes, SoInputKind kind,
                                   const std::string &id, bool *finished) {
  if (finished != nullptr) *finished = false;
  if (id.empty()) return SoError{};
  bool registered = false;
  bool done = false;
  switch (kind) {
    case SoInputKind::Text: {
      auto entry = txt_get_live_entry(id);
      registered = entry != nullptr;
      done = registered && entry->state.load() == TxtLiveEntry::FINISHED;
      break;
    }
    case SoInputKind::Segment: {
      auto entry = seg_get_live_entry(id);
      registered = entry != nullptr;
      if (registered) {
        std::lock_guard<std::mutex> lock(entry->lock);
        done = entry->state == SegLiveEntry::FINISHED;
      }
      break;
    }
    case SoInputKind::Audio:
    default: {
      auto entry = pa_get_live_entry(id);
      registered = entry != nullptr;
      done = registered && entry->state.load() == PaLiveEntry::FINISHED;
      break;
    }
  }
  if (!registered) return so_output_detail::Gone(codes, kind, id);
  if (finished != nullptr) *finished = done;
  return SoError{};
}

/**
 * The live outputs of one pipeline (kind and id each) with its module's code table: what a
 * worker looks at after a refused write. Built once at start; the look runs only on a refusal.
 */
class SoLiveOutputs {
 public:
  SoLiveOutputs() = default;
  explicit SoLiveOutputs(StartCodesId module) : codes_(&so_start_codes_for(module)) {}

  /** Adds an output; an empty id (no such output) is skipped. */
  SoLiveOutputs &add(SoInputKind kind, std::string id) {
    if (!id.empty()) outputs_.emplace_back(kind, std::move(id));
    return *this;
  }

  bool empty() const { return outputs_.empty(); }

  /**
   * The failure of the first output that went away; otherwise empty, with `*finalized` true when
   * one of the outputs is finalized.
   */
  SoError look(bool *finalized) const {
    if (finalized != nullptr) *finalized = false;
    if (codes_ == nullptr) return SoError{};
    bool anyFinished = false;
    for (const auto &output : outputs_) {
      bool finished = false;
      SoError gone = so_live_output_look(*codes_, output.first, output.second, &finished);
      if (gone) return gone;
      anyFinished = anyFinished || finished;
    }
    if (finalized != nullptr) *finalized = anyFinished;
    return SoError{};
  }

 private:
  const StartCodes *codes_ = nullptr;
  std::vector<std::pair<SoInputKind, std::string>> outputs_;
};
