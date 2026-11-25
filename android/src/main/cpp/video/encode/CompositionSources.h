#pragma once

#include <memory>
#include <string>
#include <vector>

#include "VideoEntry.h"
#include "VideoTypes.h"
#include "compose/CompositionSpec.h"
#include "compose/DecoderBudget.h"
#include "compose/GpuDevice.h"
#include "compose/ImageDecode.h"
#include "compose/LutTextures.h"
#include "compose/SceneBuilder.h"
#include "encode/ExportPlan.h"
#include "mix/AudioMixer.h"

namespace sherpa_onnx {
namespace video {

/**
 * E24 / E15 / E16: a composition's sources resolved for export, stills,
 * thumbnails and the preview. Source 0 is the export's clip; source k >= 1 is
 * `spec.sources[k - 1]`: an offline video buffer (its entry) or an image file.
 */
struct LoadedComposition {
  compose::CompositionSpec spec;
  /** One per source (0 = the clip); null for images. */
  std::vector<std::shared_ptr<VideoEntry>> videos;
  /** One per source: the buffer id ("" for images). */
  std::vector<std::string> ids;
  /**
   * Images decoded ahead (the preview decodes them while their files are open,
   * in `SetComposition`); empty or null entries are decoded from their path.
   */
  std::vector<std::shared_ptr<const compose::DecodedImage>> images;

  size_t sourceCount() const { return videos.size(); }
  bool hasLayersOrSources() const { return sourceCount() > 1 || !spec.layers.empty(); }
};

/**
 * Parses `json` (`compose::ParseCompositionJson`) and resolves its sources:
 * every video an offline buffer with a timeline (`VIDEO_BUFFER_NOT_FOUND`,
 * `VIDEO_INVALID_ARGUMENT` otherwise). An empty `json` is the clip alone.
 */
Status LoadComposition(const std::string& json, const std::shared_ptr<VideoEntry>& main,
                       const std::string& mainId, LoadedComposition* out);

/**
 * The plan of `ranges` (segments of the export's options, or one range) with
 * each segment's source from `spec.pieces`, on whole frames of `fps` (each
 * piece on its own source's timeline).
 */
Status BuildLoadedPlan(const LoadedComposition& loaded, std::vector<ExportRange> ranges, int fps,
                       ExportPlan* plan);

/** Per source: its timeline (null for images). */
std::vector<const Timeline*> LoadedTimelines(const LoadedComposition& loaded);

/** Textures of a composition's images, released through the device. */
struct SourceTextures {
  compose::GpuDevice* device = nullptr;
  std::vector<uint32_t> textures;
  SourceTextures() = default;
  SourceTextures(const SourceTextures&) = delete;
  SourceTextures& operator=(const SourceTextures&) = delete;
  ~SourceTextures() { Release(); }
  void Release() {
    if (device != nullptr) {
      for (uint32_t t : textures) device->ReleaseTexture(t);
    }
    textures.clear();
  }
};

/**
 * Adds the sources and the layers to `in` (after `compose::MainInput`): the
 * videos' track descriptions, every image decoded natively (EXIF orientation
 * applied, at most the canvas' longer side) and uploaded once into `textures`.
 * `in->output` must be set (`SetOutputColour`) before `Composition::Prepare`.
 */
Status AddLoadedSources(const LoadedComposition& loaded, int canvasWidth, int canvasHeight,
                        SourceTextures* textures, compose::CompositionInput* in);

/**
 * E25: the composition's colour on `in` (after `AddLoadedSources` and
 * `MainInput`): the LUT files parsed and uploaded into `luts` (which must
 * outlive the composition), each segment's and layer's look as its
 * `ColorOps`. `VIDEO_INVALID_ARGUMENT` for a bad LUT file or a look count
 * that is not one per segment.
 */
Status ApplyLoadedColour(const LoadedComposition& loaded, compose::LutTextures* luts,
                         compose::CompositionInput* in);

/** True when `entry` has a decodable audio track with samples. */
bool SourceHasAudio(const std::shared_ptr<VideoEntry>& entry);

/**
 * E24: the composition's own sound on `plan` (`mix::CompositionMixPlan`): each
 * piece from its source's track, each video layer with its volume. The export
 * and the preview both play this plan.
 */
mix::MixPlan CompositionTrackMix(const LoadedComposition& loaded, const ExportPlan& plan, int rate,
                                 int channels);

/** Decodes every image source into `loaded->images` for a canvas of w x h. */
Status DecodeLoadedImages(LoadedComposition* loaded, int canvasWidth, int canvasHeight);

/** The stream a video source decodes (for the decoder budget). */
compose::DecodeStream StreamOf(const VideoTrackInfo& track);

/**
 * The decoders a composition runs, one per used video source, each open from
 * `leadFrames` before its first frame to its last (`Composition::SourceSpan`),
 * planned against the decoder budget.
 */
Status PlanCompositionDecoders(const compose::Composition& comp, const LoadedComposition& loaded,
                               int64_t leadFrames, std::vector<compose::SourceUse>* uses,
                               compose::DecoderPlan* plan);

}  // namespace video
}  // namespace sherpa_onnx
