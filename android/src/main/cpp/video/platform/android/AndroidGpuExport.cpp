#include "platform/android/AndroidGpuExport.h"

#ifdef __ANDROID__

#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

#include "VideoLog.h"
#include "platform/android/AMediaCodecDecoder.h"
#include "platform/android/EncoderColourProbe.h"
#include "platform/android/GlesGpuDevice.h"
#include "platform/android/SurfaceEncodeSink.h"
#include "platform/android/SurfaceTextureInput.h"
#include "platform/android/TextRasterizerAndroid.h"

namespace sherpa_onnx {
namespace video {
namespace compose {

namespace {

bool IsBundledOrFake(const std::string& provider) {
  return provider.empty() || provider == "fake" || provider.rfind("fake.", 0) == 0 ||
         provider.rfind("ffmpeg.", 0) == 0;
}

/** Encoder colour probes, once per encoder x codec x declared output for the process. */
std::mutex gProbeMu;
std::map<std::string, EncoderProbeReport> gProbes;

std::string ProbeKey(const std::string& encoder, VideoCodec codec, const OutputColor& d) {
  return encoder + "|" + VideoCodecName(codec) + "|" + std::to_string(d.matrix) + "|" +
         (d.range == ColorRange::Full ? "full" : "limited") + "|" + std::to_string(d.bitDepth);
}

class AndroidGpuExportPlatform final : public GpuExportPlatform {
 public:
  explicit AndroidGpuExportPlatform(std::unique_ptr<GlesGpuDevice> device)
      : device_(std::move(device)) {}

  GpuDevice* device() override { return device_.get(); }
  std::string description() const override {
    return "gles3 " + device_->caps().renderer;
  }

  Result<GpuSourceDecoder> OpenDecoder(const std::string& provider,
                                       const VideoTrackInfo& track) override {
    if (IsBundledOrFake(provider)) {
      return OpenUploadDecoder(device_.get(), OpenDecoderForProvider(provider), track);
    }
    // A MediaCodec decoder: into a SurfaceTexture when the probe of this
    // decoder (for streams tagged like this one) says the external sampler
    // can be read right, else its CPU frames through the upload.
    const ExternalProbeReport rep = ExternalPlanFor(device_.get(), provider, track);
    VIDEO_LOGI("video.export probe %s", rep.Line().c_str());
    if (rep.chosen.mode != ExternalMode::Upload) {
      Result<GpuSourceDecoder> r;
      auto in = SurfaceTextureInput::Create(device_.get(), provider, rep.chosen, track,
                                            rep.latchPath);
      if (!in.ok()) {
        r.status = in.status;
        return r;
      }
      std::shared_ptr<SurfaceTextureInput> input(std::move(in.value));
      Status st = input->decoder()->Configure(track);
      if (!st.ok) {
        r.status = st;
        return r;
      }
      GpuSourceDecoder& s = r.value;
      s.decoder = input->decoder();
      s.binder = input->binder();
      s.range = s.decoder->OutputRange(track);
      s.path = rep.chosen.mode == ExternalMode::YuvTarget ? "yuv-target" : "surface-texture";
      s.owner = input;
      return r;
    }
    auto cpu = std::make_unique<AMediaCodecDecoder>();
    cpu->SetAllowedCodecName(provider);
    return OpenUploadDecoder(device_.get(), std::move(cpu), track);
  }

  std::unique_ptr<text::TextRasterizer> CreateTextRasterizer() override {
    return text::CreateAndroidTextRasterizer();
  }

  SurfaceOutputPlan PlanSurfaceOutput(const std::string& encoder, VideoCodec codec,
                                      const OutputColor& declared) override {
    const std::string key = ProbeKey(encoder, codec, declared);
    EncoderProbeReport rep;
    bool cached = false;
    {
      std::lock_guard<std::mutex> lock(gProbeMu);
      auto it = gProbes.find(key);
      if (it != gProbes.end()) {
        rep = it->second;
        cached = true;
      }
    }
    if (!cached) {
      // Its own encoder instance, closed again before the candidate is configured.
      rep = ProbeSurfaceEncoder(device_.get(), encoder, codec, declared);
      VIDEO_LOGI("video.export %s", rep.Line().c_str());
      std::lock_guard<std::mutex> lock(gProbeMu);
      gProbes[key] = rep;
    }
    if (!rep.status.ok) {
      SurfaceOutputPlan plan;
      plan.output = declared;
      plan.compensation.m = Identity3();
      plan.trusted = false;
      plan.why = "probe failed (" + rep.status.errorMessage + ")";
      return plan;
    }
    return compose::PlanSurfaceOutput(rep.plan, declared);
  }

  Result<std::unique_ptr<OutputSink>> MakeSink(EncoderBackend* encoder, EncoderInput mode,
                                               const OutputColor& output,
                                               const AffineMap& compensation, int width,
                                               int height) override {
    Result<std::unique_ptr<OutputSink>> r;
    if (mode == EncoderInput::Surface) {
      auto s = SurfaceEncodeSink::Create(device_.get(), encoder,
                                         output.bitDepth > 8 ? TextureFormat::Rgb10A2
                                                             : TextureFormat::Rgba8,
                                         compensation);
      if (!s.ok()) {
        r.status = s.status;
        return r;
      }
      r.value = std::move(s.value);
      return r;
    }
    r.value = MakeReadbackSink(encoder, output, width, height);
    return r;
  }

 private:
  std::unique_ptr<GlesGpuDevice> device_;
};

}  // namespace

void RegisterAndroidGpuExportPlatform() {
  RegisterGpuExportPlatform([]() -> Result<std::unique_ptr<GpuExportPlatform>> {
    Result<std::unique_ptr<GpuExportPlatform>> r;
    GlesDeviceOptions o;
    // An encoder's input Surface becomes a window target of this context.
    o.windowFormat = TextureFormat::Rgba8;
    auto dev = GlesGpuDevice::Create(o);
    if (!dev.ok()) {
      r.status = dev.status;
      return r;
    }
    r.value = std::make_unique<AndroidGpuExportPlatform>(std::move(dev.value));
    return r;
  });
}

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx

#endif  // __ANDROID__
