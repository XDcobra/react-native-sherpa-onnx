/**
 * SoOutputState.h
 *
 * Whether a live output buffer of a pipeline is finalized: a write that fails while this holds
 * ends the pipeline normally (status outputFinalized, completion reason `outputFinalized`)
 * instead of failing it. Each kind is read its own way (atomic state, or the segment entry's
 * lock through the shared buffer check).
 */

#pragma once

#include "BufAccess.h"

#include <memory>
#include <stdexcept>
#include <string>

/**
 * A failed append or commit into a live output buffer. Only this failure on a finalized output
 * ends a pipeline normally; any other exception (out of memory, an engine failure) keeps its own
 * reason.
 */
struct SoOutputWriteError : public std::runtime_error {
  using std::runtime_error::runtime_error;
};

inline bool so_is_output_write_error(const std::exception &e) {
  return dynamic_cast<const SoOutputWriteError *>(&e) != nullptr;
}

inline bool so_output_finished(const std::shared_ptr<PaLiveEntry> &entry) {
  return entry && entry->state.load() == PaLiveEntry::FINISHED;
}

inline bool so_output_finished(const std::shared_ptr<TxtLiveEntry> &entry) {
  return entry && entry->state.load() == TxtLiveEntry::FINISHED;
}

/** A live segment buffer by id; false for an empty or unknown id. */
inline bool so_segment_output_finished(const std::string &bufferId) {
  if (bufferId.empty()) return false;
  std::shared_ptr<SegLiveEntry> entry;
  return buf_check_live_seg(bufferId, sobuf::Need::Recording, &entry) == BufFail::NotRecording;
}
