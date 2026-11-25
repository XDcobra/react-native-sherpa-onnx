#pragma once

#include <cstdint>
#include <string>

namespace sherpa_onnx {
namespace video {
namespace preview {

/**
 * Which renderer a preview's picture goes through (G6, `renderer` option).
 *  - `Compositor`: the GPU compositor (`CompositorRenderer`), the picture the
 *    export makes.
 *  - `Legacy`: the renderers from before G6, kept selectable until the
 *    removal gate (P2 G6): Android `MediaCodecSurfaceRenderer` (decoder
 *    straight to the view's surface) / `FfmpegSurfaceRenderer`, iOS
 *    `AVSampleBufferDisplayLayer`.
 *  - `Auto`: the rule below.
 */
enum class RendererMode : uint8_t { Auto = 0, Compositor, Legacy };

inline RendererMode ParseRendererMode(const std::string& s) {
  if (s == "compositor") return RendererMode::Compositor;
  if (s == "legacy") return RendererMode::Legacy;
  return RendererMode::Auto;
}

inline const char* RendererModeName(RendererMode m) {
  switch (m) {
    case RendererMode::Compositor:
      return "compositor";
    case RendererMode::Legacy:
      return "legacy";
    case RendererMode::Auto:
      return "auto";
  }
  return "auto";
}

/** Where the preview runs, for the `Auto` rule. */
enum class PreviewHost : uint8_t { Android, Apple, Other };

/**
 * What only the compositor draws, so `Auto` keeps it (and never hands the
 * view to a legacy renderer, not even on the upload path): a framed picture
 * (E23), texts (E26), and an HDR / Log clip (E25: only the compositor tone
 * maps; a legacy renderer would show the HDR signal as SDR).
 */
inline bool AutoKeepsCompositor(bool framed, bool texts, bool hdrOrLog) {
  return framed || texts || hdrOrLog;
}

/** 1080p at 30 fps, with room for 30.x fps streams. */
inline constexpr double kAutoMaxPixelsPerSecond = 1920.0 * 1080.0 * 30.0 * 1.02;

/**
 * The renderer `Auto` resolves to. The compositor needs a GPU platform
 * (`compose::HasGpuExportPlatform`); without one every mode is `Legacy`.
 *
 * `Auto` is the compositor only where it was measured at least as smooth as
 * the legacy renderer on the same clips, which is where decoded frames reach
 * the GPU without a CPU copy:
 *  - Apple: the compositor (VideoToolbox pixel buffers).
 *  - Android: the compositor where the GPU path has the stream on a hardware
 *    decoder, up to 1080p at 30 fps (`kAutoMaxPixelsPerSecond`); the legacy
 *    renderer for streams whose GPU decode would be the bundled FFmpeg
 *    (`gpuHardwareDecode` false) and above that rate (on the low-end
 *    reference phone the compositor's frame took longer than a 60 fps frame
 *    interval at 1080p and dropped frames the legacy renderer showed).
 *  - Live (recording) buffers: the legacy renderer.
 * A composition is always the compositor (see below).
 * Decided before the decoder opens. After it opened, `Auto`'s compositor
 * still gives way when the decoder's frames would take the plane upload (a
 * hardware decoder whose colour the SurfaceTexture cannot carry, FFmpeg after
 * a decoder switch): `CompositorOptions::zeroCopyOnly`. A compositor that
 * fails to start in `Auto` hands over to the legacy renderer (once per
 * preview); an explicit `Compositor` reports the failure instead.
 * `pixelsPerSecond`: width x height x frame rate of the stream; 0 = unknown.
 */
inline RendererMode ResolveRendererMode(RendererMode requested, PreviewHost host,
                                        bool gpuAvailable, bool gpuHardwareDecode,
                                        bool live = false, double pixelsPerSecond = 0,
                                        bool composition = false) {
  if (!gpuAvailable) return RendererMode::Legacy;
  // E5: segments, blanks and overlays exist only in the compositor. Whatever
  // the request (`Auto` included) a composition is the compositor; the player
  // refuses `Legacy` with a composition, and `Auto`'s other ways to the legacy
  // renderer (the upload path after the open, the hand-over when the compositor
  // fails) do not apply: the preview reports the failure instead.
  if (composition) return RendererMode::Compositor;
  if (requested != RendererMode::Auto) return requested;
  // A live (recording) buffer grows under the compositor's composition,
  // which is rebuilt when a frame falls past it; not measured yet.
  if (live) return RendererMode::Legacy;
  switch (host) {
    case PreviewHost::Apple:
      return RendererMode::Compositor;
    case PreviewHost::Android:
      if (pixelsPerSecond > kAutoMaxPixelsPerSecond) return RendererMode::Legacy;
      return gpuHardwareDecode ? RendererMode::Compositor : RendererMode::Legacy;
    case PreviewHost::Other:
      return RendererMode::Legacy;
  }
  return RendererMode::Legacy;
}

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx
