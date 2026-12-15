#pragma once

#include <string>

#include "SoValue.h"

namespace sherpaonnx {
namespace events {

/**
 * The JS payload of `pipelineLiveTextSegmentAppended` (a notification: the text is pulled with
 * getLiveTextBufferSegments): `liveBufferId`, `totalSegments`, `source`, `segmentIndex`,
 * `utf16Length`.
 */
so::Value BuildLiveTextSegmentAppendedValue(const std::string& liveBufferId,
                                            const std::string& source, int segmentIndex,
                                            int utf16Length, int totalSegments);

/**
 * The JS payload of `pipelineLiveTextPartial`: `liveBufferId`, `source`, `utf16Length`,
 * `revision` (a number within the int range).
 */
so::Value BuildLiveTextPartialValue(const std::string& liveBufferId, const std::string& source,
                                    int utf16Length, int64_t revision);

}  // namespace events
}  // namespace sherpaonnx
