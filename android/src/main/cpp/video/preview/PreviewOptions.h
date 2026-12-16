#pragma once

#include <string>

#include "VideoTypes.h"
#include "preview/PreviewPlayer.h"

namespace so {
struct JsonValue;
}

namespace sherpa_onnx {
namespace video {
namespace preview {

inline constexpr int kPreviewOptionsMaxJsonDepth = 32;

/** Whether the buffer's sound can play: off on request, absent, undecodable or a track. */
AudioDecision DecidePreviewAudio(const VideoBufferInfo& info, bool off);

/**
 * The options of `createVideoPreviewPlayer` (the JSON object JS sends) for a
 * preview of the buffer `info` describes. One reader for both platforms:
 * Android passes the JSON it gets, iOS serialises its dictionary. Unknown keys
 * are ignored; malformed JSON gives the defaults.
 */
PreviewPlayerOptions ParsePreviewCreateOptions(const std::string& json,
                                               const VideoBufferInfo& info);

PreviewPlayerOptions ParsePreviewCreateOptions(const so::JsonValue& options,
                                               const VideoBufferInfo& info);

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx
