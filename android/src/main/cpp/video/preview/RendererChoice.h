#pragma once

#include <cstdint>
#include <string>

namespace sherpa_onnx {
namespace video {
namespace preview {

/**
 * Which renderer a preview's picture goes through (`renderer` option).
 *  - `Compositor`: the GPU compositor (`CompositorRenderer`), the picture the
 *    export makes: compositions, texts, canvas / fit / crop, HDR / Log tone
 *    mapping, `captureFrame`.
 *  - `Platform`: the decoder straight into the platform's video layer, no
 *    compositing: Android `SurfaceCodecRenderer` (MediaCodec into the view's
 *    surface, FFmpeg frames as the fallback), iOS VideoToolbox into an
 *    `AVSampleBufferDisplayLayer`. Hardware and software decode, the lowest
 *    cost.
 *  - `Auto`: the rule below.
 */
enum class RendererMode : uint8_t { Auto = 0, Compositor, Platform };

inline RendererMode ParseRendererMode(const std::string& s) {
  if (s == "compositor") return RendererMode::Compositor;
  if (s == "platform") return RendererMode::Platform;
  return RendererMode::Auto;
}

inline const char* RendererModeName(RendererMode m) {
  switch (m) {
    case RendererMode::Compositor:
      return "compositor";
    case RendererMode::Platform:
      return "platform";
    case RendererMode::Auto:
      return "auto";
  }
  return "auto";
}

/**
 * Whether the platform renderer turns a mirrored clip (a clip whose display
 * matrix flips it). The iOS display layer does; Android's MediaCodec surface
 * takes a rotation only, so there a mirrored clip needs the compositor.
 */
#if defined(__ANDROID__)
inline constexpr bool kPlatformRendererMirrors = false;
#else
inline constexpr bool kPlatformRendererMirrors = true;
#endif

/**
 * What only the compositor draws, so `Auto` keeps it: a framed picture
 * (canvas / fit / crop), texts, an HDR / Log clip (only the compositor tone
 * maps; the platform layer would show the HDR signal as SDR),
 * `dynamicRange: 'keepHdr'` (only the compositor's EDR layer carries it) and a
 * mirrored clip where the platform renderer cannot mirror
 * (`needsMirror` = mirrored and `!kPlatformRendererMirrors`).
 * A composition is another one; `ResolveRendererMode` takes it as its own
 * argument because the player refuses `Platform` with it.
 */
inline bool AutoKeepsCompositor(bool framed, bool texts, bool hdrOrLog, bool keepHdr = false,
                                bool needsMirror = false) {
  return framed || texts || hdrOrLog || keepHdr || needsMirror;
}

/**
 * The renderer a preview uses. The compositor needs a GPU platform
 * (`compose::HasGpuExportPlatform`); without one every mode is `Platform`.
 * A composition is the compositor whatever the request (the player refuses
 * `Platform` with one). An explicit mode stands. `Auto` is `Platform` (the
 * cheapest picture, hardware and software decode) unless a compositor-only
 * feature is in use (`compositorOnly`, see `AutoKeepsCompositor`).
 * A compositor that fails to start in `Auto` hands the view over to the
 * platform renderer (once per preview); an explicit `Compositor` reports the
 * failure instead.
 */
inline RendererMode ResolveRendererMode(RendererMode requested, bool gpuAvailable,
                                        bool compositorOnly = false, bool composition = false) {
  if (!gpuAvailable) return RendererMode::Platform;
  if (composition) return RendererMode::Compositor;
  if (requested != RendererMode::Auto) return requested;
  return compositorOnly ? RendererMode::Compositor : RendererMode::Platform;
}

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx
