#include "encode/EncoderInputMode.h"

#ifdef __ANDROID__
#include <android/api-level.h>
#endif

namespace sherpa_onnx {
namespace video {

namespace {

EncoderInputChoice Refuse(const EncoderInputQuery& q, const std::string& why) {
  EncoderInputChoice c;
  c.status = Status::Fail(kErrCodecUnsupported,
                          (q.encoderName.empty() ? std::string("encoder") : q.encoderName) +
                              ": " + why);
  c.why = why;
  return c;
}

EncoderInputChoice Pick(EncoderInput mode, bool readback, const std::string& why) {
  EncoderInputChoice c;
  c.mode = mode;
  c.readback = readback;
  c.why = why;
  return c;
}

}  // namespace

const char* EncoderInputName(EncoderInput mode) {
  switch (mode) {
    case EncoderInput::Buffers:
      return "buffers";
    case EncoderInput::Surface:
      return "surface";
    case EncoderInput::PixelBufferPool:
      return "pixel-buffer-pool";
  }
  return "unknown";
}

EncoderInputChoice ChooseEncoderInput(const EncoderInputQuery& q) {
  const bool tenBit = q.bitDepth > 8;
  if (q.bitDepth != 8 && q.bitDepth != 10) {
    return Refuse(q, "output bit depth " + std::to_string(q.bitDepth) + " is not 8 or 10");
  }
  if (!q.platformEncoder) {
    if (tenBit) {
      return Refuse(q, "the bundled encoder takes 8-bit NV12 only");
    }
    return Pick(EncoderInput::Buffers, true, "bundled encoder: NV12 buffers by readback");
  }
  if (q.host == EncoderHost::Apple) {
    if (tenBit && q.codec != VideoCodec::Hevc) {
      return Refuse(q, "10-bit output needs HEVC (Main10) on VideoToolbox");
    }
    return Pick(EncoderInput::PixelBufferPool, false,
                tenBit ? "VideoToolbox pool, x420" : "VideoToolbox pool, 420v / 420f");
  }
  if (q.host == EncoderHost::Android) {
    if (q.androidApi < kEncoderSurfaceMinApi) {
      if (tenBit) {
        return Refuse(q, "10-bit output needs the encoder input Surface (Android 8.0, API 26+)");
      }
      return Pick(EncoderInput::Buffers, true,
                  "API " + std::to_string(q.androidApi) +
                      ": no encoder input Surface, NV12 buffers by readback");
    }
    if (tenBit) {
      // A Surface takes 10-bit RGBA only on an encoder with FEATURE_HdrEditing.
      // Without it the codec may still accept a Main10 profile at configure
      // (and report it in its output format) but writes an 8-bit stream from
      // misread RGBA1010102 pixels (G0 / G4 on a MediaTek phone, whose HEVC
      // encoder takes Main10 only as P010 buffers).
      // HLG output: FEATURE_HlgEditing (API 35) is enough.
      const bool hlgEditing = q.hlgOutput && q.hlgEditing &&
                              q.androidApi >= kEncoderSurfaceHlgEditingMinApi;
      if (q.androidApi < kEncoderSurface10BitMinApi || (!q.hdrEditing && !hlgEditing)) {
        return Refuse(q, std::string("10-bit Surface input needs FEATURE_HdrEditing (Android 13+, "
                                     "API 33)") +
                             (q.hlgOutput ? " or, for HLG, FEATURE_HlgEditing (API 35)" : "") +
                             "; this encoder does not have it");
      }
      if (q.encoderMaxBitDepth < 10) {
        return Refuse(q, "10-bit output needs an encoder that lists a 10-bit profile "
                         "(HEVC Main10); this one lists 8-bit profiles only");
      }
      return Pick(EncoderInput::Surface, false, "input Surface, RGBA1010102");
    }
    if (q.surfaceUntrusted) {
      return Pick(EncoderInput::Buffers, true,
                  "the Surface probe could not measure this encoder's colour conversion: "
                  "NV12 buffers by readback");
    }
    if (q.softwareEncoder) {
      // Its Surface hands RGBA to the codec, which converts it on the CPU;
      // the readback hands it planes converted on the GPU.
      return Pick(EncoderInput::Buffers, true,
                  "software encoder: NV12 buffers by readback (its Surface converts RGBA on "
                  "the CPU)");
    }
    return Pick(EncoderInput::Surface, false, "input Surface, RGBA8888");
  }
  if (tenBit) {
    return Refuse(q, "10-bit output has no encoder input here");
  }
  return Pick(EncoderInput::Buffers, true, "NV12 buffers by readback");
}

EncoderInputQuery EncoderInputQueryFor(const codec::Provider& provider, VideoCodec codec,
                                       int bitDepth) {
  EncoderInputQuery q;
#if defined(__ANDROID__)
  q.host = EncoderHost::Android;
  q.androidApi = android_get_device_api_level();
#elif defined(__APPLE__)
  q.host = EncoderHost::Apple;
#endif
  q.platformEncoder = provider.origin == codec::Origin::Platform && provider.name != "fake" &&
                      provider.name.rfind("fake.", 0) != 0;
  q.encoderName = provider.name;
  q.codec = codec;
  q.bitDepth = bitDepth;
  q.encoderMaxBitDepth =
      provider.caps.maxBitDepthGpu > 0 ? provider.caps.maxBitDepthGpu : provider.caps.maxBitDepth;
  q.hdrEditing = provider.caps.hdrEditing;
  q.hlgEditing = provider.caps.hlgEditing;
  q.softwareEncoder = provider.tier == codec::Tier::Software;
  return q;
}

Result<std::unique_ptr<EncoderBackend>> OpenEncoderForOutput(
    const codec::Provider& provider, const VideoTrackInfo& track, int bitrate,
    EncoderInputChoice* chosen, const EncoderOpener& open) {
  return OpenEncoderForOutput(provider.name,
                              EncoderInputQueryFor(provider, track.codec, track.bitDepth), track,
                              bitrate, chosen, open);
}

Result<std::unique_ptr<EncoderBackend>> OpenEncoderForOutput(
    const std::string& providerName, const EncoderInputQuery& query,
    const VideoTrackInfo& track, int bitrate, EncoderInputChoice* chosen,
    const EncoderOpener& open) {
  Result<std::unique_ptr<EncoderBackend>> r;
  EncoderInputChoice choice = ChooseEncoderInput(query);
  if (!choice.status.ok) {
    r.status = choice.status;
    if (chosen) *chosen = choice;
    return r;
  }
  auto enc = open ? open(providerName) : nullptr;
  if (!enc) {
    r.status = Status::Fail(kErrEncoderUnavailable, "no encoder for " + providerName);
    if (chosen) *chosen = choice;
    return r;
  }
  if (!enc->SetInputMode(choice.mode)) {
    if (query.bitDepth > 8 || !enc->SetInputMode(EncoderInput::Buffers)) {
      r.status = Status::Fail(kErrCodecUnsupported,
                              providerName + ": takes no " + EncoderInputName(choice.mode) +
                                  " input");
      if (chosen) *chosen = choice;
      return r;
    }
    choice = Pick(EncoderInput::Buffers, true,
                  std::string(EncoderInputName(choice.mode)) +
                      " refused by the encoder: NV12 buffers by readback");
  }
  Status st = enc->Configure(track, bitrate);
  if (!st.ok) {
    enc->Close();
    r.status = st;
    if (chosen) *chosen = choice;
    return r;
  }
  if (chosen) *chosen = choice;
  r.value = std::move(enc);
  return r;
}

}  // namespace video
}  // namespace sherpa_onnx
