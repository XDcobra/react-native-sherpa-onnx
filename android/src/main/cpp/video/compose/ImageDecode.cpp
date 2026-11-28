#include "compose/ImageDecode.h"

#include <algorithm>
#include <mutex>

namespace sherpa_onnx {
namespace video {
namespace compose {

namespace {

std::mutex gMu;
ImageDecodeFn gDecoder;

}  // namespace

void RegisterImageDecoder(ImageDecodeFn fn) {
  std::lock_guard<std::mutex> lock(gMu);
  gDecoder = std::move(fn);
}

Status DecodeImageFile(const std::string& path, int maxSide, DecodedImage* out) {
  ImageDecodeFn fn;
  {
    std::lock_guard<std::mutex> lock(gMu);
    fn = gDecoder;
  }
  if (!fn) {
    return Status::Fail(kErrDecoderUnavailable, "no image decoder on this platform (" + path + ")");
  }
  *out = DecodedImage();
  Status st = fn(path, maxSide, out);
  if (!st.ok) return st;
  if (out->width <= 0 || out->height <= 0 ||
      out->rgba.size() != static_cast<size_t>(out->width) * out->height * 4) {
    return Status::Fail(kErrInvalidArgument, "image " + path + ": the decoder returned no picture");
  }
  return Status::Ok();
}

int ImageDecodeSide(int canvasWidth, int canvasHeight) {
  return std::clamp(std::max(canvasWidth, canvasHeight), 1, 4096);
}

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
