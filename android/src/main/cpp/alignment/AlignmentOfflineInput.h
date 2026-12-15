#pragma once

#include "OfflineRunCodes.h"

namespace sherpaonnx::alignment {

/** Acquires an exact PCM slice, or the whole buffer when both bounds are negative. */
inline SoError AcquireAlignmentAudio(const std::string& id, int start, int end,
                                     PaOfflineSampleView* view) {
  SoError err = so_acquire_offline_input(so_offline_run::kAlignment, id, start, end, view);
  if (err && (start < 0 || err.fail != BufFail::Empty)) return err;
  if (start >= 0 && (err || view->count != static_cast<size_t>(end - start))) {
    return so_offline_run_detail::Fail(BufFail::Empty, "ALIGNMENT_ANCHOR_OUT_OF_RANGE",
                                      "pcm slice must be within offline buffer bounds.", id,
                                      "input");
  }
  return err;
}

}  // namespace sherpaonnx::alignment
