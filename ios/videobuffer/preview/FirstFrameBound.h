#pragma once

#include <cstdint>

namespace sherpa_onnx {
namespace video {
namespace preview {

// An exact seek settles on the frame the target asks for. A decoder can lose
// that frame; the frames after it still come. The seek then settles on the
// lowest frame queued once either bound is reached, so it never waits for a
// frame that will not come.
//
// Frames queued after the target while nothing at or before it was seen. A
// decoder that hands frames out in decode order puts a frame at or before the
// target after at most the stream's reorder depth (16 at the most for H.264 and
// HEVC).
constexpr int kFirstFrameMaxFramesPastTarget = 16;
// Time from the first frame queued after the target.
constexpr int64_t kFirstFrameMaxWaitNs = 250'000'000;

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx
