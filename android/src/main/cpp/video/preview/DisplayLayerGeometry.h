#pragma once

#include <cmath>

namespace sherpa_onnx {
namespace video {
namespace preview {

/**
 * Where iOS' platform preview puts its `AVSampleBufferDisplayLayer` (E23). The
 * layer shows the coded picture and knows nothing of the clip's display
 * rotation, so it is turned like the clip is displayed: a layer of the view's
 * size whose bounds are swapped for a quarter turn (so that, rotated, it covers
 * the view), turned clockwise by `rotationDegrees` about its centre and then
 * mirrored horizontally (the SDK's order: rotate the upright picture, then
 * mirror it). The layer's own video gravity fits the coded picture inside its
 * bounds. Plain numbers so a host test can check it against the compositor's
 * model.
 */
struct DisplayLayerPlacement {
  double boundsWidth = 0;
  double boundsHeight = 0;
  /** Clockwise, in a y-down coordinate system (UIKit). */
  double angleRadians = 0;
  bool mirrorHorizontal = false;
};

inline DisplayLayerPlacement PlaceDisplayLayer(double viewWidth, double viewHeight,
                                               int rotationDegrees, bool mirror) {
  const int rot = ((rotationDegrees % 360) + 360) % 360;
  const bool quarter = rot == 90 || rot == 270;
  DisplayLayerPlacement p;
  p.boundsWidth = quarter ? viewHeight : viewWidth;
  p.boundsHeight = quarter ? viewWidth : viewHeight;
  p.angleRadians = rot * M_PI / 180.0;
  p.mirrorHorizontal = mirror;
  return p;
}

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx
