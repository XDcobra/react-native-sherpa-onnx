/**
 * OcrRunTracker.h
 *
 * The recognize runs of each OCR instance, so a destroy or a re-init (the registry's quiesce step)
 * can stop them: a run registers here BEFORE it leases the engine, so a quiesce that closes the
 * engine (the lease then fails) has always seen every run that holds, or is about to hold, a
 * lease. A stopped run ends through its cancel hook (OCR_CANCELLED). Header-only and thread safe.
 */

#ifndef SHERPA_ONNX_OCR_RUN_TRACKER_H
#define SHERPA_ONNX_OCR_RUN_TRACKER_H

#include "SoRunTracker.h"

namespace sherpa_onnx {
namespace ocr {

/** One recognize run: the flag its cancel hook reads (the shared run tracker, common/SoRunTracker.h). */
using OcrRun = sherpaonnx::so_run::Run;
using OcrRunPtr = sherpaonnx::so_run::RunPtr;
using OcrRunTracker = sherpaonnx::so_run::Tracker;

/** The process-wide tracker (never destroyed: a late native thread stays safe). */
inline OcrRunTracker& OcrRuns() {
  static auto* tracker = new OcrRunTracker;
  return *tracker;
}

}  // namespace ocr
}  // namespace sherpa_onnx

#endif  // SHERPA_ONNX_OCR_RUN_TRACKER_H
