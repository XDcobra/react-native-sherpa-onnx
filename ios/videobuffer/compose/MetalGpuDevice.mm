#import "MetalGpuDevice.h"

#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <tuple>
#include <vector>

#include "compose/ShaderPrograms.h"
#include "compose/ShaderUniforms.h"

namespace sherpa_onnx {
namespace video {
namespace compose {

namespace {

using shaders::BindingKind;
using shaders::ShaderSource;

Status Fail(const std::string& what) { return Status::Fail(kErrInvalidArgument, what); }

MTLPixelFormat PixelFormat(TextureFormat f) {
  switch (f) {
    case TextureFormat::Rgba8:
      return MTLPixelFormatRGBA8Unorm;
    case TextureFormat::Rgba16F:
      return MTLPixelFormatRGBA16Float;
    case TextureFormat::Rgb10A2:
      return MTLPixelFormatRGB10A2Unorm;
    case TextureFormat::R8:
      return MTLPixelFormatR8Unorm;
    case TextureFormat::Rg8:
      return MTLPixelFormatRG8Unorm;
    case TextureFormat::R16:
      return MTLPixelFormatR16Unorm;
    case TextureFormat::Rg16:
      return MTLPixelFormatRG16Unorm;
    case TextureFormat::R16Uint:
      return MTLPixelFormatR16Uint;
    case TextureFormat::Rg16Uint:
      return MTLPixelFormatRG16Uint;
  }
  return MTLPixelFormatInvalid;
}

class MetalGpuDevice final : public GpuDevice {
 public:
  Status Init() {
    device_ = MTLCreateSystemDefaultDevice();
    if (device_ == nil) {
      return Status::Fail(kErrGpuUnavailable, "no Metal device on this system");
    }
    queue_ = [device_ newCommandQueue];
    if (queue_ == nil) {
      return Status::Fail(kErrGpuUnavailable, "Metal command queue");
    }
    CVMetalTextureCacheRef cache = nullptr;
    if (CVMetalTextureCacheCreate(kCFAllocatorDefault, nil, device_, nil, &cache) !=
        kCVReturnSuccess) {
      return Status::Fail(kErrGpuUnavailable, "CVMetalTextureCache");
    }
    cache_ = cache;
    caps_.backend = Backend::Metal;
    caps_.renderTargetFlipY = false;
    caps_.maxTextureSize = [device_ supportsFamily:MTLGPUFamilyApple3] ? 16384 : 8192;
    caps_.renderer = device_.name.UTF8String;
    caps_.version = "Metal";
    MTLSamplerDescriptor* sd = [MTLSamplerDescriptor new];
    sd.sAddressMode = sd.tAddressMode = sd.rAddressMode = MTLSamplerAddressModeClampToEdge;
    sd.mipFilter = MTLSamplerMipFilterNotMipmapped;
    sd.minFilter = sd.magFilter = MTLSamplerMinMagFilterLinear;
    linear_ = [device_ newSamplerStateWithDescriptor:sd];
    sd.minFilter = sd.magFilter = MTLSamplerMinMagFilterNearest;
    nearest_ = [device_ newSamplerStateWithDescriptor:sd];
    // Dummies for texture slots a command leaves empty (the LUT of a draw).
    for (auto [kind, type, format] :
         {std::make_tuple(BindingKind::Sampler2D, TextureType::Tex2D, TextureFormat::Rgba8),
          std::make_tuple(BindingKind::Sampler3D, TextureType::Lut3D, TextureFormat::Rgba16F),
          std::make_tuple(BindingKind::USampler2D, TextureType::Tex2D,
                          TextureFormat::R16Uint)}) {
      TextureDesc d;
      d.type = type;
      d.format = format;
      d.width = d.height = d.depth = 1;
      auto t = CreateTexture(d);
      if (!t.ok()) {
        return t.status;
      }
      const uint64_t zero = 0;
      TextureUpload u;
      u.data = &zero;
      u.stride = 8;
      u.width = u.height = 1;
      Status st = UploadTexture(t.value, u);
      if (!st.ok) {
        return st;
      }
      dummies_[static_cast<int>(kind)] = t.value;
    }
    return Status::Ok();
  }

  ~MetalGpuDevice() override {
    @autoreleasepool {
      if (encoder_ != nil) {
        [encoder_ endEncoding];
        encoder_ = nil;
      }
      if (cb_ != nil) {
        [cb_ commit];
        [cb_ waitUntilCompleted];
        cb_ = nil;
      }
      for (id<MTLCommandBuffer> cb : inFlight_) {
        [cb waitUntilCompleted];
      }
      inFlight_.clear();
    }
    // The buffer that was still open never got a completion handler (`Submit`
    // hands `keep_` to it): the pixel buffer textures it retained are released
    // here, now that it ran.
    for (CVMetalTextureRef t : keep_) {
      CFRelease(t);
    }
    keep_.clear();
    keptIds_.clear();
    for (auto& kv : textures_) {
      if (kv.second.cv != nullptr) {
        CFRelease(kv.second.cv);
      }
    }
    textures_.clear();
    if (cache_ != nullptr) {
      CFRelease(cache_);
    }
  }

  const GpuCaps& caps() const override { return caps_; }

  Result<uint32_t> CreateTexture(const TextureDesc& desc) override {
    Result<uint32_t> r;
    if (desc.width <= 0 || desc.height <= 0 || desc.depth <= 0 ||
        desc.width > caps_.maxTextureSize || desc.height > caps_.maxTextureSize) {
      r.status = Fail("texture size " + std::to_string(desc.width) + "x" +
                      std::to_string(desc.height));
      return r;
    }
    if (desc.type == TextureType::External) {
      r.status = Fail("external textures come from ImportExternal");
      return r;
    }
    MTLTextureDescriptor* td = [MTLTextureDescriptor new];
    td.textureType = desc.type == TextureType::Lut3D ? MTLTextureType3D : MTLTextureType2D;
    td.pixelFormat = desc.type == TextureType::Lut3D ? MTLPixelFormatRGBA16Float
                                                      : PixelFormat(desc.format);
    td.width = desc.width;
    td.height = desc.height;
    td.depth = desc.type == TextureType::Lut3D ? desc.depth : 1;
    td.mipmapLevelCount = 1;
    td.storageMode = MTLStorageModePrivate;
    td.usage = MTLTextureUsageShaderRead | (desc.renderable ? MTLTextureUsageRenderTarget : 0);
    id<MTLTexture> tex = [device_ newTextureWithDescriptor:td];
    if (tex == nil) {
      r.status = Fail("Metal texture allocation");
      return r;
    }
    r.value = ++next_;
    Tex& t = textures_[r.value];
    t.tex = tex;
    t.desc = desc;
    if (desc.type == TextureType::Lut3D) {
      t.desc.format = TextureFormat::Rgba16F;
    }
    return r;
  }

