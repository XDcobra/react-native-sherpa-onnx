#pragma once

#include <string>
#include <vector>

#include "VideoTypes.h"
#include "compose/SceneBuilder.h"

namespace sherpa_onnx {
namespace video {
namespace compose {

/** A source of an E24 composition as the bridge sends it. */
struct CompositionSourceSpec {
  bool image = false;
  /** A video: an offline video buffer (`vb_…`). */
  std::string bufferId;
  /** An image: a readable file (the bridge resolved its FileSource). */
  std::string imagePath;
};

/** A layer with its sound (E24: a video layer's track goes into the mixer as a clip). */
struct LayerSpec {
  LayerInput layer;
  /** Gain of the layer's sound (0 = silent, 1 = as recorded). */
  double volume = 1.0;
};

/**
 * The parts of a composition beyond the clip and its segments (E24, E15, E16),
 * as one JSON object from JS:
 *
 *     { "sources": [{ "video": "vb_1" } | { "image": "/path.jpg" }, …],
 *       "pieces": [0, 1, 2, …],          // per segment: its source (0 = the clip)
 *       "layers": [{ "source": 1, "fromUs": 0, "toUs": 3000000, "sourceInUs": 0,
 *                    "cx": 0.8, "cy": 0.2, "w": 0.3, "rotation": 0,
 *                    "crop": [x, y, w, h], "shape": "rect" | "round" | "circle",
 *                    "cornerRadius": 0.2, "border": { "width": 0.01, "color": "#ffffff" },
 *                    "opacity": 1, "z": 0, "volume": 1 }, …] }
 *
 * Source k of `pieces` and `layers` is `sources[k - 1]`. Ranges are checked
 * by `Composition::Prepare`; this only reads the shape.
 */
struct CompositionSpec {
  std::vector<CompositionSourceSpec> sources;
  /** Empty, or one per segment. */
  std::vector<int> pieces;
  std::vector<LayerSpec> layers;
  bool empty() const { return sources.empty() && pieces.empty() && layers.empty(); }
};

/** Parses the JSON (empty = no composition parts); `VIDEO_INVALID_ARGUMENT` naming the field. */
Status ParseCompositionJson(const std::string& json, CompositionSpec* out);

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
