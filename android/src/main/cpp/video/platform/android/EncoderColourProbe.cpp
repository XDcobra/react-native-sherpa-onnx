#ifdef __ANDROID__

#include "platform/android/EncoderColourProbe.h"

#include <chrono>
#include <cmath>
#include <map>
#include <mutex>
#include <sstream>

#include "compose/ColorMath.h"
#include "compose/ProbeCache.h"
#include "compose/Renderer.h"
#include "platform/android/AMediaCodecDecoder.h"
#include "platform/android/AMediaCodecEncoder.h"
#include "platform/android/SurfaceEncodeSink.h"

namespace sherpa_onnx {
namespace video {
namespace compose {

namespace {

ProbeCache<EncoderProbeReport>& Cache() {
  static ProbeCache<EncoderProbeReport> cache;
  return cache;
}

int H273Range(ColorRange r) { return r == ColorRange::Full ? 2 : 1; }

const char* MatrixLabel(int m) {
  switch (m) {
    case h273::kMatrixBt709:
      return "bt709";
    case h273::kMatrixBt601:
    case h273::kMatrixBt470bg:
      return "bt601";
    case h273::kMatrixBt2020Ncl:
      return "bt2020";
    default:
      return "other";
  }
}

EncoderProbeReport Fail(EncoderProbeReport r, const Status& st) {
  r.status = st;
  r.plan.ok = false;
  r.plan.why = st.errorMessage;
  return r;
}

EncoderProbeReport Run(GlesGpuDevice* dev, const std::string& encoderName, VideoCodec codec,
                       const OutputColor& declared, const std::string& decoderName) {
  const auto t0 = std::chrono::steady_clock::now();
  EncoderProbeReport rep;
  rep.encoder = encoderName;
  // The Google software decoder returns the stream's codes as they are. Its
  // Codec2 name exists from API 29; API 26-28 have the OMX one.
  std::vector<std::string> decoders;
  if (!decoderName.empty()) {
    decoders.push_back(decoderName);
  } else if (codec == VideoCodec::Hevc) {
    decoders = {"c2.android.hevc.decoder", "OMX.google.hevc.decoder"};
  } else {
    decoders = {"c2.android.avc.decoder", "OMX.google.h264.decoder"};
  }
  rep.decoder = decoders.front();
  const EncoderProbeLayout L;
  std::vector<EncoderPatch> patches = EncoderProbePatches();
  // What the shader really reads: RGB quantised to the RGBA8 texture.
  for (auto& p : patches) {
    for (double& v : p.rgb) v = std::round(v * 255.0) / 255.0;
  }
  std::vector<uint8_t> image(static_cast<size_t>(L.width) * L.height * 4, 0);
  for (int y = 0; y < L.height; ++y) {
    for (int x = 0; x < L.width; ++x) {
      const int i = (y / L.patch) * L.cols + x / L.patch;
      uint8_t* px = &image[(static_cast<size_t>(y) * L.width + x) * 4];
      if (x / L.patch < L.cols && y / L.patch < L.rows && i < static_cast<int>(patches.size())) {
        for (int k = 0; k < 3; ++k) px[k] = static_cast<uint8_t>(std::lround(patches[i].rgb[k] * 255));
      }
      px[3] = 255;
    }
  }

  AMediaCodecEncoder enc;
  enc.SetAllowedCodecName(encoderName);
  if (!enc.SetInputMode(EncoderInput::Surface)) {
    return Fail(rep, Status::Fail(kErrCodecUnsupported, "no Surface input on this API level"));
  }
  VideoTrackInfo t;
  t.codec = codec;
  t.codedWidth = t.displayWidth = L.width;
  t.codedHeight = t.displayHeight = L.height;
  t.nominalFps = {30, 1};
  t.bitDepth = declared.bitDepth;
  t.color.matrix = declared.matrix;
  t.color.primaries = declared.primaries;
  t.color.transfer = declared.transfer;
  t.color.range = H273Range(declared.range);
  Status st = enc.Configure(t, 12'000'000);
  if (!st.ok) return Fail(rep, st);

  Renderer renderer(dev);
  TextureDesc d;
  d.format = TextureFormat::Rgba8;
  d.width = L.width;
  d.height = L.height;
  auto tex = dev->CreateTexture(d);
  if (!tex.ok()) return Fail(rep, tex.status);
  TextureUpload up;
  up.data = image.data();
  up.stride = static_cast<size_t>(L.width) * 4;
  up.width = L.width;
  up.height = L.height;
  st = dev->UploadTexture(tex.value, up);
  TargetTexture canvas;
  canvas.texture = tex.value;
  canvas.width = L.width;
  canvas.height = L.height;
  AffineMap identity;
  identity.m = Identity3();
  auto sink = SurfaceEncodeSink::Create(dev, &enc,
                                        declared.bitDepth > 8 ? TextureFormat::Rgb10A2
                                                              : TextureFormat::Rgba8,
                                        identity);
  std::vector<EncodedPacket> pkts;
  if (st.ok && !sink.ok()) st = sink.status;
  if (st.ok) st = sink.value->Record(renderer, canvas, 0);
  if (st.ok) {
    auto fence = dev->Submit();
    st = fence.ok() ? sink.value->Submitted(fence.value, &pkts) : fence.status;
  }
  if (st.ok) {
    rep.configByFlush = enc.CodecConfig().empty();
    st = sink.value->Finish(&pkts);
  }
  const std::vector<uint8_t> config = enc.CodecConfig();
  sink.value.reset();
  dev->ReleaseTexture(tex.value);
  enc.Close();
  if (!st.ok) return Fail(rep, st);
  if (pkts.empty() || config.empty()) {
    return Fail(rep, Status::Fail(kErrEncodeFailed, "probe frame produced no packet or config"));
  }

  // Decode to codes (CPU frames of a software decoder: no range or matrix change).
  AMediaCodecDecoder dec;
  VideoTrackInfo dt = t;
  dt.codecConfig = config;
  for (const std::string& name : decoders) {
    rep.decoder = name;
    dec.SetAllowedCodecName(name);
    st = dec.Configure(dt);
    if (st.ok) break;
  }
  if (!st.ok) return Fail(rep, st);
  for (const auto& p : pkts) {
    st = dec.Submit(p);
    if (!st.ok) return Fail(rep, st);
  }
  dec.SignalEnd();
  DecodedRawFrame f;
  bool got = false;
  for (int i = 0; i < 200 && !got; ++i) got = dec.ReceiveWait(&f, 10000);
  dec.Close();
  if (!got) return Fail(rep, Status::Fail(kErrDecodeFailed, "probe frame did not decode"));
  const Nv12View& v = f.view;
  rep.codes.resize(patches.size());
  const int bpp = f.bitDepth > 8 ? 2 : 1;
  auto sample = [&](const PlaneView& p, int x, int y, int comps, int c) -> double {
    const uint8_t* row = p.data + static_cast<size_t>(y) * p.stride;
    if (bpp == 2) {
      const uint16_t s = static_cast<uint16_t>(row[(x * comps + c) * 2] | (row[(x * comps + c) * 2 + 1] << 8));
      return s / 64.0;  // MSB-aligned
    }
    return row[x * comps + c];
  };
  for (size_t i = 0; i < patches.size(); ++i) {
    const int px = static_cast<int>(i % L.cols) * L.patch, py = static_cast<int>(i / L.cols) * L.patch;
    double y = 0, cb = 0, cr = 0;
    int ny = 0, nc = 0;
    for (int yy = py + L.margin; yy < py + L.patch - L.margin; ++yy) {
      for (int xx = px + L.margin; xx < px + L.patch - L.margin; ++xx) {
        y += sample(v.y, xx, yy, 1, 0);
        ++ny;
      }
    }
    for (int yy = (py + L.margin) / 2; yy < (py + L.patch - L.margin) / 2; ++yy) {
      for (int xx = (px + L.margin) / 2; xx < (px + L.patch - L.margin) / 2; ++xx) {
        cb += sample(v.uv, xx, yy, 2, 0);
        cr += sample(v.uv, xx, yy, 2, 1);
        ++nc;
      }
    }
    rep.codes[i] = {y / ny, cb / nc, cr / nc};
  }
  rep.plan = PlanEncoderCompensation(patches, rep.codes, declared);
  rep.status = Status::Ok();
  rep.ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  return rep;
}

}  // namespace

std::string EncoderProbeReport::Line() const {
  std::ostringstream o;
  o << "ENCPROBE " << encoder << " via " << decoder;
  if (!status.ok) {
    o << " FAILED " << status.errorMessage;
    return o.str();
  }
  o << " codec=" << MatrixLabel(plan.codec.matrix) << "/"
    << (plan.codec.range == ColorRange::Full ? "full" : "limited") << " err=" << plan.codec.errorCodes
    << " fitRms=" << plan.fitRmsCodes << " identity=" << plan.identity << " exact=" << plan.exact
    << " ok=" << plan.ok << " check=" << plan.checkErrorCodes << " oor=" << plan.maxOutOfRange
    << " configByFlush=" << configByFlush << " ms=" << ms << " why=\"" << plan.why << "\"";
  return o.str();
}

EncoderProbeReport ProbeSurfaceEncoder(GlesGpuDevice* device, const std::string& encoderName,
                                       VideoCodec codec, const OutputColor& declared,
                                       const std::string& decoderName) {
  std::ostringstream key;
  key << encoderName << "|" << static_cast<int>(codec) << "|" << declared.matrix << "|"
      << static_cast<int>(declared.range) << "|" << declared.bitDepth << "|" << decoderName;
  // A probe that failed is retried after a while: one failure (a busy codec)
  // does not decide the colour path for the rest of the process.
  return Cache().GetOrRun(
      key.str(), [&] { return Run(device, encoderName, codec, declared, decoderName); },
      [](const EncoderProbeReport& r) { return !r.status.ok; });
}

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx

#endif
