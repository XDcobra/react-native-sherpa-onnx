#include "compose/Renderer.h"

#include <string>

#include "compose/CanvasFormat.h"
#include "compose/ShaderUniforms.h"

namespace sherpa_onnx {
namespace video {
namespace compose {

namespace {

Status Invalid(const std::string& what) { return Status::Fail(kErrInvalidArgument, what); }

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

Status Renderer::Render(const Scene& scene, const FrameLookup& frames,
                        const TargetTexture& canvas) {
  if (canvas.width != scene.canvas.width || canvas.height != scene.canvas.height) {
    return Invalid("canvas target " + std::to_string(canvas.width) + "x" +
                   std::to_string(canvas.height) + " for a scene of " +
                   std::to_string(scene.canvas.width) + "x" +
                   std::to_string(scene.canvas.height));
  }
  if (scene.canvas.background.kind != BackgroundKind::Color) {
    return Invalid("blur backgrounds are not supported yet (E23)");
  }
  for (auto& p : pool_) {
    p.used = false;
  }

  if (text_ != nullptr) {
    text_->BeginScene();
  }
  // 1. Input passes: one RGB intermediate per distinct frame.
  std::vector<uint32_t> sourceTex(scene.draws.size(), 0);
  std::map<const FrameBinding*, uint32_t> done;
  for (size_t i = 0; i < scene.draws.size(); ++i) {
    const Draw& d = scene.draws[i];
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
      sourceTex[i] = tex;
      continue;
    }
    const FrameBinding* f = frames ? frames(d) : nullptr;
    if (f == nullptr) {
      return Invalid("no frame bound for video frame " + std::to_string(d.source.frameIndex));
    }
    auto it = done.find(f);
    if (it != done.end()) {
      sourceTex[i] = it->second;
      continue;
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
    sourceTex[i] = inter.value.texture;
  }

  // 2. The canvas: background, then the draws back to front.
  const Rgba& bg = scene.canvas.background.color;
  const ClearColor clear{static_cast<float>(bg.r * bg.a), static_cast<float>(bg.g * bg.a),
                         static_cast<float>(bg.b * bg.a), static_cast<float>(bg.a)};
  Status st = device_->BeginPass(canvas.target, &clear);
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
    cmd.textures[1] = d.colour.ops.lut.enabled ? d.colour.ops.lut.texture : 0;
    cmd.textureCount = 2;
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
