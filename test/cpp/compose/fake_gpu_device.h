#pragma once

// A recording GpuDevice for host tests: checks handle lifetimes, records the
// command stream, completes fences only when the test says so, and reads back
// the clear colour of a target (its RGBA8 bytes, as many per pixel as the
// target's format has). No pixels are rendered.

#include <algorithm>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "compose/GpuDevice.h"

namespace sherpa_onnx {
namespace video {
namespace compose {
namespace test {

class FakeGpuDevice : public GpuDevice {
 public:
  explicit FakeGpuDevice(GpuCaps caps = {}) : caps_(caps) {}

  const GpuCaps& caps() const override { return caps_; }

  Result<uint32_t> CreateTexture(const TextureDesc& desc) override {
    Result<uint32_t> r;
    if (desc.width <= 0 || desc.height <= 0) {
      r.status = Status::Fail(kErrInvalidArgument, "texture size");
      return r;
    }
    r.value = ++next_;
    textures_[r.value] = desc;
    log.push_back("texture " + std::to_string(r.value));
    return r;
  }
  Status UploadTexture(uint32_t texture, const TextureUpload& u) override {
    if (!textures_.count(texture) || u.data == nullptr) {
      return Fail("upload to a missing texture");
    }
    log.push_back("upload " + std::to_string(texture));
    return Status::Ok();
  }
  Result<uint32_t> ImportExternal(const ExternalImageDesc& desc) override {
    TextureDesc t;
    t.type = TextureType::External;
    t.format = desc.format;
    t.width = desc.width;
    t.height = desc.height;
    return CreateTexture(t);
  }
  void ReleaseTexture(uint32_t texture) override {
    if (textures_.erase(texture) == 0) {
      errors.push_back("double release of texture " + std::to_string(texture));
    }
    released.push_back(texture);
  }
  Result<uint32_t> CreateRenderTarget(uint32_t texture) override {
    Result<uint32_t> r;
    auto it = textures_.find(texture);
    if (it == textures_.end() || !it->second.renderable) {
      r.status = Fail("render target on a missing or non-renderable texture");
      return r;
    }
    r.value = ++next_;
    targets_[r.value] = Target{texture, {}};
    return r;
  }
  void ReleaseRenderTarget(uint32_t target) override { targets_.erase(target); }
  Result<uint32_t> CreatePipeline(const PipelineDesc& desc) override {
    Result<uint32_t> r;
    r.value = ++next_;
    pipelines_[r.value] = desc;
    ++pipelinesCreated;
    return r;
  }
  void ReleasePipeline(uint32_t pipeline) override { pipelines_.erase(pipeline); }

  Status BeginPass(uint32_t target, const ClearColor* clear) override {
    if (pass_ != 0) {
      return Fail("nested pass");
    }
    auto it = targets_.find(target);
    if (it == targets_.end()) {
      return Fail("pass on a missing target");
    }
    pass_ = target;
    if (clear) {
      it->second.clear = *clear;
    }
    log.push_back("pass " + std::to_string(target));
    return Status::Ok();
  }
  Status DrawQuad(const DrawQuadCmd& cmd) override {
    if (pass_ == 0) {
      return Fail("draw outside a pass");
    }
    if (!pipelines_.count(cmd.pipeline)) {
      return Fail("draw with a missing pipeline");
    }
    for (int i = 0; i < cmd.textureCount; ++i) {
      // 0 = the backend's dummy for a declared slot (DrawQuadCmd contract).
      if (cmd.textures[i] != 0 && !textures_.count(cmd.textures[i])) {
        return Fail("draw samples a released texture");
      }
    }
    log.push_back("draw " + std::to_string(cmd.pipeline));
    return Status::Ok();
  }
  Status EndPass() override {
    if (pass_ == 0) {
      return Fail("end without a pass");
    }
    pass_ = 0;
    return Status::Ok();
  }
  Result<FenceValue> Submit() override {
    Result<FenceValue> r;
    r.value = ++submitted_;
    for (auto& rb : readbacks_) {
      if (rb.second.fence == 0) {
        rb.second.fence = r.value;
      }
    }
    log.push_back("submit " + std::to_string(r.value));
    return r;
  }
  bool IsComplete(FenceValue fence) override { return fence <= completed_; }
  Status Wait(FenceValue fence, int64_t) override {
    if (fence > submitted_) {
      return Fail("wait for a fence never submitted");
    }
    ++waits;
    completed_ = std::max(completed_, fence);
    return Status::Ok();
  }
  Result<uint32_t> RequestReadback(uint32_t target, const RectI& rect) override {
    Result<uint32_t> r;
    auto it = targets_.find(target);
    if (it == targets_.end()) {
      r.status = Fail("readback of a missing target");
      return r;
    }
    r.value = ++next_;
    const auto tex = textures_.find(it->second.texture);
    const int bpp = tex == textures_.end() ? 4 : BytesPerPixel(tex->second.format);
    readbacks_[r.value] = Readback{0, rect, it->second.clear, bpp};
    log.push_back("readback " + std::to_string(target));
    return r;
  }
  Status ReadPixels(uint32_t readback, void* dst, size_t stride) override {
    auto it = readbacks_.find(readback);
    if (it == readbacks_.end()) {
      return Fail("unknown readback");
    }
    if (it->second.fence == 0 || !IsComplete(it->second.fence)) {
      return Status::Fail(kErrTryAgain, "readback in flight");
    }
    const ClearColor& c = it->second.clear;
    const uint8_t px[4] = {To8(c.r), To8(c.g), To8(c.b), To8(c.a)};
    auto* out = static_cast<uint8_t*>(dst);
    const int bpp = it->second.bpp;
    for (int y = 0; y < it->second.rect.height; ++y) {
      for (int x = 0; x < it->second.rect.width; ++x) {
        for (int b = 0; b < bpp; ++b) {
          out[y * stride + x * bpp + b] = px[b % 4];
        }
      }
    }
    readbacks_.erase(it);
    return Status::Ok();
  }

  /** Test control: the GPU finished everything up to `fence`. */
  void CompleteUpTo(FenceValue fence) { completed_ = std::max(completed_, fence); }
  size_t liveTextures() const { return textures_.size(); }
  size_t livePipelines() const { return pipelines_.size(); }
  ShaderProgram programOf(uint32_t pipeline) const { return pipelines_.at(pipeline).program; }
  /** Pipelines created so far, including released ones. */
  int pipelinesCreated = 0;

  std::vector<std::string> log;
  std::vector<std::string> errors;
  std::vector<uint32_t> released;
  /** Blocking `Wait` calls. */
  int waits = 0;
  FenceValue submitted() const { return submitted_; }
  size_t pendingReadbacks() const { return readbacks_.size(); }

 private:
  struct Target {
    uint32_t texture = 0;
    ClearColor clear;
  };
  struct Readback {
    FenceValue fence = 0;
    RectI rect;
    ClearColor clear;
    int bpp = 4;
  };
  static uint8_t To8(float v) {
    return static_cast<uint8_t>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f);
  }
  Status Fail(const std::string& what) {
    errors.push_back(what);
    return Status::Fail(kErrInvalidState, what);
  }

  GpuCaps caps_;
  uint32_t next_ = 0;
  uint32_t pass_ = 0;
  FenceValue submitted_ = 0;
  FenceValue completed_ = 0;
  std::map<uint32_t, TextureDesc> textures_;
  std::map<uint32_t, Target> targets_;
  std::map<uint32_t, PipelineDesc> pipelines_;
  std::map<uint32_t, Readback> readbacks_;
};

}  // namespace test
}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