  Status UploadTexture(uint32_t texture, const TextureUpload& u) override {
    auto it = textures_.find(texture);
    if (it == textures_.end() || u.data == nullptr) {
      return Fail("upload to a missing texture");
    }
    if (encoder_ != nil) {
      return Fail("upload inside a pass");
    }
    const Tex& t = it->second;
    const bool lut = t.desc.type == TextureType::Lut3D;
    const int depth = lut ? u.depth : 1;
    if (u.width <= 0 || u.height <= 0 || depth <= 0 || u.x < 0 || u.y < 0 ||
        u.x + u.width > static_cast<int>(t.tex.width) ||
        u.y + u.height > static_cast<int>(t.tex.height) ||
        (lut && u.z + depth > static_cast<int>(t.tex.depth))) {
      return Fail("upload outside the texture");
    }
    const size_t row = static_cast<size_t>(u.width) * BytesPerPixel(t.desc.format);
    if (u.stride < row) {
      return Fail("upload stride");
    }
    // Staged through the command stream, so it is ordered with the draws
    // (a CPU replaceRegion would race with work still in flight).
    const size_t rows = static_cast<size_t>(u.height) * depth;
    id<MTLBuffer> staging = [device_ newBufferWithLength:row * rows
                                                 options:MTLResourceStorageModeShared];
    if (staging == nil) {
      return Fail("Metal staging buffer");
    }
    auto* dst = static_cast<uint8_t*>(staging.contents);
    const auto* src = static_cast<const uint8_t*>(u.data);
    for (size_t i = 0; i < rows; ++i) {
      std::memcpy(dst + i * row, src + i * u.stride, row);
    }
    id<MTLBlitCommandEncoder> blit = [CommandBuffer() blitCommandEncoder];
    [blit copyFromBuffer:staging
               sourceOffset:0
          sourceBytesPerRow:row
        sourceBytesPerImage:row * u.height
                 sourceSize:MTLSizeMake(u.width, u.height, depth)
                  toTexture:t.tex
           destinationSlice:0
           destinationLevel:0
          destinationOrigin:MTLOriginMake(u.x, u.y, lut ? u.z : 0)];
    [blit endEncoding];
    return Status::Ok();
  }

  Result<uint32_t> ImportExternal(const ExternalImageDesc& desc) override {
    // Called per frame on the export block and the render thread, which have no
    // pool of their own: the attribute dictionary and the cache's temporaries
    // are drained here.
    @autoreleasepool {
      return ImportExternalPooled(desc);
    }
  }

  Result<uint32_t> ImportExternalPooled(const ExternalImageDesc& desc) {
    Result<uint32_t> r;
    auto pb = static_cast<CVPixelBufferRef>(desc.platformImage);
    if (pb == nullptr) {
      r.status = Fail("ImportExternal needs a CVPixelBufferRef");
      return r;
    }
    const bool planar = CVPixelBufferIsPlanar(pb);
    if (planar && (desc.plane < 0 ||
                   desc.plane >= static_cast<int>(CVPixelBufferGetPlaneCount(pb)))) {
      r.status = Fail("pixel buffer plane " + std::to_string(desc.plane));
      return r;
    }
    // Non-planar buffers report 0 for the plane size (G0).
    const size_t w = planar ? CVPixelBufferGetWidthOfPlane(pb, desc.plane)
                            : CVPixelBufferGetWidth(pb);
    const size_t h = planar ? CVPixelBufferGetHeightOfPlane(pb, desc.plane)
                            : CVPixelBufferGetHeight(pb);
    MTLPixelFormat pf = PixelFormat(desc.format);
    if (!planar && desc.format == TextureFormat::Rgba8 &&
        CVPixelBufferGetPixelFormatType(pb) == kCVPixelFormatType_32BGRA) {
      pf = MTLPixelFormatBGRA8Unorm;
    }
    NSDictionary* attrs = @{
      (__bridge NSString*)kCVMetalTextureUsage :
          @(MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget)
    };
    CVMetalTextureRef cv = nullptr;
    const CVReturn ret = CVMetalTextureCacheCreateTextureFromImage(
        kCFAllocatorDefault, cache_, pb, (__bridge CFDictionaryRef)attrs, pf, w, h,
        planar ? desc.plane : 0, &cv);
    if (ret != kCVReturnSuccess || cv == nullptr) {
      r.status = Fail("CVMetalTextureCacheCreateTextureFromImage failed (" +
                      std::to_string(ret) + "); the buffer must be IOSurface-backed");
      return r;
    }
    r.value = ++next_;
    Tex& t = textures_[r.value];
    t.tex = CVMetalTextureGetTexture(cv);
    t.cv = cv;
    t.desc.type = TextureType::External;
    t.desc.format = desc.format;
    t.desc.width = static_cast<int>(w);
    t.desc.height = static_cast<int>(h);
    t.desc.renderable = true;
    return r;
  }

