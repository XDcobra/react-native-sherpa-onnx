#include "decode/DecoderBackend.h"

#include "VideoLog.h"
#include "codec/CodecCatalog.h"
#include "codec/CodecProfiles.h"
#include "codec/CodecTypes.h"
#include "decode/FakeDecoder.h"
#ifdef HAVE_FFMPEG
#include "decode/FfmpegVideoDecoder.h"
extern "C" {
#include <libavcodec/avcodec.h>
}
#endif
#ifdef __ANDROID__
#include "platform/android/AMediaCodecDecoder.h"
#endif

#include <cctype>
#include <mutex>
#include <string>

namespace sherpa_onnx {
namespace video {
namespace {

std::mutex gMu;
DecoderFactory gFactory;
NamedDecoderOpener gNamedOpener;

void RegisterFakeDecoderProviders() {
  using sherpa_onnx::codec::CodecCatalog;
  using sherpa_onnx::codec::Media;
  using sherpa_onnx::codec::Direction;
  using sherpa_onnx::codec::Origin;
  using sherpa_onnx::codec::Provider;
  using sherpa_onnx::codec::Tier;
  for (const char* codec : {"h264", "hevc"}) {
    Provider p;
    p.media = Media::Video;
    p.dir = Direction::Decode;
    p.codec = codec;
    p.tier = Tier::Hardware;
    p.origin = Origin::Platform;
    p.name = "fake";
    p.caps.maxW = 7680;
    p.caps.maxH = 4320;
    CodecCatalog::Instance().Register(p);
  }
}

/** The AOSP software MediaCodec codecs (`c2.android.*`, `OMX.google.*`). */
bool IsGoogleSoftwareCodec(const char* name) {
  std::string n(name);
  for (auto& c : n) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return n.rfind("c2.android.", 0) == 0 || n.rfind("omx.google.", 0) == 0;
}

/** `*.secure` codecs decode / encode protected content on protected surfaces only. */
bool IsSecureCodecName(const char* name) {
  std::string n(name);
  static const std::string kSuffix = ".secure";
  if (n.size() < kSuffix.size()) return false;
  for (size_t i = 0; i < kSuffix.size(); ++i) {
    const char c = n[n.size() - kSuffix.size() + i];
    if (std::tolower(static_cast<unsigned char>(c)) != kSuffix[i]) return false;
  }
  return true;
}

}  // namespace

void RegisterDecoderFactory(DecoderFactory factory) {
  std::lock_guard<std::mutex> lock(gMu);
  gFactory = std::move(factory);
}

void RegisterFakeDecoderProvidersForTest() { RegisterFakeDecoderProviders(); }

DecoderFactory GetDecoderFactory() {
  std::lock_guard<std::mutex> lock(gMu);
  if (gFactory) {
    return gFactory;
  }
  return []() -> std::unique_ptr<DecoderBackend> {
    return std::make_unique<FakeDecoderBackend>();
  };
}

void ResetDecoderFactoryForTest() {
  std::lock_guard<std::mutex> lock(gMu);
  gFactory = {};
}

void RegisterNamedVideoCodec(const char* name, const char* codec, bool encoder,
                             bool hardware, int minW, int minH, int maxW,
                             int maxH, int alignW, int alignH,
                             int64_t maxBlocks, int blockW, int blockH,
                             int maxInstances, double fps1080Low,
                             const std::vector<int>& profiles, bool hdrEditing,
                             bool hlgEditing) {
  using sherpa_onnx::codec::CodecCatalog;
  using sherpa_onnx::codec::Direction;
  using sherpa_onnx::codec::Media;
  using sherpa_onnx::codec::Origin;
  using sherpa_onnx::codec::Provider;
  using sherpa_onnx::codec::Tier;
  if (name == nullptr || codec == nullptr || name[0] == '\0') return;
  // Secure codecs need protected surfaces and DRM: never a candidate for
  // ordinary decode or encode (Kotlin filters them too; this keeps any other
  // registrant out).
  if (IsSecureCodecName(name)) return;
  Provider p;
  p.media = Media::Video;
  p.dir = encoder ? Direction::Encode : Direction::Decode;
  p.codec = codec;
  p.tier = hardware ? Tier::Hardware : Tier::Software;
  p.origin = Origin::Platform;
  p.name = name;
  p.caps.minW = minW;
  p.caps.minH = minH;
  p.caps.maxW = maxW;
  p.caps.maxH = maxH;
  p.caps.widthAlign = alignW > 0 ? alignW : 1;
  p.caps.heightAlign = alignH > 0 ? alignH : 1;
  p.caps.maxBlocks = maxBlocks;
  p.caps.blockW = blockW > 0 ? blockW : 16;
  p.caps.blockH = blockH > 0 ? blockH : 16;
  p.caps.maxInstancesHint = maxInstances;
  // The CPU sink keeps maxBitDepth 8 (an 8-bit AImageReader, byte-buffer
  // encoders); the GPU path (decoder input, G3; encoder output, G4) takes the
  // depth the codec's profiles promise. Nothing requests it for encoders yet,
  // so today's encoder choice is unchanged.
  p.caps.maxBitDepthGpu = sherpa_onnx::codec::MaxBitDepthForProfiles(codec, profiles);
  p.caps.hdrEditing = encoder && hdrEditing;
  p.caps.hlgEditing = encoder && hlgEditing;
  // Decode: they reject streams FFmpeg handles. Encode: the Google VP9
  // encoder writes no colour space into the bitstream, the bundled libvpx
  // does; both come behind the bundled software codec.
  if (!hardware && IsGoogleSoftwareCodec(name)) {
    p.rank = sherpa_onnx::codec::kRankLastResort;
  }
  p.caps.measuredFps1080Low =
      fps1080Low > 0 ? fps1080Low
                     : (hardware ? 0.0 : sherpa_onnx::codec::kDefaultMeasuredFps1080Low);
  CodecCatalog::Instance().Register(std::move(p));
}

void SetNamedDecoderOpener(NamedDecoderOpener opener) {
  std::lock_guard<std::mutex> lock(gMu);
  gNamedOpener = std::move(opener);
}

std::unique_ptr<DecoderBackend> OpenDecoderForProvider(
    const std::string& providerName) {
  if (providerName.empty() || providerName == "fake" ||
      providerName.rfind("fake.", 0) == 0) {
    return GetDecoderFactory()();
  }
#ifdef HAVE_FFMPEG
  if (providerName.rfind("ffmpeg.", 0) == 0) {
    return std::make_unique<FfmpegVideoDecoder>();
  }
#endif
  NamedDecoderOpener named;
  {
    std::lock_guard<std::mutex> lock(gMu);
    named = gNamedOpener;
  }
  if (named) {
    return named(providerName);
  }
#ifdef __ANDROID__
  auto dec = std::make_unique<AMediaCodecDecoder>();
  dec->SetAllowedCodecName(providerName);
  return dec;
#endif
  return GetDecoderFactory()();
}

void RegisterBundledVideoSwDecoders() {
#ifdef HAVE_FFMPEG
  using sherpa_onnx::codec::CodecCatalog;
  using sherpa_onnx::codec::Direction;
  using sherpa_onnx::codec::Media;
  using sherpa_onnx::codec::Origin;
  using sherpa_onnx::codec::Provider;
  using sherpa_onnx::codec::Reason;
  using sherpa_onnx::codec::Tier;
  auto reg = [](const char* name, const char* codec, AVCodecID id) {
    const AVCodec* found = avcodec_find_decoder(id);
    Provider p;
    p.media = Media::Video;
    p.dir = Direction::Decode;
    p.codec = codec;
    p.tier = Tier::Software;
    p.origin = Origin::Bundled;
    p.name = name;
    p.caps.maxW = 7680;
    p.caps.maxH = 4320;
    // Decodes 10-bit 4:2:0 (HEVC Main10, ...) and narrows it to 8-bit NV12.
    p.caps.maxBitDepth = 10;
    p.available = found != nullptr;
    p.unavailableReason = found ? Reason::None : Reason::Disabled;
    VIDEO_LOGI("video.decode ffmpeg register %s found=%d", name,
               found != nullptr ? 1 : 0);
    CodecCatalog::Instance().Register(std::move(p));
  };
  reg("ffmpeg.h264", "h264", AV_CODEC_ID_H264);
  reg("ffmpeg.hevc", "hevc", AV_CODEC_ID_HEVC);
  reg("ffmpeg.vp9", "vp9", AV_CODEC_ID_VP9);
#endif
}

}  // namespace video
}  // namespace sherpa_onnx
