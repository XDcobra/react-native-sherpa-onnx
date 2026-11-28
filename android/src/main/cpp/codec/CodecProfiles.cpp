#include "codec/CodecProfiles.h"

namespace sherpa_onnx {
namespace codec {

namespace {

// MediaCodecInfo.CodecProfileLevel (android.media), stable since their API levels.
constexpr int kAvcHigh10 = 0x10;
constexpr int kHevcMain10 = 0x02;
constexpr int kHevcMain10Hdr10 = 0x1000;
constexpr int kHevcMain10Hdr10Plus = 0x2000;
constexpr int kVp9Profile2 = 0x04;
constexpr int kVp9Profile2Hdr = 0x1000;
constexpr int kVp9Profile2Hdr10Plus = 0x4000;

bool Lists(const std::vector<int>& profiles, int p) {
  for (int x : profiles) {
    if (x == p) return true;
  }
  return false;
}

}  // namespace

int MaxBitDepthForProfiles(const std::string& codec, const std::vector<int>& profiles) {
  if (codec == "h264") {
    return Lists(profiles, kAvcHigh10) ? 10 : 8;
  }
  if (codec == "hevc") {
    return Lists(profiles, kHevcMain10) || Lists(profiles, kHevcMain10Hdr10) ||
                   Lists(profiles, kHevcMain10Hdr10Plus)
               ? 10
               : 8;
  }
  if (codec == "vp9") {
    return Lists(profiles, kVp9Profile2) || Lists(profiles, kVp9Profile2Hdr) ||
                   Lists(profiles, kVp9Profile2Hdr10Plus)
               ? 10
               : 8;
  }
  return 8;
}

}  // namespace codec
}  // namespace sherpa_onnx
