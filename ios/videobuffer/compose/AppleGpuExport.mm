#include "AppleGpuExport.h"

#include <memory>
#include <string>
#include <utility>

#include "CoreTextRasterizer.h"
#include "MetalGpuDevice.h"
#include "PixelBufferFrames.h"
#include "PixelBufferSink.h"
#include "VideoToolboxDecoder.h"

namespace sherpa_onnx {
namespace video {
namespace compose {

namespace {

class AppleGpuExportPlatform final : public GpuExportPlatform {
 public:
  explicit AppleGpuExportPlatform(std::unique_ptr<GpuDevice> device) : device_(std::move(device)) {}

  GpuDevice* device() override { return device_.get(); }
  std::unique_ptr<text::TextRasterizer> CreateTextRasterizer() override {
    return text::CreateCoreTextRasterizer();
  }
  std::string description() const override { return "metal " + device_->caps().renderer; }

  Result<GpuSourceDecoder> OpenDecoder(const std::string& provider,
                                       const VideoTrackInfo& track) override {
    if (provider.rfind("vt.", 0) == 0) {
      Result<GpuSourceDecoder> r;
      auto dec = std::make_shared<VideoToolboxDecoder>(provider.find(".sw") != std::string::npos
                                                           ? VideoToolboxDecoder::Mode::Software
                                                           : VideoToolboxDecoder::Mode::Hardware);
      dec->SetGpuOutput(true);
      Status st = dec->Configure(track);
      if (!st.ok) {
        dec->Close();
        r.status = st;
        return r;
      }
      GpuSourceDecoder& s = r.value;
      s.range = dec->OutputRange(track);
      s.binder = MakePixelBufferBinder(device_.get(), track.matrix, s.range);
      s.decoder = dec;
      s.path = "pixel-buffer";
      // VideoToolbox emits B-frame streams in decode order.
      s.presentationOrder = false;
      return r;
    }
    return OpenUploadDecoder(device_.get(), OpenDecoderForProvider(provider), track);
  }

  Result<std::unique_ptr<OutputSink>> MakeSink(EncoderBackend* encoder, EncoderInput mode,
                                               const OutputColor& output,
                                               const AffineMap& compensation, int width,
                                               int height) override {
    (void)compensation;
    Result<std::unique_ptr<OutputSink>> r;
    if (mode == EncoderInput::PixelBufferPool) {
      r.value = std::make_unique<PixelBufferSink>(device_.get(), encoder, output, width, height, 3);
    } else if (mode == EncoderInput::Buffers) {
      r.value = MakeReadbackSink(encoder, output, width, height);
    } else {
      r.status = Status::Fail(kErrComposeInternal, "no Surface encoder input on Apple");
    }
    return r;
  }

 private:
  std::unique_ptr<GpuDevice> device_;
};

}  // namespace

void RegisterAppleGpuExportPlatform() {
  RegisterGpuExportPlatform([]() -> Result<std::unique_ptr<GpuExportPlatform>> {
    Result<std::unique_ptr<GpuExportPlatform>> r;
    auto dev = CreateMetalGpuDevice();
    if (!dev.ok()) {
      r.status = dev.status;
      return r;
    }
    r.value = std::make_unique<AppleGpuExportPlatform>(std::move(dev.value));
    return r;
  });
}

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