  void ReleaseTexture(uint32_t texture) override {
    auto it = textures_.find(texture);
    if (it == textures_.end()) {
      return;
    }
    // Command buffers that use it retain the MTLTexture, and the CVMetalTexture
    // through `keep_`, so the release is deferred by Metal itself.
    if (it->second.cv != nullptr) {
      CFRelease(it->second.cv);
    }
    textures_.erase(it);
  }

  Result<uint32_t> CreateRenderTarget(uint32_t texture) override {
    Result<uint32_t> r;
    auto it = textures_.find(texture);
    if (it == textures_.end() || !it->second.desc.renderable ||
        it->second.desc.type == TextureType::Lut3D) {
      r.status = Fail("render target on a missing or non-renderable texture");
      return r;
    }
    r.value = ++next_;
    targets_[r.value] = texture;
    return r;
  }

  void ReleaseRenderTarget(uint32_t target) override { targets_.erase(target); }

  Result<uint32_t> CreatePipeline(const PipelineDesc& desc) override {
    Result<uint32_t> r;
    ProgramSources src;
    if (!GeneratedSourcesFor(desc.program, &src)) {
      r.status = Fail("program " + std::to_string(static_cast<int>(desc.program)) +
                      " has no Metal stage (the external stages are GLES only)");
      return r;
    }
    id<MTLFunction> vs = Function(src.vert, &r.status);
    id<MTLFunction> fs = vs != nil ? Function(src.frag, &r.status) : nil;
    if (fs == nil) {
      return r;
    }
    MTLRenderPipelineDescriptor* pd = [MTLRenderPipelineDescriptor new];
    pd.vertexFunction = vs;
    pd.fragmentFunction = fs;
    MTLRenderPipelineColorAttachmentDescriptor* ca = pd.colorAttachments[0];
    ca.pixelFormat = PixelFormat(desc.target);
    if (desc.blend == BlendMode::PremultipliedOver) {
      ca.blendingEnabled = YES;
      ca.rgbBlendOperation = ca.alphaBlendOperation = MTLBlendOperationAdd;
      ca.sourceRGBBlendFactor = ca.sourceAlphaBlendFactor = MTLBlendFactorOne;
      ca.destinationRGBBlendFactor = ca.destinationAlphaBlendFactor =
          MTLBlendFactorOneMinusSourceAlpha;
    }
    NSError* error = nil;
    id<MTLRenderPipelineState> state = [device_ newRenderPipelineStateWithDescriptor:pd
                                                                                error:&error];
    if (state == nil) {
      r.status = Fail(std::string("Metal pipeline ") + src.frag->name + ": " +
                      (error ? error.localizedDescription.UTF8String : "?"));
      return r;
    }
    r.value = ++next_;
    Pipe& p = pipelines_[r.value];
    p.state = state;
    p.frag = src.frag;
    p.desc = desc;
    return r;
  }

  void ReleasePipeline(uint32_t pipeline) override { pipelines_.erase(pipeline); }

  Status BeginPass(uint32_t target, const ClearColor* clear) override {
    @autoreleasepool {
      return BeginPassPooled(target, clear);
    }
  }

  Status BeginPassPooled(uint32_t target, const ClearColor* clear) {
    if (encoder_ != nil) {
      return Fail("nested pass");
    }
    auto it = targets_.find(target);
    if (it == targets_.end()) {
      return Fail("pass on a missing target");
    }
    auto tex = textures_.find(it->second);
    if (tex == textures_.end()) {
      return Fail("pass on a released texture");
    }
    MTLRenderPassDescriptor* rp = [MTLRenderPassDescriptor renderPassDescriptor];
    rp.colorAttachments[0].texture = tex->second.tex;
    rp.colorAttachments[0].loadAction = clear ? MTLLoadActionClear : MTLLoadActionLoad;
    if (clear) {
      rp.colorAttachments[0].clearColor = MTLClearColorMake(clear->r, clear->g, clear->b,
                                                            clear->a);
    }
    rp.colorAttachments[0].storeAction = MTLStoreActionStore;
    encoder_ = [CommandBuffer() renderCommandEncoderWithDescriptor:rp];
    if (encoder_ == nil) {
      return Fail("Metal render encoder");
    }
    Keep(tex->second);
    passWidth_ = static_cast<int>(tex->second.tex.width);
    passHeight_ = static_cast<int>(tex->second.tex.height);
    pass_ = PackPass(passWidth_, passHeight_, false);
    return Status::Ok();
  }

