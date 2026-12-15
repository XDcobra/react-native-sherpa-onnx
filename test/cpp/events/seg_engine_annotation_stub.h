#pragma once

#include <cstdint>
#include <string>

/**
 * A stand-in for the segmentation engine's annotation store (seg_engine_peek_annotation), for the
 * host tests of the live event builders, which do not link SegEngine.cpp.
 */
namespace events_test {

void SetStubAnnotation(const std::string& segmentId, const std::string& reason,
                       const std::string& source, int64_t createdAtMs);
void ClearStubAnnotations();

}  // namespace events_test
