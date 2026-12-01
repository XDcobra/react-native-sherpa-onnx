#include "compose/Renderer.h"

#include "compose/BlurPlan.h"

#include <string>

#include "compose/CanvasFormat.h"
#include "compose/ShaderUniforms.h"

namespace sherpa_onnx {
namespace video {
namespace compose {

namespace {

Status Invalid(const std::string& what) { return Status::Fail(kErrInvalidArgument, what); }

/** Bindings 3 (3D LUT) and 4 (1D LUT) of the draw program; 0 = the backend's dummy. */
void BindLutTextures(const ColorStageDesc& c, DrawQuadCmd* cmd) {
  const bool on = c.lutMode != LutMode::None && c.ops.lut.enabled;
  cmd->textures[1] = on && c.ops.lut.size3d >= 2 ? c.ops.lut.texture3d : 0;
  cmd->textures[2] = on && c.ops.lut.size1d >= 2 ? c.ops.lut.texture1d : 0;
}

}  // namespace

Renderer::Renderer(GpuDevice* device) : device_(device) {}

Renderer::~Renderer() {
  for (auto& p : pool_) {
    ReleaseTarget(&p.t);
  }
  for (auto& kv : pipelines_) {
    device_->ReleasePipeline(kv.second);
  }
}

Result<TargetTexture> Renderer::CreateTarget(int width, int height, TextureFormat format) {
  Result<TargetTexture> r;
  TextureDesc d;
  d.format = format;
  d.width = width;
  d.height = height;
  d.renderable = true;
  auto tex = device_->CreateTexture(d);
  if (!tex.ok()) {
    r.status = tex.status;
    return r;
  }
  auto rt = device_->CreateRenderTarget(tex.value);
  if (!rt.ok()) {
    device_->ReleaseTexture(tex.value);
    r.status = rt.status;
    return r;
  }
  r.value = {tex.value, rt.value, width, height, format};
  return r;
}

void Renderer::ReleaseTarget(TargetTexture* t) {
  if (t->target != 0) {
    device_->ReleaseRenderTarget(t->target);
  }
  if (t->texture != 0) {
    device_->ReleaseTexture(t->texture);
  }
  *t = {};
}

TextureFormat Renderer::IntermediateFormat(const GpuCaps& caps, TextureFormat canvas,
                                           int sourceBitDepth) {
  if (sourceBitDepth > 8 && canvas == TextureFormat::Rgba8 && HalfFloatRenderable(caps)) {
    return TextureFormat::Rgba16F;
  }
  return canvas;
}

Result<uint32_t> Renderer::Pipeline(ShaderProgram program, TextureFormat target,
                                    BlendMode blend) {
  const auto key = std::make_tuple(static_cast<int>(program), static_cast<int>(target),
                                   static_cast<int>(blend));
  auto it = pipelines_.find(key);
  if (it != pipelines_.end()) {
    Result<uint32_t> r;
    r.value = it->second;
    return r;
  }
  PipelineDesc d;
  d.program = program;
  d.target = target;
  d.blend = blend;
  auto p = device_->CreatePipeline(d);
  if (p.ok()) {
    pipelines_[key] = p.value;
  }
  return p;
}

Result<TargetTexture> Renderer::TakeIntermediate(int width, int height, TextureFormat format) {
  for (auto& p : pool_) {
    if (!p.used && p.t.width == width && p.t.height == height && p.t.format == format) {
      p.used = true;
      Result<TargetTexture> r;
      r.value = p.t;
      return r;
    }
  }
  auto t = CreateTarget(width, height, format);
  if (t.ok()) {
    pool_.push_back({t.value, true});
  }
  return t;
}

Status Renderer::FullTargetPass(const TargetTexture& dst, ShaderProgram program,
                                const void* uniforms, size_t bytes, uint32_t texture) {
  auto pipe = Pipeline(program, dst.format, BlendMode::None);
  if (!pipe.ok()) {
    return pipe.status;
  }
  Status st = device_->BeginPass(dst.target, nullptr);
  if (!st.ok) {
    return st;
  }
  DrawQuadCmd cmd;
  cmd.pipeline = pipe.value;
  cmd.textures[0] = texture;
  cmd.textureCount = 1;
  cmd.uniforms = uniforms;
  cmd.uniformBytes = bytes;
  st = device_->DrawQuad(cmd);
  const Status end = device_->EndPass();
  return st.ok ? end : st;
}

Status Renderer::InputPass(const Draw& d, const FrameBinding& f, const TargetTexture& dst) {
  DrawQuadCmd cmd;
  if (f.external) {
    if (f.planeCount < 1 || f.planes[0] == 0) {
      return Invalid("external frame without a texture");
    }
    if (f.externalMode == ExternalMode::Upload) {
      return Invalid("external frame planned for upload");
    }
    const bool yuvTarget = f.externalMode == ExternalMode::YuvTarget;
    const bool shifted = f.externalChromaShift[0] != 0 || f.externalChromaShift[1] != 0;
    const ExternalUniforms u =
        yuvTarget ? PackExternalYuv(f.externalTransform, f.externalYuv, dst.width, dst.height)
        : shifted ? PackExternalShifted(f.externalTransform, f.externalToCodes, f.externalStream,
                                        f.externalChromaShift[0], f.externalChromaShift[1],
                                        dst.width, dst.height)
                  : PackExternal(f.externalTransform, f.externalUndo, f.externalUndoBias);
    auto pipe = Pipeline(yuvTarget ? ShaderProgram::ExternalYuvToRgb : ShaderProgram::ExternalToRgb,
                         dst.format, BlendMode::None);
    if (!pipe.ok()) {
      return pipe.status;
    }
    Status st = device_->BeginPass(dst.target, nullptr);
    if (!st.ok) {
      return st;
    }
    cmd.pipeline = pipe.value;
    cmd.textures[0] = f.planes[0];
    cmd.textureCount = 1;
    cmd.uniforms = &u;
    cmd.uniformBytes = sizeof(u);
    st = device_->DrawQuad(cmd);
    const Status end = device_->EndPass();
    return st.ok ? end : st;
  }
  if (f.planeCount != 2 || f.planes[0] == 0 || f.planes[1] == 0) {
    return Invalid("video frame needs a Y and a CbCr plane");
  }
  YuvPlaneFormat pf;
  pf.matrix = MatrixCode(f.encoding.matrix);
  pf.range = f.encoding.range;
  pf.bitDepth = f.bitDepth;
  pf.layout = f.layout;
  pf.siting = d.source.color.siting;
  YuvToRgbParams params;
  if (!MakeYuvToRgb(pf, &params)) {
    return Invalid("unsupported plane format (bit depth " + std::to_string(f.bitDepth) + ")");
  }
  const YuvUniforms u = PackYuvToRgb(params, dst.width, dst.height);
  auto pipe = Pipeline(f.integerPlanes ? ShaderProgram::YuvToRgbUint : ShaderProgram::YuvToRgb,
                       dst.format, BlendMode::None);
  if (!pipe.ok()) {
    return pipe.status;
  }
  Status st = device_->BeginPass(dst.target, nullptr);
  if (!st.ok) {
    return st;
  }
  cmd.pipeline = pipe.value;
  cmd.textures[0] = f.planes[0];
  cmd.textures[1] = f.planes[1];
  cmd.textureCount = 2;
  cmd.uniforms = &u;
  cmd.uniformBytes = sizeof(u);
  st = device_->DrawQuad(cmd);
  const Status end = device_->EndPass();
  return st.ok ? end : st;
}

Status Renderer::DrawInto(const TargetTexture& dst, const Draw& d, uint32_t texture,
                          const ClearColor* clear, bool blend) {
  auto pipe = Pipeline(ShaderProgram::Draw, dst.format,
                       blend ? BlendMode::PremultipliedOver : BlendMode::None);
  if (!pipe.ok()) {
    return pipe.status;
  }
  const DrawUniforms u = PackDraw(d, dst.width, dst.height, device_->caps().renderTargetFlipY);
  Status st = device_->BeginPass(dst.target, clear);
  if (!st.ok) {
    return st;
  }
  DrawQuadCmd cmd;
  cmd.pipeline = pipe.value;
  cmd.textures[0] = texture;
  BindLutTextures(d.colour, &cmd);
  cmd.textureCount = 3;
  cmd.uniforms = &u;
  cmd.uniformBytes = sizeof(u);
  st = device_->DrawQuad(cmd);
  const Status end = device_->EndPass();
  return st.ok ? end : st;
}

Result<uint32_t> Renderer::BlurBackgroundTexture(const Scene& scene, uint32_t sourceTexture,
                                                 const TargetTexture& canvas) {
  Result<uint32_t> r;
  const BlurBackground& blur = scene.canvas.background.blur;
  const BlurPlan plan = PlanBlur(canvas.width, canvas.height, blur.radius);
  std::vector<TargetTexture> levels;
  for (size_t i = 0; i < plan.widths.size(); ++i) {
    auto t = TakeIntermediate(plan.widths[i], plan.heights[i], canvas.format);
    if (!t.ok()) {
      r.status = t.status;
      return r;
    }
    levels.push_back(t.value);
  }
  // 1. The picture covering the canvas, at half its size (the colour stage
  //    converts to the output here).
  Draw d;
  d.source = blur.source;
  d.srcRect = blur.srcRect;
  d.dst = blur.dst;
  d.colour = blur.colour;
  const double sx = static_cast<double>(levels[0].width) / canvas.width;
  const double sy = static_cast<double>(levels[0].height) / canvas.height;
  d.dst.cx *= sx;
  d.dst.cy *= sy;
  d.dst.width *= sx;
  d.dst.height *= sy;
  const ClearColor black{0, 0, 0, 1};
  Status st = DrawInto(levels[0], d, sourceTexture, &black, true);
  if (!st.ok) {
    r.status = st;
    return r;
  }
  // 2. Halvings: a bilinear copy at half the size averages 2 x 2.
  const OutputUniforms copy = PackToOutputRgba(Identity3(), Vec3{0, 0, 0});
  for (size_t i = 1; i < levels.size(); ++i) {
    st = FullTargetPass(levels[i], ShaderProgram::ToOutputRgba, &copy, sizeof(copy),
                        levels[i - 1].texture);
    if (!st.ok) {
      r.status = st;
      return r;
    }
  }
  // 3. Gaussian, horizontal into a spare target, vertical back.
  const TargetTexture& last = levels.back();
  auto spare = TakeIntermediate(last.width, last.height, canvas.format);
  if (!spare.ok()) {
    r.status = spare.status;
    return r;
  }
  BlurUniforms h{{1.0f / last.width, 0.0f, static_cast<float>(plan.sigmaX),
                  static_cast<float>(plan.tapsX)}};
  st = FullTargetPass(spare.value, ShaderProgram::Blur, &h, sizeof(h), last.texture);
  if (!st.ok) {
    r.status = st;
    return r;
  }
  BlurUniforms v{{0.0f, 1.0f / last.height, static_cast<float>(plan.sigmaY),
                  static_cast<float>(plan.tapsY)}};
  st = FullTargetPass(last, ShaderProgram::Blur, &v, sizeof(v), spare.value.texture);
  if (!st.ok) {
    r.status = st;
    return r;
  }
  r.value = last.texture;
  return r;
}

Status Renderer::Render(const Scene& scene, const FrameLookup& frames,
                        const TargetTexture& canvas) {
  if (canvas.width != scene.canvas.width || canvas.height != scene.canvas.height) {
    return Invalid("canvas target " + std::to_string(canvas.width) + "x" +
                   std::to_string(canvas.height) + " for a scene of " +
                   std::to_string(scene.canvas.width) + "x" +
                   std::to_string(scene.canvas.height));
  }
  const bool blurred = scene.canvas.background.kind == BackgroundKind::Blur;
  if (blurred && (scene.canvas.background.blur.source.kind != DrawKind::Video ||
                  scene.canvas.background.blur.radius <= 0)) {
    return Invalid("a blur background needs a video source and a radius");
  }
  for (auto& p : pool_) {
    p.used = false;
  }

  if (text_ != nullptr) {
    text_->BeginScene();
  }
  // 1. Input passes: one RGB intermediate per distinct frame.
  std::map<const FrameBinding*, uint32_t> done;
  auto inputFor = [&](const Draw& d, uint32_t* texture) -> Status {
    if (d.source.kind != DrawKind::Video) {
      uint32_t tex = d.source.texture;
      if (tex == 0 && d.source.kind == DrawKind::Text) {
        if (text_ == nullptr) {
          return Invalid("text draw without a text provider");
        }
        std::string error;
        tex = text_->TextureFor(d.text.runId, d.text.layer, &error);
        if (tex == 0) {
          return Invalid("text " + std::to_string(d.text.runId) + ": " +
                         (error.empty() ? "no bitmap" : error));
        }
      }
      if (tex == 0) {
        return Invalid("image draw without a texture");
      }
      *texture = tex;
      return Status::Ok();
    }
    const FrameBinding* f = frames ? frames(d) : nullptr;
    if (f == nullptr) {
      return Invalid("no frame bound for video frame " + std::to_string(d.source.frameIndex));
    }
    auto it = done.find(f);
    if (it != done.end()) {
      *texture = it->second;
      return Status::Ok();
    }
    if (d.source.width <= 0 || d.source.height <= 0) {
      return Invalid("video draw without a source size");
    }
    auto inter = TakeIntermediate(d.source.width, d.source.height,
                                  IntermediateFormat(device_->caps(), canvas.format,
                                                     f->bitDepth));
    if (!inter.ok()) {
      return inter.status;
    }
    Status st = InputPass(d, *f, inter.value);
    if (!st.ok) {
      return st;
    }
    done[f] = inter.value.texture;
    *texture = inter.value.texture;
    return Status::Ok();
  };
  std::vector<uint32_t> sourceTex(scene.draws.size(), 0);
  for (size_t i = 0; i < scene.draws.size(); ++i) {
    Status st = inputFor(scene.draws[i], &sourceTex[i]);
    if (!st.ok) {
      return st;
    }
  }

  // 2. The background: the clear colour, or the blurred copy of a frame.
  const Rgba& bg = scene.canvas.background.color;
  const ClearColor clear{static_cast<float>(bg.r * bg.a), static_cast<float>(bg.g * bg.a),
                         static_cast<float>(bg.b * bg.a), static_cast<float>(bg.a)};
  Status st = Status::Ok();
  if (blurred) {
    Draw bd;
    bd.source = scene.canvas.background.blur.source;
    uint32_t tex = 0;
    st = inputFor(bd, &tex);
    if (!st.ok) {
      return st;
    }
    auto blurTex = BlurBackgroundTexture(scene, tex, canvas);
    if (!blurTex.ok()) {
      return blurTex.status;
    }
    const BlurPlan plan =
        PlanBlur(canvas.width, canvas.height, scene.canvas.background.blur.radius);
    Draw fin;
    fin.source.kind = DrawKind::Image;
    fin.source.alpha = AlphaMode::Opaque;
    fin.source.texture = blurTex.value;
    fin.source.width = plan.widths.back();
    fin.source.height = plan.heights.back();
    fin.srcRect = {0, 0, static_cast<double>(fin.source.width),
                   static_cast<double>(fin.source.height)};
    fin.dst.cx = canvas.width / 2.0;
    fin.dst.cy = canvas.height / 2.0;
    fin.dst.width = canvas.width;
    fin.dst.height = canvas.height;
    // Over the cleared canvas: opaque, so the blend is a copy.
    st = DrawInto(canvas, fin, blurTex.value, &clear, true);
    if (!st.ok) {
      return st;
    }
  }

  // 3. The draws back to front over the background.
  st = device_->BeginPass(canvas.target, blurred ? nullptr : &clear);
  if (!st.ok) {
    return st;
  }
  const bool flip = device_->caps().renderTargetFlipY;
  for (size_t i = 0; i < scene.draws.size() && st.ok; ++i) {
    const Draw& d = scene.draws[i];
    if (d.dst.width <= 0 || ResolvedHeight(d.dst, d.srcRect) <= 0 || d.srcRect.w <= 0 ||
        d.srcRect.h <= 0 || d.opacity <= 0) {
      continue;
    }
    auto pipe = Pipeline(ShaderProgram::Draw, canvas.format, BlendMode::PremultipliedOver);
    if (!pipe.ok()) {
      st = pipe.status;
      break;
    }
    const DrawUniforms u = PackDraw(d, canvas.width, canvas.height, flip);
    DrawQuadCmd cmd;
    cmd.pipeline = pipe.value;
    cmd.textures[0] = sourceTex[i];
    BindLutTextures(d.colour, &cmd);
    cmd.textureCount = 3;
    cmd.uniforms = &u;
    cmd.uniformBytes = sizeof(u);
    st = device_->DrawQuad(cmd);
  }
  const Status end = device_->EndPass();
  if (!st.ok) {
    return st;
  }
  if (!end.ok) {
    return end;
  }

  // Intermediates not used for a while are dropped, so a size change does
  // not keep the old ones alive.
  for (size_t i = pool_.size(); i-- > 0;) {
    if (!pool_[i].used) {
      ReleaseTarget(&pool_[i].t);
      pool_.erase(pool_.begin() + static_cast<long>(i));
    }
  }
  return Status::Ok();
}

Status Renderer::ToOutputPlanes(const TargetTexture& canvas, const OutputColor& output,
                                const TargetTexture& y, const TargetTexture& uv) {
  if (y.width != canvas.width || y.height != canvas.height ||
      uv.width != (canvas.width + 1) / 2 || uv.height != (canvas.height + 1) / 2) {
    return Invalid("output planes do not match the canvas size");
  }
  YuvPlaneFormat pf;
  pf.matrix = output.matrix;
  pf.range = output.range;
  pf.bitDepth = output.bitDepth;
  pf.layout = output.bitDepth > 8 ? PlaneLayout::Msb16 : PlaneLayout::Unorm8;
  pf.siting = output.siting;
  RgbToYuvParams params;
  if (!MakeRgbToYuv(pf, &params)) {
    return Invalid("unsupported output format (matrix " + std::to_string(output.matrix) + ")");
  }
  const OutputUniforms u = PackToOutput(params, canvas.width, canvas.height);
  Status st = FullTargetPass(y, ShaderProgram::ToOutputY, &u, sizeof(u), canvas.texture);
  if (!st.ok) {
    return st;
  }
  return FullTargetPass(uv, ShaderProgram::ToOutputUv, &u, sizeof(u), canvas.texture);
}

Status Renderer::ToOutputRgba(const TargetTexture& canvas, const Mat3& compensation,
                              const TargetTexture& rgba) {
  return ToOutputRgba(canvas, compensation, Vec3{0, 0, 0}, rgba);
}

Status Renderer::ToOutputRgba(const TargetTexture& canvas, const Mat3& compensation,
                              const Vec3& bias, const TargetTexture& rgba) {
  if (rgba.width != canvas.width || rgba.height != canvas.height) {
    return Invalid("RGBA output does not match the canvas size");
  }
  const OutputUniforms u = PackToOutputRgba(compensation, bias);
  return FullTargetPass(rgba, ShaderProgram::ToOutputRgba, &u, sizeof(u), canvas.texture);
}

bool Renderer::IsIdentityScene(const Scene& scene) {
  if (scene.blank || scene.draws.size() != 1) return false;
  if (scene.canvas.background.kind != BackgroundKind::Color) return false;
  const Draw& d = scene.draws[0];
  if (d.source.kind != DrawKind::Video || d.source.sourceIndex != 0) return false;
  if (d.source.alpha != AlphaMode::Opaque || d.opacity < 1.0) return false;
  if (!d.colour.identity || d.colour.lutMode != LutMode::None) return false;
  if (d.mask.shape != MaskShape::None || d.border.width > 0) return false;
  if (d.dst.rotationDeg != 0 || d.dst.mirror) return false;
  const int w = scene.canvas.width;
  const int h = scene.canvas.height;
  if (w <= 0 || h <= 0 || d.source.width != w || d.source.height != h) return false;
  if (d.srcRect.x != 0 || d.srcRect.y != 0 || d.srcRect.w != w || d.srcRect.h != h) return false;
  return d.dst.cx == w / 2.0 && d.dst.cy == h / 2.0 && d.dst.width == w &&
         ResolvedHeight(d.dst, d.srcRect) == h;
}

Status Renderer::DirectToView(const Scene& scene, const FrameBinding& frame,
                              const TargetTexture& view) {
  if (!IsIdentityScene(scene)) {
    return Invalid("one pass needs an identity scene");
  }
  if (frame.external ? frame.externalMode == ExternalMode::Upload
                     : frame.planeCount != 2 || frame.planes[0] == 0 || frame.planes[1] == 0) {
    return Invalid("one pass needs an external frame or a Y and a CbCr plane");
  }
  // The input pass packs its uniforms (chroma siting) in source pixels; the
  // viewport is the view's own size, so the frame fills the whole view.
  TargetTexture dst = view;
  dst.width = scene.canvas.width;
  dst.height = scene.canvas.height;
  return InputPass(scene.draws[0], frame, dst);
}

Status Renderer::ToViewRgba(const TargetTexture& canvas, const TargetTexture& view) {
  if (canvas.texture == 0 || view.width <= 0 || view.height <= 0) {
    return Invalid("view output needs a canvas and a sized view");
  }
  // The RGBA stage samples the canvas by normalised position, bilinear: any
  // view size scales the whole canvas onto the whole view.
  const OutputUniforms u = PackToOutputRgba(Identity3(), Vec3{0, 0, 0});
  return FullTargetPass(view, ShaderProgram::ToOutputRgba, &u, sizeof(u), canvas.texture);
}

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
