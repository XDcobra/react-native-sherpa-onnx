#pragma once

#include <cstdint>
#include <string>

#include "SegTypes.h"
#include "SoValue.h"

namespace sherpaonnx {
namespace events {

/** The annotation of a segment (why / by whom it was committed), as the engine recorded it. */
struct LiveSegmentAnnotation {
  bool present = false;
  std::string reason;
  std::string source;
  int64_t createdAtMs = 0;
};

/**
 * The JS payload of `pipelineLiveSegmentAppended`, as one so::Value (the one place that decides
 * its keys; Android and iOS convert it with the generic converters).
 *
 * - always: `segmentBufferId`, `segmentId`, `kind`, `segmentIndex`, `totalSegments`,
 *   `sourceAudioBufferId`, `startSample`, `endSample`, `sampleRate`, `durationUs` (a number),
 *   `reason`, `source`, `createdAtMs`;
 * - `confidence` only when the record has one.
 *
 * Without an annotation the record counts as a manual commit (`manual_commit` / `manual`,
 * `createdAtMs` = `nowMsIfNoAnnotation`).
 */
so::Value BuildLiveSegmentAppendedValue(const std::string& segmentBufferId, const SegRecord& rec,
                                        int segmentIndex, int totalSegments,
                                        const LiveSegmentAnnotation& annotation,
                                        int64_t nowMsIfNoAnnotation);

/** The annotation the segmentation engine recorded for `segmentId` (present = false: none). */
LiveSegmentAnnotation PeekLiveSegmentAnnotation(const std::string& segmentId);

/** The wall clock in ms since the epoch (the clock of an annotation without a record). */
int64_t LiveEventNowMs();

}  // namespace events
}  // namespace sherpaonnx
