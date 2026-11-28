#include "compose/Scene.h"

namespace sherpa_onnx {
namespace video {
namespace compose {

double ResolvedHeight(const DestTransform& t, const RectD& srcRect) {
  if (t.height > 0) {
    return t.height;
  }
  if (srcRect.w <= 0) {
    return 0;
  }
  return t.width * srcRect.h / srcRect.w;
}

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
