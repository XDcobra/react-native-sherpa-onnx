#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <map>
#include <tuple>
#include <vector>

#include "compose/ColorMath.h"
#include "compose/GpuDevice.h"
#include "compose/Scene.h"

namespace sherpa_onnx {
namespace video {
namespace compose {

/** A texture together with the render target that draws into it. */
struct TargetTexture {
  uint32_t texture = 0;
  uint32_t target = 0;
  int width = 0;
  int height = 0;
  TextureFormat format = TextureFormat::Rgba8;
};

/** The decoded frame a video draw shows (G3 binds it); null fails the render. */
using FrameLookup = std::function<const FrameBinding*(const Draw&)>;

/**
 * E26: where a text draw's bitmap comes from. The atlas rasterises a text the
 * first time a scene shows it and keeps the textures for later frames.
 */
class TextTextureProvider {
 public:
  virtual ~TextTextureProvider() = default;
  /** Called at the start of every `Render`: textures not used lately may be dropped. */
  virtual void BeginScene() {}
  /** The texture of `layer` of text `runId`; 0 (and `*error`) when it cannot be made. */
  virtual uint32_t TextureFor(uint64_t runId, int layer, std::string* error) = 0;
};

/**
 * Renders a `Scene` through a `GpuDevice`. Backend-independent: everything a
 * backend does differently sits behind `GpuDevice` (and the y flip in
 * `GpuCaps`). Per scene:
 *  1. one input pass per distinct video frame, into an RGB intermediate at the
 *     source's size: `yuv_to_rgb` for planes (`yuv_to_rgb_uint` for integer
 *     planes), the hand-written external stage for an OES texture;
 *  2. the canvas pass: clear to the background (or draw the blurred copy of
 *     a frame, E23), then every draw, blended premultiplied over the canvas
 *     after its colour stage;
 * and on request `to_output`: Y + CbCr planes, or RGBA.
 *
 * The renderer only records commands. The caller submits and owns the fences:
 * leases of the frames it bound go to `InFlightFrames` with that fence. All
 * calls come from the device's thread.
 */
class Renderer {
 public:
  explicit Renderer(GpuDevice* device);
  ~Renderer();
  Renderer(const Renderer&) = delete;
  Renderer& operator=(const Renderer&) = delete;

  GpuDevice* device() const { return device_; }

  /** The source of text bitmaps (E26); not owned, must outlive the renderer's use. */
  void SetTextProvider(TextTextureProvider* provider) { text_ = provider; }
  TextTextureProvider* textProvider() const { return text_; }

  /** A renderable texture and its target. */
  Result<TargetTexture> CreateTarget(int width, int height, TextureFormat format);
  void ReleaseTarget(TargetTexture* target);

  /**
   * Draws `scene` into `canvas`, which has the scene's canvas size. A blur
   * background (E23) is the background frame's copy, blurred (`BlurPlan`); a
   * text draw takes its texture from the text provider.
   */
  Status Render(const Scene& scene, const FrameLookup& frames, const TargetTexture& canvas);

  /**
   * The canvas as Y (R8 / R16, canvas size) and CbCr (RG8 / RG16, half size)
   * planes in `output`'s matrix, range, bit depth and chroma siting. 10-bit
   * planes hold MSB-aligned codes (P010 / x420).
   */
  Status ToOutputPlanes(const TargetTexture& canvas, const OutputColor& output,
                        const TargetTexture& y, const TargetTexture& uv);

  /** The canvas as RGBA, pre-compensated by `compensation` (identity: as is). */
  Status ToOutputRgba(const TargetTexture& canvas, const Mat3& compensation,
                      const TargetTexture& rgba);
  /**
   * The same with a bias: `rgb' = compensation * rgb + bias` (G4: a probed
   * Surface encoder whose conversion differs from the declared output,
   * `PlanEncoderCompensation`).
   */
  Status ToOutputRgba(const TargetTexture& canvas, const Mat3& compensation, const Vec3& bias,
                      const TargetTexture& rgba);

  /**
   * G6 preview: the canvas as RGBA scaled onto `view` (a window or drawable
   * of any size; the whole canvas fills the whole view, filtered bilinearly).
   * The encoder outputs keep the exact-size `ToOutputRgba`.
   */
  Status ToViewRgba(const TargetTexture& canvas, const TargetTexture& view);

  /**
   * True when the canvas of `scene` is exactly one frame of the clip: one
   * opaque video draw of the main source that fills the canvas without crop,
   * scaling, rotation, mirror, mask, border, opacity, colour stage or LUT, over
   * a plain background. Then `Render` + `ToViewRgba` and `DirectToView` show
   * the same picture.
   */
  static bool IsIdentityScene(const Scene& scene);

  /**
   * The preview of an identity scene in one pass: the bound frame (an
   * external SurfaceTexture image, or the Y and CbCr planes of a decoded
   * pixel buffer) converted to RGB straight onto `view`, scaled onto the
   * whole view, instead of the input pass, the canvas pass and the view pass.
   * The canvas is not drawn; a caller that needs it (a capture) renders it
   * with `Render`.
   */
  Status DirectToView(const Scene& scene, const FrameBinding& frame, const TargetTexture& view);

  /**
   * Format of a video source's RGB intermediate: the canvas format, except
   * that a 10-bit source on an 8-bit canvas keeps RGBA16F where it is
   * renderable (no rounding to 8 bits before the draw's filtering).
   */
  static TextureFormat IntermediateFormat(const GpuCaps& caps, TextureFormat canvas,
                                          int sourceBitDepth);

  /** Intermediates kept for reuse (tests). */
  size_t pooledIntermediates() const { return pool_.size(); }

 private:
  struct Pooled {
    TargetTexture t;
    bool used = false;
  };

  Result<uint32_t> Pipeline(ShaderProgram program, TextureFormat target, BlendMode blend);
  Result<TargetTexture> TakeIntermediate(int width, int height, TextureFormat format);
  Status InputPass(const Draw& draw, const FrameBinding& frame, const TargetTexture& dst);
  Status FullTargetPass(const TargetTexture& dst, ShaderProgram program, const void* uniforms,
                        size_t bytes, uint32_t texture);
  /** One draw into `dst` (a pass of its own, optionally clearing first). */
  Status DrawInto(const TargetTexture& dst, const Draw& d, uint32_t texture,
                  const ClearColor* clear, bool blend);
  /** The blur background (E23): its passes, returning the blurred texture. */
  Result<uint32_t> BlurBackgroundTexture(const Scene& scene, uint32_t sourceTexture,
                                         const TargetTexture& canvas);

  GpuDevice* device_;
  TextTextureProvider* text_ = nullptr;
  std::map<std::tuple<int, int, int>, uint32_t> pipelines_;
  std::vector<Pooled> pool_;
};

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
