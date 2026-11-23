#include "preview/DisplayDecoderChoice.h"

namespace sherpa_onnx {
namespace video {
namespace preview {

sherpa_onnx::codec::Request MakeDisplayRequest(
    const VideoTrackInfo& track, sherpa_onnx::codec::Policy policy,
    const std::string& ownerKey) {
  sherpa_onnx::codec::Request req;
  req.media = sherpa_onnx::codec::Media::Video;
  req.dir = sherpa_onnx::codec::Direction::Decode;
  req.use = sherpa_onnx::codec::Use::Display;
  req.stream.codec = VideoCodecName(track.codec);
  req.stream.width = track.codedWidth;
  req.stream.height = track.codedHeight;
  req.stream.bitDepth = track.bitDepth > 0 ? track.bitDepth : 8;
  if (track.nominalFps.num > 0 && track.nominalFps.den > 0) {
    req.stream.fps = static_cast<double>(track.nominalFps.num) /
                     static_cast<double>(track.nominalFps.den);
  }
  req.policy = policy;
  req.ownerKey = ownerKey;
  return req;
}

const sherpa_onnx::codec::Provider* DisplayFallback::Next(
    const sherpa_onnx::codec::Plan& plan, const std::string& failed) {
  tried_.insert(failed);
  if (used_) return nullptr;
  // Software is the end of the line, as for decode.
  for (const auto& step : plan.steps) {
    if (step.provider && step.provider->name == failed &&
        step.provider->tier == sherpa_onnx::codec::Tier::Software) {
      return nullptr;
    }
  }
  for (const auto& step : plan.steps) {
    const auto* p = step.provider;
    if (p == nullptr || p->tier != sherpa_onnx::codec::Tier::Software) continue;
    if (tried_.count(p->name) != 0) continue;
    used_ = true;
    tried_.insert(p->name);
    return p;
  }
  return nullptr;
}

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx
