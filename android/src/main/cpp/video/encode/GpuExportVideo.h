#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "VideoEntry.h"
#include "encode/CompositionSources.h"
#include "encode/ExportAudio.h"
#include "encode/ExportPlan.h"
#include "encode/VideoExportSession.h"

namespace sherpa_onnx {
namespace video {

/**
 * The picture side of an export on the GPU compositor (G5): plan ->
 * `SceneBuilder` -> renderer -> encoder input, pipelined, then muxed with the
 * sound and the text tracks. `VideoExportSession::Run` prepares the plan
 * (snapped to frames) and the sound, then hands over here.
 *
 * Per output frame: the scene of that frame (the clip's frame or a blank,
 * rotated / mirrored / scaled to the output size, the E3 overlays on top), the
 * decoded frame bound to the GPU (SurfaceTexture, VideoToolbox pixel buffer or
 * plane upload), the render, `to_output` into the encoder's input (its
 * Surface, its pool, or readback into NV12 buffers) and the encoder's packets
 * into the muxer. Decoding runs ahead on its own thread; up to the sink's
 * depth of frames are between the GPU and the encoder.
 */
struct GpuExportJob {
  std::string bufferId;
  std::shared_ptr<VideoEntry> entry;
  std::string outPath;
  std::string format;
  VideoExportOptions* opts = nullptr;
  /** As `BuildLoadedPlan` made it, snapped to frames (each piece on its source). */
  const ExportPlan* plan = nullptr;
  /** E24: the composition's sources and layers (source 0 = `entry`). */
  const LoadedComposition* loaded = nullptr;
  int fps = 30;
  /** The export's sound, or null (video only). */
  ExportPcmSource* pcm = nullptr;
  std::atomic<bool>* cancel = nullptr;
  /** Output time encoded so far, and the phase (video, then finishing). */
  std::function<void(int64_t encodedUs, ExportPhase phase)> progress;
};

Status RunGpuExportVideo(const GpuExportJob& job);

/**
 * `getExportOutputSize` (E23): the size of an export of `maxSide` and the
 * canvas of `framing` (the wire format of `compose::ParseFraming`) for the clip
 * of the buffer: the very function the export's encoder is configured with.
 */
Status ComputeExportOutputSize(const std::string& bufferId, int maxSide,
                               const std::vector<double>& framing, int* w, int* h);

/**
 * `exportVideoFrame` (G5): the composited still at output time `ptsUs` of the
 * composition `opts` describes (`segments` or `fromUs` / `toUs`, `overlays`,
 * `maxSide`), rendered on the GPU at the output size (`StillReadback`) and
 * put into a new image buffer as RGB (one frame). The frame is the one an
 * export of the same options shows at `ptsUs` (the midpoint rule on the
 * output timeline).
 */
Status RenderGpuExportStill(const std::string& bufferId, int64_t ptsUs,
                            VideoExportOptions& opts, std::string* imageBufferId);

/** What `RenderGpuThumbnails` made. */
struct GpuThumbnails {
  /** One offline image buffer, frame i = the thumbnail of `timesUs[i]` (RGB). */
  std::string imageBufferId;
  int width = 0;
  int height = 0;
  /** Per thumbnail: the output frame's time, the source frame (-1: a blank) and its pts. */
  std::vector<int64_t> outPtsUs;
  std::vector<int64_t> sourceFrames;
  std::vector<int64_t> sourcePtsUs;
  std::string renderer;
  std::string decodePath;
  /** Wall time of the batch, ms. */
  double renderMs = 0;
};

/**
 * Timeline thumbnails (G6, for P10's strip): the composition's frames at the
 * output times `timesUs` (the export's frame rule, as `exportVideoFrame`), each
 * rendered small on the GPU at `opts.maxSide` (the composition's size scaled
 * to it) and read back, into one image buffer. One device and one decode
 * session for the whole batch: the source frames are decoded ahead in the
 * order asked (forward reads, a seek only where the times jump back or past a
 * GOP). Without a composition the times are clip times. Overlays are not
 * drawn. `VIDEO_FRAME_OUT_OF_RANGE` for a time outside the composition.
 */
Status RenderGpuThumbnails(const std::string& bufferId, const std::vector<int64_t>& timesUs,
                           VideoExportOptions& opts, GpuThumbnails* out);

}  // namespace video
}  // namespace sherpa_onnx
