// G4 device harness on Android: decoder -> SurfaceTexture -> compositor ->
// encoder input (the codec's Surface, or readback into NV12 buffers as on
// API 24-25) -> file. The files are checked on the host, independently, with
// ffprobe / ffmpeg (scripts/compose/verify_encode.py): frame count, pts,
// per-frame content and PSNR against the source, colour tags (VUI and colr),
// the sample entry. This side writes one .mp4 and one .json per case.
//
// A shared library run by EncGoldenMain in app_process
// (scripts/compose/run_encode_goldens.sh): SurfaceTexture needs a JVM.
//
// The file is written with AMediaMuxer (the platform muxer), not the SDK's
// FFmpeg muxer: this checks the encoder output (frames, timestamps, config,
// VUI), which is what G4 changes. The SDK's own `hvc1` muxing stays the
// export's (unchanged until G5).

#include <EGL/egl.h>
#include <android/api-level.h>
#include <fcntl.h>
#include <jni.h>
#include <media/NdkMediaExtractor.h>
#include <media/NdkMediaMuxer.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "codec/CodecProfiles.h"
#include "compose/EncodePipeline.h"
#include "compose/FrameLifetime.h"
#include "compose/FrameUpload.h"
#include "compose/GpuDecodeSession.h"
#include "compose/ReadbackSink.h"
#include "compose/Renderer.h"
#include "decode/MemoryPacketSource.h"
#include "encode/EncoderConfigWait.h"
#include "encode/EncoderInputMode.h"
#include "platform/android/AMediaCodecDecoder.h"
#include "platform/android/AMediaCodecEncoder.h"
#include "platform/android/EncoderColourProbe.h"
#include "platform/android/GlesGpuDevice.h"
#include "platform/android/SurfaceEncodeSink.h"
#include "platform/android/SurfaceTextureBridge.h"
#include "platform/android/SurfaceTextureInput.h"