  Status DrawQuad(const DrawQuadCmd& cmd) override {
    if (encoder_ == nil) {
      return Fail("draw outside a pass");
    }
    auto it = pipelines_.find(cmd.pipeline);
    if (it == pipelines_.end()) {
      return Fail("draw with a missing pipeline");
    }
    const Pipe& p = it->second;
    [encoder_ setRenderPipelineState:p.state];
    [encoder_ setVertexBytes:&pass_ length:sizeof(pass_) atIndex:0];
    [encoder_ setFragmentBytes:&pass_ length:sizeof(pass_) atIndex:0];
    if (cmd.uniforms != nullptr && cmd.uniformBytes > 0) {
      [encoder_ setVertexBytes:cmd.uniforms length:cmd.uniformBytes atIndex:1];
      [encoder_ setFragmentBytes:cmd.uniforms length:cmd.uniformBytes atIndex:1];
    }
    for (int i = 0; i < p.frag->bindingCount; ++i) {
      const shaders::ShaderBinding& b = p.frag->bindings[i];
      if (b.kind == BindingKind::UniformBlock) {
        continue;
      }
      const int slot = b.binding - 2;
      uint32_t id = slot >= 0 && slot < cmd.textureCount && slot < 4 ? cmd.textures[slot] : 0;
      if (id == 0) {
        id = dummies_[static_cast<int>(b.kind)];
      }
      auto t = textures_.find(id);
      if (t == textures_.end()) {
        return Fail("draw samples a released texture");
      }
      Keep(t->second);
      const bool filter = t->second.desc.linearFilter &&
                          b.kind == BindingKind::Sampler2D &&
                          !IsIntegerFormat(t->second.desc.format);
      [encoder_ setFragmentTexture:t->second.tex atIndex:b.binding];
      [encoder_ setFragmentSamplerState:filter ? linear_ : nearest_ atIndex:b.binding];
    }
    const RectI& v = cmd.viewport;
    MTLViewport vp;
    vp.originX = v.width > 0 ? v.x : 0;
    vp.originY = v.width > 0 ? v.y : 0;
    vp.width = v.width > 0 ? v.width : passWidth_;
    vp.height = v.width > 0 ? v.height : passHeight_;
    vp.znear = 0;
    vp.zfar = 1;
    [encoder_ setViewport:vp];
    [encoder_ drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
    return Status::Ok();
  }

  Status EndPass() override {
    if (encoder_ == nil) {
      return Fail("end without a pass");
    }
    [encoder_ endEncoding];
    encoder_ = nil;
    return Status::Ok();
  }

  Result<FenceValue> Submit() override {
    @autoreleasepool {
      return SubmitPooled();
    }
  }

  Result<FenceValue> SubmitPooled() {
    Result<FenceValue> r;
    if (encoder_ != nil) {
      r.status = Fail("submit inside a pass");
      return r;
    }
    id<MTLCommandBuffer> cb = CommandBuffer();
    const FenceValue fence = ++submitted_;
    for (auto& kv : readbacks_) {
      if (kv.second.fence == 0) {
        kv.second.fence = fence;
      }
    }
    // The pixel buffer textures this buffer samples stay alive until it ran.
    auto keep = std::make_shared<std::vector<CVMetalTextureRef>>(std::move(keep_));
    keep_.clear();
    keptIds_.clear();
    std::shared_ptr<Completion> done = done_;
    [cb addCompletedHandler:^(id<MTLCommandBuffer> buffer) {
      for (CVMetalTextureRef t : *keep) {
        CFRelease(t);
      }
      // A command buffer the GPU refused (the app is in the background:
      // notPermitted; the GPU was taken away: accessRevoked) completes with
      // an error and ran nothing.
      const bool refused = buffer.status == MTLCommandBufferStatusError;
      std::vector<std::function<void()>> ready;
      {
        std::lock_guard<std::mutex> lock(done->mu);
        if (done->completed < fence) {
          done->completed = fence;
        }
        if (refused) {
          done->failed.insert(fence);
          while (done->failed.size() > 64) done->failed.erase(done->failed.begin());
        }
        auto end = done->waiting.upper_bound(done->completed);
        for (auto it = done->waiting.begin(); it != end; ++it) ready.push_back(std::move(it->second));
        done->waiting.erase(done->waiting.begin(), end);
      }
      done->cv.notify_all();
      for (auto& fn : ready) fn();
    }];
    if (present_ != nil) {
      // G6 preview: the drawable goes to the display when this buffer ran.
      if (presentAt_ > 0) {
        [cb presentDrawable:present_ atTime:presentAt_];
      } else {
        [cb presentDrawable:present_];
      }
      present_ = nil;
    }
    [cb commit];
    inFlight_.push_back(cb);
    cb_ = nil;
    while (!inFlight_.empty() &&
           inFlight_.front().status >= MTLCommandBufferStatusCompleted) {
      inFlight_.erase(inFlight_.begin());
    }
    CVMetalTextureCacheFlush(cache_, 0);
    r.value = fence;
    return r;
  }

  bool OnComplete(FenceValue fence, std::function<void()> fn) override {
    {
      std::lock_guard<std::mutex> lock(done_->mu);
      if (fence > done_->completed) {
        done_->waiting.emplace(fence, std::move(fn));
        return true;
      }
    }
    fn();
    return true;
  }

  bool SubmissionFailed(FenceValue fence) override {
    std::lock_guard<std::mutex> lock(done_->mu);
    return done_->failed.count(fence) != 0;
  }

  /** G6: a drawable's texture as a render target (see `MetalImportDrawable`). */
  Result<MetalDrawableTarget> ImportDrawable(id<MTLTexture> tex, TextureFormat format) {
    Result<MetalDrawableTarget> r;
    if (tex == nil || tex.pixelFormat != PixelFormat(format)) {
      r.status = Fail("drawable texture missing or not in the target format");
      return r;
    }
    const uint32_t id = ++next_;
    Tex& t = textures_[id];
    t.tex = tex;
    t.desc.type = TextureType::Tex2D;
    t.desc.format = format;
    t.desc.width = static_cast<int>(tex.width);
    t.desc.height = static_cast<int>(tex.height);
    t.desc.renderable = true;
    auto target = CreateRenderTarget(id);
    if (!target.ok()) {
      textures_.erase(id);
      r.status = target.status;
      return r;
    }
    r.value.texture = id;
    r.value.target = target.value;
    r.value.width = t.desc.width;
    r.value.height = t.desc.height;
    return r;
  }

  /** G6: present `drawable` from the next submission's command buffer. */
  void PresentWithNextSubmit(id<MTLDrawable> drawable, double atTime) {
    present_ = drawable;
    presentAt_ = atTime;
  }

  bool IsComplete(FenceValue fence) override {
    std::lock_guard<std::mutex> lock(done_->mu);
    return fence <= done_->completed;
  }

  Status Wait(FenceValue fence, int64_t timeoutUs) override {
    if (fence > submitted_) {
      return Fail("wait for a fence never submitted");
    }
    std::unique_lock<std::mutex> lock(done_->mu);
    const bool ok = done_->cv.wait_for(lock, std::chrono::microseconds(timeoutUs),
                                       [&] { return done_->completed >= fence; });
    return ok ? Status::Ok() : Status::Fail(kErrTryAgain, "GPU work still running");
  }

  Result<uint32_t> RequestReadback(uint32_t target, const RectI& rect) override {
    Result<uint32_t> r;
    if (encoder_ != nil) {
      r.status = Fail("readback inside a pass");
      return r;
    }
    auto it = targets_.find(target);
    auto tex = it == targets_.end() ? textures_.end() : textures_.find(it->second);
    if (tex == textures_.end()) {
      r.status = Fail("readback of a missing target");
      return r;
    }
    const Tex& t = tex->second;
    if (rect.width <= 0 || rect.height <= 0 || rect.x < 0 || rect.y < 0 ||
        rect.x + rect.width > static_cast<int>(t.tex.width) ||
        rect.y + rect.height > static_cast<int>(t.tex.height)) {
      r.status = Fail("readback rect outside the target");
      return r;
    }
    const size_t tight = static_cast<size_t>(rect.width) * BytesPerPixel(t.desc.format);
    const size_t rowBytes = (tight + 255) / 256 * 256;
    id<MTLBuffer> buf = [device_ newBufferWithLength:rowBytes * rect.height
                                             options:MTLResourceStorageModeShared];
    if (buf == nil) {
      r.status = Fail("Metal readback buffer");
      return r;
    }
    Keep(t);
    id<MTLBlitCommandEncoder> blit = [CommandBuffer() blitCommandEncoder];
    [blit copyFromTexture:t.tex
                     sourceSlice:0
                     sourceLevel:0
                    sourceOrigin:MTLOriginMake(rect.x, rect.y, 0)
                      sourceSize:MTLSizeMake(rect.width, rect.height, 1)
                        toBuffer:buf
               destinationOffset:0
          destinationBytesPerRow:rowBytes
        destinationBytesPerImage:rowBytes * rect.height];
    [blit endEncoding];
    r.value = ++next_;
    readbacks_[r.value] = {buf, rowBytes, tight, rect.height, 0};
    return r;
  }

  Status ReadPixels(uint32_t readback, void* dst, size_t stride) override {
    auto it = readbacks_.find(readback);
    if (it == readbacks_.end()) {
      return Fail("unknown readback");
    }
    const Readback& rb = it->second;
    if (rb.fence == 0 || !IsComplete(rb.fence)) {
      return Status::Fail(kErrTryAgain, "readback still on the GPU");
    }
    if (stride < rb.tight) {
      return Fail("readback stride");
    }
    const auto* src = static_cast<const uint8_t*>(rb.buffer.contents);
    for (int y = 0; y < rb.height; ++y) {
      std::memcpy(static_cast<uint8_t*>(dst) + y * stride, src + y * rb.rowBytes, rb.tight);
    }
    readbacks_.erase(it);
    return Status::Ok();
  }

 private:
  struct Tex {
    id<MTLTexture> tex = nil;
    TextureDesc desc;
    CVMetalTextureRef cv = nullptr;
  };
  struct Pipe {
    id<MTLRenderPipelineState> state = nil;
    const ShaderSource* frag = nullptr;
    PipelineDesc desc;
  };
  struct Readback {
    id<MTLBuffer> buffer = nil;
    size_t rowBytes = 0;
    size_t tight = 0;
    int height = 0;
    FenceValue fence = 0;
  };

  id<MTLCommandBuffer> CommandBuffer() {
    if (cb_ == nil) {
      cb_ = [queue_ commandBuffer];
    }
    return cb_;
  }

  /** Retains a pixel buffer texture for the open command buffer. */
  void Keep(const Tex& t) {
    if (t.cv != nullptr && keptIds_.insert(t.cv).second) {
      CFRetain(t.cv);
      keep_.push_back(t.cv);
    }
  }

  id<MTLFunction> Function(const ShaderSource* s, Status* status) {
    auto it = functions_.find(s);
    if (it != functions_.end()) {
      return it->second;
    }
    MTLCompileOptions* options = [MTLCompileOptions new];
    options.languageVersion = MTLLanguageVersion2_1;
    // Strict IEEE maths: the golden tests compare against a double-precision
    // reference, and fast maths changes pow / exp in the colour stage.
    if (@available(macOS 15.0, iOS 18.0, *)) {
      options.mathMode = MTLMathModeSafe;
    } else {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
      options.fastMathEnabled = NO;
#pragma clang diagnostic pop
    }
    NSError* error = nil;
    id<MTLLibrary> lib = [device_ newLibraryWithSource:@(s->msl) options:options error:&error];
    id<MTLFunction> fn = lib != nil ? [lib newFunctionWithName:@(s->mslEntry)] : nil;
    if (fn == nil) {
      *status = Fail(std::string("MSL ") + s->name + "." + s->stage + ": " +
                     (error ? error.localizedDescription.UTF8String : "no entry point"));
      return nil;
    }
    functions_[s] = fn;
    return fn;
  }

  id<MTLDevice> device_ = nil;
  id<MTLCommandQueue> queue_ = nil;
  CVMetalTextureCacheRef cache_ = nullptr;
  id<MTLSamplerState> linear_ = nil;
  id<MTLSamplerState> nearest_ = nil;
  GpuCaps caps_;

  uint32_t next_ = 0;
  std::map<uint32_t, Tex> textures_;
  std::map<uint32_t, uint32_t> targets_;
  std::map<uint32_t, Pipe> pipelines_;
  std::map<uint32_t, Readback> readbacks_;
  std::map<const ShaderSource*, id<MTLFunction>> functions_;
  uint32_t dummies_[5] = {0, 0, 0, 0, 0};

  id<MTLCommandBuffer> cb_ = nil;
  id<MTLRenderCommandEncoder> encoder_ = nil;
  id<MTLDrawable> present_ = nil;
  double presentAt_ = 0;
  std::vector<id<MTLCommandBuffer>> inFlight_;
  std::vector<CVMetalTextureRef> keep_;
  std::set<CVMetalTextureRef> keptIds_;
  PassUniforms pass_{};
  int passWidth_ = 0;
  int passHeight_ = 0;

  /** Shared with the completion handlers, which may outlive the device. */
  struct Completion {
    std::mutex mu;
    std::condition_variable cv;
    FenceValue completed = 0;
    /** Callbacks waiting for a fence (`OnComplete`). */
    std::multimap<FenceValue, std::function<void()>> waiting;
    /** Submissions the GPU refused (iOS background); trimmed as they get old. */
    std::set<FenceValue> failed;
  };
  FenceValue submitted_ = 0;
  std::shared_ptr<Completion> done_ = std::make_shared<Completion>();
};

}  // namespace

Result<std::unique_ptr<GpuDevice>> CreateMetalGpuDevice() {
  Result<std::unique_ptr<GpuDevice>> r;
  @autoreleasepool {
    auto d = std::make_unique<MetalGpuDevice>();
    r.status = d->Init();
    if (r.status.ok) {
      r.value = std::move(d);
    }
  }
  return r;
}

Result<MetalDrawableTarget> MetalImportDrawable(GpuDevice* device, void* mtlTexture,
                                                TextureFormat format) {
  auto* metal = dynamic_cast<MetalGpuDevice*>(device);
  if (metal == nullptr) {
    Result<MetalDrawableTarget> r;
    r.status = Fail("not a Metal device");
    return r;
  }
  return metal->ImportDrawable((__bridge id<MTLTexture>)mtlTexture, format);
}

Status MetalPresentWithNextSubmit(GpuDevice* device, void* drawable, double hostTimeSeconds) {
  auto* metal = dynamic_cast<MetalGpuDevice*>(device);
  if (metal == nullptr || drawable == nullptr) {
    return Fail("present needs a Metal device and a drawable");
  }
  metal->PresentWithNextSubmit((__bridge id<MTLDrawable>)drawable, hostTimeSeconds);
  return Status::Ok();
}

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
