#pragma once

#include <string>
#include <vector>

#include "VideoTypes.h"
#include "compose/ColorStage.h"
#include "compose/SceneBuilder.h"
#include "compose/text/MiniJson.h"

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

/**
 * E25: the colour look of a segment or a layer as JS sends it:
 * `{ "override": { "curve": "sdr" | "hlg" | "pq" | "appleLog" | "log",
 *                  "primaries": 9 },
 *    "lut": { "index": 0, "strength": 1, "inputSpace": "rec709" } }`.
 * `lut.index` names `ColourSpec::luts`.
 */
struct LookSpec {
  ColourOverride override;
  int lut = -1;
  double strength = 1.0;
  LutInputSpace inputSpace = LutInputSpace::Rec709;
  bool any() const { return override.any() || lut >= 0; }
};

/** E25 `exportVideo({ dynamicRange, hdrFormat, dolbyVision })`. */
enum class DolbyVisionMode { Drop, Regenerate };

/**
 * E25: the composition's colour (`"color"` of the JSON):
 * `{ "dynamicRange": "sdr" | "keepHdr", "hdrFormat": "hlg" | "pq",
 *    "dolbyVision": "drop" | "regenerate", "luts": ["/path.cube", …],
 *    "pieces": [look | null, …] }` (one per segment, or empty). The bridges
 * resolve the LUT FileSources to the paths of `luts`.
 */
struct ColourSpec {
  OutputRequest request;
  DolbyVisionMode dolbyVision = DolbyVisionMode::Drop;
  std::vector<std::string> luts;
  std::vector<LookSpec> pieces;
  bool any() const {
    return request.range != DynamicRange::Sdr || request.format != HdrFormat::Auto ||
           dolbyVision != DolbyVisionMode::Drop || !luts.empty() || !pieces.empty();
  }
};

/** A layer with its sound (E24: a video layer's track goes into the mixer as a clip). */
struct LayerSpec {
  LayerInput layer;
  /** Gain of the layer's sound (0 = silent, 1 = as recorded). */
  double volume = 1.0;
  /** E25: its colour look (`layers[i].color`). */
  LookSpec look;
};

/**
 * The parts of a composition beyond the clip and its segments (E24, E15, E16),
 * as one JSON object from JS:
 *
 *     { "sources": [{ "video": "vb_1" } | { "image": "/path.jpg" }, …],
 *       "pieces": [0, 1, 2, …],          // per segment: its source (0 = the clip)
 *       "layers": [{ "source": 1, "fromUs": 0, "toUs": 3000000, "sourceInUs": 0,
 *                    "cx": 0.8, "cy": 0.2, "w": 0.3, "rotation": 0,
 *                    "sourceRect": [x, y, w, h], "shape": "rect" | "round" | "circle",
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
  ColourSpec colour;
  bool empty() const {
    return sources.empty() && pieces.empty() && layers.empty() && !colour.any();
  }
};

/** Parses one look (`segments[i]` / `layers[i]` colour); `at` names it in errors. */
Status ParseLookJson(const text::JsonValue& v, const std::string& at, size_t lutCount,
                     LookSpec* out);

/** Parses the JSON (empty = no composition parts); `VIDEO_INVALID_ARGUMENT` naming the field. */
Status ParseCompositionJson(const std::string& json, CompositionSpec* out);

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
