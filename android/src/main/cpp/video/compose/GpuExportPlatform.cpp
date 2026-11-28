#include "compose/GpuExportPlatform.h"

#include <mutex>
#include <utility>

#include "compose/FrameUpload.h"
#include "compose/ReadbackSink.h"

#ifdef HAVE_FFMPEG
#include "decode/FfmpegVideoDecoder.h"
#endif

namespace sherpa_onnx {
namespace video {
namespace compose {

namespace {

std::mutex gMu;
GpuExportPlatformFactory gFactory;

}  // namespace

SurfaceOutputPlan GpuExportPlatform::PlanSurfaceOutput(const std::string& encoder,
                                                       VideoCodec codec,
                                                       const OutputColor& declared) {
  (void)encoder;
  (void)codec;
  SurfaceOutputPlan plan;
  plan.output = declared;
  plan.compensation.m = Identity3();
  plan.trusted = true;
  plan.why = "no Surface encoders on this platform";
  return plan;
}

std::unique_ptr<text::TextRasterizer> GpuExportPlatform::CreateTextRasterizer() {
  return nullptr;
}

void RegisterGpuExportPlatform(GpuExportPlatformFactory factory) {
  std::lock_guard<std::mutex> lock(gMu);
  gFactory = std::move(factory);
}

bool HasGpuExportPlatform() {
  std::lock_guard<std::mutex> lock(gMu);
  return static_cast<bool>(gFactory);
}

Result<std::unique_ptr<GpuExportPlatform>> CreateGpuExportPlatform() {
  GpuExportPlatformFactory factory;
  {
    std::lock_guard<std::mutex> lock(gMu);
    factory = gFactory;
  }
  if (!factory) {
    Result<std::unique_ptr<GpuExportPlatform>> r;
    r.status = Status::Fail(kErrGpuUnavailable,
                            "no GPU compositor on this platform (the export renders on the GPU)");
    return r;
  }
  auto r = factory();
  if (!r.ok() && r.status.errorCode != kErrGpuUnavailable) {
    // Whatever stopped the device from starting, the export has no GPU.
    r.status = Status::Fail(kErrGpuUnavailable, r.status.errorMessage);
  }
  return r;
}

Result<GpuSourceDecoder> OpenUploadDecoder(GpuDevice* device,
                                           std::unique_ptr<DecoderBackend> decoder,
                                           const VideoTrackInfo& track) {
  Result<GpuSourceDecoder> r;
  if (device == nullptr || decoder == nullptr) {
    r.status = Status::Fail(kErrDecoderUnavailable, "upload decoder");
    return r;
  }
#ifdef HAVE_FFMPEG
  if (auto* ff = dynamic_cast<FfmpegVideoDecoder*>(decoder.get())) {
    // The GPU reads 10-bit planes: keep them (P010) instead of narrowing.
    ff->SetKeepHighBitDepth(true);
  }
#endif
  Status st = decoder->Configure(track);
  if (!st.ok) {
    decoder->Close();
    r.status = st;
    return r;
  }
  auto uploader = std::make_shared<FrameUploader>(device);
  YuvEncoding enc;
  enc.matrix = track.matrix;
  enc.range = decoder->OutputRange(track);
  GpuSourceDecoder& s = r.value;
  s.range = enc.range;
  s.path = "upload";
  s.decoder = std::shared_ptr<DecoderBackend>(decoder.release());
  FrameUploader* up = uploader.get();
  s.binder = [up, enc](DecodedRawFrame&& frame) { return up->Upload(frame, enc); };
  s.owner = uploader;
  return r;
}

std::unique_ptr<OutputSink> MakeReadbackSink(EncoderBackend* encoder, const OutputColor& output,
                                             int width, int height) {
  return std::make_unique<ReadbackSink>(encoder, output, width, height, 3);
}

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
