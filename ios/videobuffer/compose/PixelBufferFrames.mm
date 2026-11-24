#import "PixelBufferFrames.h"

#import <CoreVideo/CoreVideo.h>

namespace sherpa_onnx {
namespace video {
namespace compose {

FrameBinder MakePixelBufferBinder(GpuDevice* device, ColorMatrix matrix, ColorRange outputRange) {
  return [device, matrix, outputRange](DecodedRawFrame&& frame) {
    Result<FrameBinding> r;
    auto pb = static_cast<CVPixelBufferRef>(frame.gpuImage.get());
    if (pb == nullptr || CVPixelBufferGetPlaneCount(pb) != 2) {
      r.status = Status::Fail(kErrInvalidArgument, "frame without a biplanar pixel buffer");
      return r;
    }
    const bool tenBit = frame.bitDepth > 8;
    uint32_t tex[2] = {0, 0};
    for (int plane = 0; plane < 2; ++plane) {
      ExternalImageDesc d;
      d.platformImage = pb;
      d.plane = plane;
      d.format = plane == 0 ? (tenBit ? TextureFormat::R16 : TextureFormat::R8)
                            : (tenBit ? TextureFormat::Rg16 : TextureFormat::Rg8);
      auto t = device->ImportExternal(d);
      if (!t.ok()) {
        if (tex[0] != 0) device->ReleaseTexture(tex[0]);
        r.status = t.status;
        return r;
      }
      tex[plane] = t.value;
    }
    FrameBinding& b = r.value;
    b.planes[0] = tex[0];
    b.planes[1] = tex[1];
    b.planeCount = 2;
    b.encoding.matrix = matrix;
    b.encoding.range = outputRange;
    b.bitDepth = frame.bitDepth;
    b.layout = tenBit ? PlaneLayout::Msb16 : PlaneLayout::Unorm8;
    // The lease: the pixel buffer and the two textures, released together.
    auto buffer = std::move(frame.gpuImage);
    const uint32_t y = tex[0], uv = tex[1];
    b.lease = std::shared_ptr<void>(nullptr, [device, buffer, y, uv](void*) {
      device->ReleaseTexture(y);
      device->ReleaseTexture(uv);
    });
    return r;
  };
}

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