namespace sherpa_onnx {
namespace video {
namespace compose {
namespace {

struct CodecInfo {
  std::string name;
  std::string mime;
  bool encoder = false;
  bool hardware = false;
  int minW = 0, maxW = 0, minH = 0, maxH = 0;
  bool hdrEditing = false;
  std::vector<int> profiles;
  bool Fits(int w, int h) const { return w >= minW && w <= maxW && h >= minH && h <= maxH; }
  std::string codec() const {
    return mime == "video/hevc" ? "hevc" : mime == "video/avc" ? "h264" : "vp9";
  }
  int maxBitDepth() const { return codec::MaxBitDepthForProfiles(codec(), profiles); }
};

std::string gDir;
std::vector<CodecInfo> gCodecs;

const char* MimeOf(VideoCodec c) {
  return c == VideoCodec::Hevc ? "video/hevc" : c == VideoCodec::H264 ? "video/avc"
                                                                      : "video/x-vnd.on2.vp9";
}

double NowMs() {
  return std::chrono::duration<double, std::milli>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

std::vector<std::string> Split(const std::string& s, char c) {
  std::vector<std::string> out;
  std::stringstream ss(s);
  std::string item;
  while (std::getline(ss, item, c)) out.push_back(item);
  return out;
}

std::map<std::string, std::string> ReadInfo(const std::string& path) {
  std::map<std::string, std::string> kv;
  std::ifstream f(path);
  std::string line;
  while (std::getline(f, line)) {
    const auto eq = line.find('=');
    if (eq != std::string::npos) kv[line.substr(0, eq)] = line.substr(eq + 1);
  }
  return kv;
}

struct Fixture {
  VideoTrackInfo track;
  MemoryPacketSource source;
  std::vector<int64_t> pts;  // presentation order
};

bool LoadFixture(const std::string& file, Fixture* fx, std::string* err) {
  auto info = ReadInfo(gDir + "/" + file + ".info");
  const int fd = open((gDir + "/" + file).c_str(), O_RDONLY);
  if (fd < 0 || info.empty()) {
    *err = "missing fixture or .info";
    if (fd >= 0) close(fd);
    return false;
  }
  const off_t size = lseek(fd, 0, SEEK_END);
  AMediaExtractor* ex = AMediaExtractor_new();
  bool ok = AMediaExtractor_setDataSourceFd(ex, fd, 0, size) == AMEDIA_OK;
  VideoTrackInfo& t = fx->track;
  if (ok) {
    ok = false;
    for (size_t i = 0; i < AMediaExtractor_getTrackCount(ex) && !ok; ++i) {
      AMediaFormat* f = AMediaExtractor_getTrackFormat(ex, i);
      const char* mime = nullptr;
      AMediaFormat_getString(f, AMEDIAFORMAT_KEY_MIME, &mime);
      if (mime != nullptr && std::string(mime).rfind("video/", 0) == 0) {
        AMediaExtractor_selectTrack(ex, i);
        const std::string m(mime);
        t.codec = m == "video/hevc" ? VideoCodec::Hevc
                                    : m == "video/avc" ? VideoCodec::H264 : VideoCodec::Vp9;
        int32_t w = 0, h = 0;
        AMediaFormat_getInt32(f, AMEDIAFORMAT_KEY_WIDTH, &w);
        AMediaFormat_getInt32(f, AMEDIAFORMAT_KEY_HEIGHT, &h);
        t.codedWidth = t.displayWidth = w;
        t.codedHeight = t.displayHeight = h;
        for (const char* key : {"csd-0", "csd-1", "csd-2"}) {
          void* data = nullptr;
          size_t n = 0;
          if (AMediaFormat_getBuffer(f, key, &data, &n) && data != nullptr) {
            const auto* b = static_cast<const uint8_t*>(data);
            t.codecConfig.insert(t.codecConfig.end(), b, b + n);
          }
        }
        ok = true;
      }
      AMediaFormat_delete(f);
    }
  }
  std::vector<EncodedPacket> packets;
  std::vector<SampleEntry> samples;
  std::vector<uint8_t> buf(8 << 20);
  for (int64_t i = 0; ok; ++i) {
    const ssize_t n = AMediaExtractor_readSampleData(ex, buf.data(), buf.size());
    if (n < 0) break;
    EncodedPacket p;
    p.ptsUs = AMediaExtractor_getSampleTime(ex);
    p.dtsUs = i;
    p.flags = (AMediaExtractor_getSampleFlags(ex) & AMEDIAEXTRACTOR_SAMPLE_FLAG_SYNC) ? kSampleKey : 0;
    p.payload.assign(buf.begin(), buf.begin() + n);
    SampleEntry s;
    s.ptsUs = p.ptsUs;
    s.dtsUs = p.dtsUs;
    s.size = static_cast<uint32_t>(n);
    s.flags = p.flags;
    samples.push_back(s);
    packets.push_back(std::move(p));
    AMediaExtractor_advance(ex);
  }
  AMediaExtractor_delete(ex);
  close(fd);
  if (!ok || packets.empty()) {
    *err = "extractor";
    return false;
  }
  std::sort(samples.begin(), samples.end(),
            [](const SampleEntry& a, const SampleEntry& b) { return a.ptsUs < b.ptsUs; });
  for (const auto& s : samples) fx->pts.push_back(s.ptsUs);
  t.bitDepth = std::stoi(info["bitdepth"]);
  t.color.primaries = std::stoi(info["primaries"]);
  t.color.transfer = std::stoi(info["transfer"]);
  t.color.matrix = std::stoi(info["matrix"]);
  t.color.range = std::stoi(info["range"]);
  t.matrix = info["sdkmatrix"] == "709"    ? ColorMatrix::Bt709
             : info["sdkmatrix"] == "2020" ? ColorMatrix::Bt2020
                                           : ColorMatrix::Bt601;
  t.range = info["sdkrange"] == "full" ? ColorRange::Full : ColorRange::Limited;
  t.nominalFps = {30, 1};
  fx->source.SetTrack(t);
  fx->source.SetPackets(std::move(packets));
  fx->source.mutableTimeline()->AssignImmutable(std::move(samples));
  return true;
}

Scene FillScene(const VideoTrackInfo& t, int64_t frame) {
  Scene s;
  s.canvas.width = t.codedWidth;
  s.canvas.height = t.codedHeight;
  Draw d;
  d.source.kind = DrawKind::Video;
  d.source.frameIndex = frame;
  d.source.width = t.codedWidth;
  d.source.height = t.codedHeight;
  d.source.color.matrix = MatrixCode(t.matrix);
  d.source.color.range = t.range;
  d.source.color.bitDepth = t.bitDepth;
  d.srcRect = {0, 0, static_cast<double>(t.codedWidth), static_cast<double>(t.codedHeight)};
  d.dst = {t.codedWidth / 2.0, t.codedHeight / 2.0, static_cast<double>(t.codedWidth),
           static_cast<double>(t.codedHeight), 0.0, false};
  s.draws.push_back(d);
  return s;
}

/** One case: `name|fixture|start|count|codec|mode|serial|bits`. */
struct Case {
  /** `encoder`: an encoder name to use instead of the first hardware one (optional 9th field). */
  std::string name, fixture, codec, mode = "auto", encoder;
  int start = 0, count = 1, bits = 8;
  bool serial = false;
};

std::vector<Case> LoadCases() {
  std::vector<Case> out;
  std::ifstream f(gDir + "/cases.txt");
  std::string line;
  while (std::getline(f, line)) {
    const auto v = Split(line, '|');
    if (v.size() < 8 || line[0] == '#') continue;
    Case c;
    c.name = v[0];
    c.fixture = v[1];
    c.start = std::stoi(v[2]);
    c.count = std::stoi(v[3]);
    c.codec = v[4];
    c.mode = v[5];
    c.serial = v[6] == "1";
    c.bits = std::stoi(v[7]);
    if (v.size() > 8) c.encoder = v[8];
    out.push_back(c);
  }
  return out;
}

const CodecInfo* PickCodec(bool encoder, const std::string& mime, int w, int h, int bits) {
  const CodecInfo* soft = nullptr;
  for (const auto& c : gCodecs) {
    if (c.encoder != encoder || c.mime != mime || !c.Fits(w, h)) continue;
    if (!encoder && bits > c.maxBitDepth()) continue;
    if (c.hardware) return &c;
    if (!soft) soft = &c;
  }
  return soft;
}

/** AMediaMuxer: the encoder's Annex-B config split as MediaMuxer wants it. */
Status Mux(const std::string& path, VideoCodec codec, int w, int h, const ColorDescription& color,
           const std::vector<uint8_t>& config, const std::vector<EncodedPacket>& pkts) {
  const int fd = open(path.c_str(), O_CREAT | O_TRUNC | O_RDWR, 0644);
  if (fd < 0) return Status::Fail(kErrSpoolIo, "open " + path);
  AMediaMuxer* mux = AMediaMuxer_new(fd, AMEDIAMUXER_OUTPUT_FORMAT_MPEG_4);
  AMediaFormat* f = AMediaFormat_new();
  AMediaFormat_setString(f, AMEDIAFORMAT_KEY_MIME, MimeOf(codec));
  AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_WIDTH, w);
  AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_HEIGHT, h);
  if (const int v = MediaCodecColorStandard(color)) AMediaFormat_setInt32(f, "color-standard", v);
  if (const int v = MediaCodecColorTransfer(color)) AMediaFormat_setInt32(f, "color-transfer", v);
  if (const int v = MediaCodecColorRange(color)) AMediaFormat_setInt32(f, "color-range", v);
  if (codec == VideoCodec::H264) {
    // csd-0 = SPS, csd-1 = PPS (with their start codes).
    std::vector<uint8_t> sps, pps;
    for (size_t i = 0; i + 4 < config.size();) {
      if (!(config[i] == 0 && config[i + 1] == 0 && config[i + 2] == 0 && config[i + 3] == 1)) {
        ++i;
        continue;
      }
      size_t j = i + 4;
      while (j + 4 <= config.size() &&
             !(config[j] == 0 && config[j + 1] == 0 && config[j + 2] == 0 && config[j + 3] == 1)) {
        ++j;
      }
      if (j + 4 > config.size()) j = config.size();
      const int type = config[i + 4] & 0x1f;
      auto& dst = type == 7 ? sps : pps;
      dst.insert(dst.end(), config.begin() + static_cast<long>(i), config.begin() + static_cast<long>(j));
      i = j;
    }
    AMediaFormat_setBuffer(f, "csd-0", sps.data(), sps.size());
    AMediaFormat_setBuffer(f, "csd-1", pps.data(), pps.size());
  } else {
    AMediaFormat_setBuffer(f, "csd-0", config.data(), config.size());
  }
  const ssize_t track = AMediaMuxer_addTrack(mux, f);
  AMediaFormat_delete(f);
  Status st = Status::Ok();
  if (track < 0 || AMediaMuxer_start(mux) != AMEDIA_OK) {
    st = Status::Fail(kErrEncodeFailed, "muxer start");
  }
  for (const auto& p : pkts) {
    if (!st.ok) break;
    AMediaCodecBufferInfo info{};
    info.offset = 0;
    info.size = static_cast<int32_t>(p.payload.size());
    info.presentationTimeUs = p.ptsUs;
    info.flags = (p.flags & kSampleKey) ? AMEDIACODEC_BUFFER_FLAG_KEY_FRAME : 0;
    if (AMediaMuxer_writeSampleData(mux, static_cast<size_t>(track), p.payload.data(), &info) !=
        AMEDIA_OK) {
      st = Status::Fail(kErrEncodeFailed, "muxer write");
    }
  }
  if (track >= 0) AMediaMuxer_stop(mux);
  AMediaMuxer_delete(mux);
  close(fd);
  return st;
}

struct Device {
  std::unique_ptr<GlesGpuDevice> dev;
  std::unique_ptr<Renderer> renderer;
};

Device& TheDevice() {
  static Device d = [] {
    Device x;
    GlesDeviceOptions o;
    o.windowFormat = TextureFormat::Rgba8;
    auto r = GlesGpuDevice::Create(o);
    if (r.ok()) {
      x.dev = std::move(r.value);
      x.renderer = std::make_unique<Renderer>(x.dev.get());
      std::printf("GPU %s | %s | %s\n", x.dev->caps().renderer.c_str(),
                  x.dev->caps().version.c_str(),
                  x.dev->eglExtensions().find("EGL_KHR_no_config_context") != std::string::npos
                      ? "no_config_context"
                      : "window-config context");
    } else {
      std::printf("FATAL GPU %s\n", r.status.errorMessage.c_str());
    }
    return x;
  }();
  return d;
}

std::string Json(const std::string& s) {
  std::string o = "\"";
  for (char c : s) {
    if (c == '"' || c == '\\') o += '\\';
    o += c;
  }
  return o + "\"";
}

}  // namespace

TEST(EncGolden, Cases) {
  Device& d = TheDevice();
  ASSERT_TRUE(d.dev) << "no GLES device";
  GlesGpuDevice* gles = d.dev.get();
  const int api = android_get_device_api_level();
  int failures = 0;
  for (const Case& c : LoadCases()) {
    Fixture fx;
    std::string err;
    if (!LoadFixture(c.fixture, &fx, &err)) {
      std::printf("ENCODE %-34s SKIP fixture: %s\n", c.name.c_str(), err.c_str());
      continue;
    }
    const VideoTrackInfo& t = fx.track;
    const VideoCodec outCodec = c.codec == "hevc" ? VideoCodec::Hevc : VideoCodec::H264;
    const int count = std::min<int>(c.count, static_cast<int>(fx.pts.size()) - c.start);
    const CodecInfo* dec = PickCodec(false, MimeOf(t.codec), t.codedWidth, t.codedHeight, t.bitDepth);
    const CodecInfo* enc =
        PickCodec(true, MimeOf(outCodec), t.codedWidth, t.codedHeight, 8);
    if (!c.encoder.empty()) {
      enc = nullptr;
      for (const auto& ci : gCodecs) {
        if (ci.encoder && ci.name == c.encoder && ci.mime == MimeOf(outCodec)) enc = &ci;
      }
    }
    std::ostringstream js;
    js << "{\"name\":" << Json(c.name) << ",\"fixture\":" << Json(c.fixture) << ",\"start\":"
       << c.start << ",\"count\":" << count << ",\"codec\":" << Json(c.codec)
       << ",\"mode\":" << Json(c.mode) << ",\"serial\":" << (c.serial ? "true" : "false")
       << ",\"bits\":" << c.bits << ",\"api\":" << api;
    auto finish = [&](const std::string& result, const std::string& why) {
      js << ",\"result\":" << Json(result) << ",\"why\":" << Json(why) << "}";
      std::ofstream(gDir + "/out/" + c.name + ".json") << js.str() << "\n";
      std::printf("ENCODE %-34s %s %s\n", c.name.c_str(), result.c_str(), why.c_str());
    };
    if (enc == nullptr) {
      finish("skip", "no encoder takes this size");
      continue;
    }
    js << ",\"encoder\":" << Json(enc->name);

    // The encoder, with its input chosen before Configure.
    EncoderInputQuery q;
    q.host = EncoderHost::Android;
    // readback: the API 24-25 path; upload*: CPU frames + plane upload instead
    // of the SurfaceTexture (our own chroma reconstruction, not the driver's).
    const bool readback = c.mode == "readback" || c.mode == "upload_readback";
    const bool forceUpload = c.mode == "upload" || c.mode == "upload_readback";
    q.androidApi = readback ? 25 : api;
    q.platformEncoder = true;
    q.encoderName = enc->name;
    q.codec = outCodec;
    q.bitDepth = c.bits;
    q.encoderMaxBitDepth = enc->maxBitDepth();
    q.hdrEditing = enc->hdrEditing || c.mode == "surface10force";
    VideoTrackInfo et;
    et.codec = outCodec;
    et.codedWidth = et.displayWidth = t.codedWidth;
    et.codedHeight = et.displayHeight = t.codedHeight;
    et.nominalFps = {30, 1};
    et.bitDepth = c.bits;
    et.color = t.color;
    et.color.range = t.range == ColorRange::Full ? 2 : 1;
    if (c.mode == "surface10force") q.encoderMaxBitDepth = 10;
    // The declared output: the source's matrix and range (the export keeps
    // them); a Surface encoder's probe may retag it (PlanSurfaceOutput) before
    // the encoder is configured, so the keys and the VUI say what it writes.
    OutputColor declared;
    declared.matrix = MatrixCode(t.matrix);
    declared.range = t.range;
    declared.bitDepth = c.bits;
    declared.primaries = t.color.primaries;
    declared.transfer = t.color.transfer;
    const std::string encName = enc->name;
    SurfaceOutputPlan plan;
    plan.output = declared;
    plan.compensation.m = Identity3();
    if (ChooseEncoderInput(q).mode == EncoderInput::Surface && c.bits == 8) {
      EncoderProbeReport probe = ProbeSurfaceEncoder(gles, encName, outCodec, declared);
      std::printf("%s\n", probe.Line().c_str());
      js << ",\"probe\":" << Json(probe.Line());
      plan = PlanSurfaceOutput(probe.plan, declared);
      js << ",\"colourPlan\":" << Json(plan.why) << ",\"retagged\":" << (plan.retagged ? "true" : "false")
         << ",\"compensated\":" << (plan.compensation.m == Identity3() ? "false" : "true");
      et.color.matrix = plan.output.matrix;
      et.color.primaries = plan.output.primaries;
      et.color.transfer = plan.output.transfer;
      et.color.range = plan.output.range == ColorRange::Full ? 2 : 1;
    }
    EncoderInputChoice choice;
    // 8 bits per pixel, at least 4 Mbit/s: small clips near lossless, so the
    // colour check sees the conversion, not the rate control.
    const int bitrate = std::max(t.codedWidth * t.codedHeight * 8, 4'000'000);
    auto opened = OpenEncoderForOutput(encName, q, et, bitrate, &choice,
                                       [](const std::string& n) -> std::unique_ptr<EncoderBackend> {
                                         auto e = std::make_unique<AMediaCodecEncoder>();
                                         e->SetAllowedCodecName(n);
                                         return e;
                                       });
    js << ",\"input\":" << Json(EncoderInputName(choice.mode)) << ",\"choice\":" << Json(choice.why);
    if (!opened.ok()) {
      finish("refused", opened.status.errorCode + ": " + opened.status.errorMessage);
      continue;
    }
    EncoderBackend* encoder = opened.value.get();
    // The refusal cases above need no decoder; the rest do.
    if (dec == nullptr) {
      encoder->Close();
      finish("skip", "no decoder takes this stream");
      continue;
    }
    js << ",\"decoder\":" << Json(dec->name);

    std::unique_ptr<OutputSink> sink;
    AffineMap comp = plan.compensation;
    if (choice.mode == EncoderInput::Surface) {
      auto s = SurfaceEncodeSink::Create(gles, encoder,
                                         c.bits > 8 ? TextureFormat::Rgb10A2 : TextureFormat::Rgba8,
                                         comp);
      if (!s.ok()) {
        finish("refused", s.status.errorCode + ": " + s.status.errorMessage);
        continue;
      }
      sink = std::move(s.value);
    } else {
      sink = std::make_unique<ReadbackSink>(encoder, plan.output, t.codedWidth, t.codedHeight, 3);
    }

    // The decoder: SurfaceTexture where the probe allows it, else CPU frames + upload.
    ExternalProbeReport st = ExternalPlanFor(gles, dec->name, t);
    if (forceUpload) st.chosen.mode = ExternalMode::Upload;
    std::unique_ptr<SurfaceTextureInput> stIn;
    std::shared_ptr<AMediaCodecDecoder> cpu;
    std::unique_ptr<FrameUploader> uploader;
    std::unique_ptr<GpuDecodeSession> session;
    if (st.chosen.mode != ExternalMode::Upload) {
      auto in = SurfaceTextureInput::Create(gles, dec->name, st.chosen, t, st.latchPath);
      ASSERT_TRUE(in.ok()) << c.name << ": " << in.status.errorMessage;
      stIn = std::move(in.value);
      session = std::make_unique<GpuDecodeSession>(&fx.source, &fx.source.timeline(),
                                                   stIn->decoder(), stIn->binder());
    } else {
      cpu = std::make_shared<AMediaCodecDecoder>();
      cpu->SetAllowedCodecName(dec->name);
      uploader = std::make_unique<FrameUploader>(gles);
      YuvEncoding yenc;
      yenc.matrix = t.matrix;
      session = std::make_unique<GpuDecodeSession>(
          &fx.source, &fx.source.timeline(), cpu, [&, yenc](DecodedRawFrame&& f) mutable {
            yenc.range = cpu->OutputRange(t);
            return uploader->Upload(f, yenc);
          });
    }
    js << ",\"decodePath\":" << Json(ExternalModeName(st.chosen.mode));

    PipelineOptions po;
    po.serial = c.serial;
    EncodePipeline pipe(d.renderer.get(), sink.get(), po);
    Status run = pipe.Begin(t.codedWidth, t.codedHeight, TextureFormat::Rgba8);
    std::vector<EncodedPacket> pending, all;
    int next = c.start;
    std::vector<int64_t> outPts;
    double acquireMs = 0;
    const double t0 = NowMs();
    auto push = [&](std::vector<EncodedPacket>* out, bool* done) -> Status {
      if (next >= c.start + count) {
        *done = true;
        return Status::Ok();
      }
      const double a0 = NowMs();
      Result<FrameBinding> b;
      for (int tries = 0;; ++tries) {
        b = session->Acquire(next);
        if (b.ok() || b.status.errorCode != kErrTryAgain || tries > 5000) break;
        // One image per SurfaceTexture: the previous frame's lease goes once
        // the GPU finished it.
        Status p = pipe.Poll(out);
        if (!p.ok) return p;
        std::this_thread::sleep_for(std::chrono::microseconds(200));
      }
      acquireMs += NowMs() - a0;
      if (!b.ok()) return b.status;
      auto binding = std::make_shared<FrameBinding>(std::move(b.value));
      const FrameBinding* bp = binding.get();
      const int64_t pts = fx.pts[static_cast<size_t>(next)] - fx.pts[static_cast<size_t>(c.start)];
      Status s = pipe.Push(FillScene(t, next), [bp](const Draw&) { return bp; },
                           {binding->lease, binding}, pts, out);
      outPts.push_back(pts);
      ++next;
      return s;
    };
    bool done = false, flushed = false;
    int primed = 0;
    if (run.ok) {
      run = PrimeEncoderConfig([&] { return !encoder->CodecConfig().empty(); }, push,
                               [&](std::vector<EncodedPacket>* out) { return pipe.Finish(out); },
                               &pending, &done, &flushed, &primed);
    }
    all = std::move(pending);
    while (run.ok && !done) run = push(&all, &done);
    if (run.ok && !flushed) run = pipe.Finish(&all);
    const double encMs = NowMs() - t0;
    js << ",\"configAfterFrames\":" << primed << ",\"configByFlush\":" << (flushed ? "true" : "false")
       << ",\"packets\":" << all.size() << ",\"ms\":" << encMs
       << ",\"fps\":" << (encMs > 0 ? count * 1000.0 / encMs : 0) << ",\"acquireMs\":" << acquireMs
       << ",\"renderMs\":" << pipe.stats().renderMs << ",\"waitMs\":" << pipe.stats().waitMs
       << ",\"maxInFlight\":" << pipe.stats().maxInFlight;
    if (auto* ss = dynamic_cast<SurfaceEncodeSink*>(sink.get())) {
      js << ",\"presentMs\":" << ss->presentMs();
    }
    js << ",\"outPts\":[";
    for (size_t i = 0; i < outPts.size(); ++i) js << (i ? "," : "") << outPts[i];
    js << "],\"srcPts\":[";
    for (int i = c.start; i < c.start + count; ++i) js << (i > c.start ? "," : "") << fx.pts[i];
    js << "]";
    const std::vector<uint8_t> config = encoder->CodecConfig();
    sink.reset();
    session.reset();
    stIn.reset();
    encoder->Close();
    if (!run.ok) {
      finish(c.mode == "surface10force" ? "refused" : "fail", run.errorCode + ": " + run.errorMessage);
      if (c.mode != "surface10force") ++failures;
      continue;
    }
    ColorDescription tag = et.color;
    if (tag.matrix == 2) tag.matrix = plan.output.matrix;
    Status m = Mux(gDir + "/out/" + c.name + ".mp4", outCodec, t.codedWidth, t.codedHeight, tag,
                   config, all);
    if (!m.ok) {
      finish("fail", m.errorMessage);
      ++failures;
      continue;
    }
    std::ostringstream why;
    why << count << " frames " << EncoderInputName(choice.mode) << " " << encName << " "
        << (encMs > 0 ? count * 1000.0 / encMs : 0) << " fps";
    finish("ok", why.str());
  }
  EXPECT_EQ(failures, 0);
}

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx

extern "C" JNIEXPORT jint JNICALL Java_com_sherpaonnx_video_gpu_test_EncGoldenMain_run(
    JNIEnv* env, jclass, jstring dir, jobjectArray codecs, jobjectArray gtestArgs) {
  using namespace sherpa_onnx::video::compose;
  const char* d = env->GetStringUTFChars(dir, nullptr);
  gDir = d;
  env->ReleaseStringUTFChars(dir, d);
  for (jsize i = 0; i < env->GetArrayLength(codecs); ++i) {
    auto js = static_cast<jstring>(env->GetObjectArrayElement(codecs, i));
    const char* c = env->GetStringUTFChars(js, nullptr);
    const auto f = Split(c, '|');
    env->ReleaseStringUTFChars(js, c);
    if (f.size() < 9) continue;
    CodecInfo info;
    info.name = f[0];
    info.mime = f[1];
    info.encoder = f[2] == "1";
    info.hardware = f[3] == "1";
    info.minW = std::stoi(f[4]);
    info.maxW = std::stoi(f[5]);
    info.minH = std::stoi(f[6]);
    info.maxH = std::stoi(f[7]);
    info.hdrEditing = f[8] == "1";
    if (f.size() > 9) {
      for (const auto& p : Split(f[9], ',')) {
        if (!p.empty()) info.profiles.push_back(std::stoi(p));
      }
    }
    std::printf("CODEC %s %s %s hw=%d %dx%d..%dx%d maxBitDepth=%d hdrEditing=%d\n",
                info.encoder ? "enc" : "dec", info.name.c_str(), info.mime.c_str(), info.hardware,
                info.minW, info.minH, info.maxW, info.maxH, info.maxBitDepth(), info.hdrEditing);
    gCodecs.push_back(info);
  }
  if (!sherpa_onnx::video::InitSurfaceTextureBridge(env)) {
    std::printf("FATAL: DecoderSurfaceTexture not found\n");
    return 2;
  }
  std::vector<std::string> args = {"enc_golden"};
  for (jsize i = 0; i < env->GetArrayLength(gtestArgs); ++i) {
    auto js = static_cast<jstring>(env->GetObjectArrayElement(gtestArgs, i));
    const char* c = env->GetStringUTFChars(js, nullptr);
    args.emplace_back(c);
    env->ReleaseStringUTFChars(js, c);
  }
  std::vector<char*> argv;
  for (auto& a : args) argv.push_back(a.data());
  int argc = static_cast<int>(argv.size());
  ::testing::InitGoogleTest(&argc, argv.data());
  const int rc = RUN_ALL_TESTS();
  auto& dev = TheDevice();
  dev.renderer.reset();
  dev.dev.reset();
  std::fflush(stdout);
  return rc;
}
