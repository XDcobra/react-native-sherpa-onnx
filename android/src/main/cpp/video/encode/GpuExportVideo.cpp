#include "encode/GpuExportVideo.h"

#ifdef HAVE_FFMPEG

#include <algorithm>
#include <chrono>
#include <map>
#include <thread>
#include <utility>
#include <vector>

#include "VideoLog.h"
#include "codec/CodecCatalog.h"
#include "codec/CodecRuntime.h"
#include "codec/CodecSelector.h"
#include "compose/DecodeAhead.h"
#include "compose/EncodePipeline.h"
#include "compose/GpuExportPlatform.h"
#include "compose/Renderer.h"
#include "compose/SceneBuilder.h"
#include "decode/DecoderBackend.h"
#include "encode/EncoderConfigWait.h"
#include "encode/EncoderInputMode.h"
#include "encode/ExportMux.h"
#include "encode/OverlayCompositor.h"

namespace sherpa_onnx {
namespace video {

namespace {

using compose::Composition;
using compose::CompositionInput;
using compose::DecodeAhead;
using compose::EncodePipeline;
using compose::FrameBinding;
using compose::GpuDevice;
using compose::GpuExportPlatform;
using compose::GpuSourceDecoder;
using compose::OutputColor;
using compose::OutputFrame;
using compose::OutputSink;
using compose::Renderer;
using compose::SurfaceOutputPlan;

double NowMs() {
  return std::chrono::duration<double, std::milli>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

bool Cancelled(std::atomic<bool>* flag) { return flag != nullptr && flag->load(); }

/** Errors after which another decoder may decode the stream (as `TryMidstreamSoftwareFallback`). */
bool IsDecoderFailure(const Status& st) {
  return st.errorCode == kErrDecodeFailed || st.errorCode == kErrCodecUnsupported ||
         st.errorCode == kErrDecoderUnavailable;
}

codec::Request DecodeRequest(const std::string& owner, const VideoTrackInfo& track,
                             codec::Policy policy) {
  codec::Request req;
  req.media = codec::Media::Video;
  req.dir = codec::Direction::Decode;
  req.use = codec::Use::Cpu;
  req.stream.codec = VideoCodecName(track.codec);
  req.stream.width = track.codedWidth;
  req.stream.height = track.codedHeight;
  req.stream.bitDepth = track.bitDepth > 0 ? track.bitDepth : 8;
  if (track.nominalFps.num > 0 && track.nominalFps.den > 0) {
    req.stream.fps =
        static_cast<double>(track.nominalFps.num) / static_cast<double>(track.nominalFps.den);
  }
  // The GPU input takes what a decoder really decodes (HEVC Main10 into a
  // SurfaceTexture or an x420 pixel buffer), not the CPU sink's 8 bits.
  req.stream.gpuInput = true;
  req.policy = policy;
  req.ownerKey = owner;
  return req;
}

/**
 * The export's source frames, decoded ahead and bound on the export thread.
 * Picks the decoder with the codec selector (a GPU-input request), opens it in
 * its GPU output mode through the platform, and runs it on a `DecodeAhead`
 * over the frames in output order. A hardware decoder that fails midstream
 * hands over once to the software decoder from the frame it failed at, as the
 * CPU path's entry does (`VideoEntry::TryMidstreamSoftwareFallback`).
 */
class GpuFrameSource {
 public:
  GpuFrameSource(const GpuExportJob& job, GpuExportPlatform* platform,
                 std::vector<int64_t> sequence)
      : job_(job), platform_(platform), sequence_(std::move(sequence)) {}
  ~GpuFrameSource() { Close(); }

  Status Open() {
    // The export decodes with a decoder of its own; a CPU session the buffer
    // still holds (frame iteration, a still) would keep the only decoder slot.
    job_.entry->DropStickySession();
    const auto policy = codec::CodecRuntime::Instance().ResolveVideo(
        codec::Use::Cpu, job_.opts->decodePolicy, job_.entry->decodePolicy());
    return OpenWith(policy, 0);
  }

  ColorRange firstRange() const { return firstRange_; }
  const codec::Decision& decision() const { return decision_; }
  const std::string& path() const { return dec_.path; }

  /**
   * The frame for output position `index` (its presentation index `pres`),
   * bound for the renderer. While a one-image source (a SurfaceTexture) still
   * has its previous frame in flight, the pipeline is polled until the GPU
   * released it.
   */
  Result<std::shared_ptr<FrameBinding>> Next(int64_t pres, EncodePipeline* pipe,
                                             std::vector<EncodedPacket>* out) {
    Result<std::shared_ptr<FrameBinding>> r;
    DecodedRawFrame raw;
    int64_t got = -1;
    for (;;) {
      Status st = ahead_->Take(&got, &raw, kTakeTimeoutUs);
      if (st.ok) break;
      const int64_t at = ahead_->failedAt();
      if (at >= 0 && IsDecoderFailure(st) && CanFallBack(st)) {
        VIDEO_LOGW("video.export decoder %s failed at frame %lld (%s): software decoder from there",
                   decision_.provider.c_str(), static_cast<long long>(sequence_[at]),
                   st.errorMessage.c_str());
        st = OpenWith(codec::Policy::Software, static_cast<size_t>(at));
        if (!st.ok) {
          r.status = st;
          return r;
        }
        continue;
      }
      r.status = st;
      return r;
    }
    if (got != pres) {
      r.status = Status::Fail(kErrDecodeFailed, "decode-ahead out of order: frame " +
                                                    std::to_string(got) + " for " +
                                                    std::to_string(pres));
      return r;
    }
    const double t0 = NowMs();
    for (int tries = 0;; ++tries) {
      auto b = dec_.binder(std::move(raw));
      if (b.ok()) {
        bindMs_ += NowMs() - t0;
        r.value = std::make_shared<FrameBinding>(std::move(b.value));
        return r;
      }
      if (b.status.errorCode != kErrTryAgain || tries > kBindTries) {
        r.status = b.status;
        return r;
      }
      // The binder left `raw` as it was: its previous image is still being read.
      Status p = pipe->Poll(out);
      if (!p.ok) {
        r.status = p;
        return r;
      }
      std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
  }

  void Close() {
    Retire();
    if (dec_.decoder) {
      dec_.decoder->Close();
    }
    dec_ = GpuSourceDecoder();
    lease_.Reset();
  }

  int64_t decoded() const { return decoded_ + (ahead_ ? ahead_->decoded() : 0); }
  int seeks() const { return seeks_ + (ahead_ ? ahead_->seeks() : 0); }

  std::string Stats() const {
    char buf[160];
    std::snprintf(buf, sizeof(buf), "bind %.1f ms", bindMs_);
    return buf;
  }

 private:
  static constexpr int64_t kTakeTimeoutUs = 10'000'000;
  static constexpr int kBindTries = 25'000;  // x 200 us

  bool CanFallBack(const Status& cause) {
    if (fallbackUsed_ || decision_.tier == codec::Tier::Software) {
      return false;
    }
    return job_.entry->TryMidstreamSoftwareFallback(&cause);
  }

  /** Stops the decode-ahead, keeping its counts. */
  void Retire() {
    if (ahead_) {
      ahead_->Stop();
      decoded_ += ahead_->decoded();
      seeks_ += ahead_->seeks();
      ahead_.reset();
    }
  }

  Status OpenWith(codec::Policy policy, size_t start) {
    Retire();
    if (dec_.decoder) {
      dec_.decoder->Close();
    }
    dec_ = GpuSourceDecoder();
    lease_.Reset();
    if (start > 0) fallbackUsed_ = true;
    const VideoTrackInfo track = job_.entry->packets()->track();
    const auto found = codec::CodecCatalog::Instance().Find(
        codec::Media::Video, codec::Direction::Decode, VideoCodecName(track.codec));
    if (found.empty()) {
      // No catalog rows (host tests with a bare factory): the registered decoder.
      auto opened = platform_->OpenDecoder("", track);
      if (!opened.ok()) return opened.status;
      dec_ = std::move(opened.value);
      decision_ = codec::Decision();
    } else {
      auto req = DecodeRequest("export:" + job_.bufferId, track, policy);
      auto selected = codec::Select<GpuSourceDecoder>(
          req, codec::CodecArbiter::Instance(), [&](const codec::Provider& p) {
            codec::Result<std::unique_ptr<GpuSourceDecoder>> o;
            auto opened = platform_->OpenDecoder(p.name, track);
            if (!opened.ok()) {
              o.status = codec::Status::Fail(opened.status.errorCode.c_str(),
                                             opened.status.errorMessage);
              return o;
            }
            o.value = std::make_unique<GpuSourceDecoder>(std::move(opened.value));
            return o;
          });
      if (!selected.ok()) {
        Status fail = Status::Fail(selected.status.errorCode.c_str(), selected.status.errorMessage);
        fail.codecReason = codec::ReasonName(selected.decision.fallbackReason);
        fail.codecTier = codec::TierName(selected.decision.tier);
        decision_ = selected.decision;
        return fail;
      }
      dec_ = std::move(*selected.backend);
      lease_ = std::move(selected.lease);
      decision_ = selected.decision;
    }
    if (start == 0) firstRange_ = dec_.range;
    VIDEO_LOGI("video.export decode %s path=%s range=%s from=%zu",
               decision_.provider.empty() ? "factory" : decision_.provider.c_str(),
               dec_.path.c_str(), dec_.range == ColorRange::Full ? "full" : "limited", start);
    ahead_ = std::make_unique<DecodeAhead>(job_.entry->packets(), job_.entry->timeline(),
                                           dec_.decoder, sequence_, start);
    ahead_->Start();
    return Status::Ok();
  }

  const GpuExportJob& job_;
  GpuExportPlatform* platform_;
  std::vector<int64_t> sequence_;
  GpuSourceDecoder dec_;
  codec::Lease lease_;
  codec::Decision decision_;
  std::unique_ptr<DecodeAhead> ahead_;
  ColorRange firstRange_ = ColorRange::Limited;
  bool fallbackUsed_ = false;
  double bindMs_ = 0;
  int64_t decoded_ = 0;
  int seeks_ = 0;
};

/** Overlay textures of one export, released through the device. */
struct OverlayTextures {
  GpuDevice* device = nullptr;
  std::vector<uint32_t> textures;
  ~OverlayTextures() {
    for (uint32_t t : textures) device->ReleaseTexture(t);
  }
};

/** What one encoder candidate was opened with. */
struct EncoderPick {
  EncoderInputChoice choice;
  SurfaceOutputPlan plan;
  VideoTrackInfo track;
};

}  // namespace

Status RunGpuExportVideo(const GpuExportJob& job) {
  VideoExportOptions& opts = *job.opts;
  const ExportPlan& plan = *job.plan;
  const auto& entry = job.entry;
  const VideoTrackInfo& srcTrack = entry->packets()->track();

  // The device lives longest: everything below releases into it.
  auto created = compose::CreateGpuExportPlatform();
  if (!created.ok()) {
    return created.status;
  }
  std::unique_ptr<GpuExportPlatform> platform = std::move(created.value);
  GpuDevice* device = platform->device();
  Renderer renderer(device);
  opts.report.renderer = platform->description();

  // The composition: which frame (or blank) every output frame shows.
  CompositionInput in;
  in.plan = plan;
  in.main.timeline = entry->timeline();
  in.main.width = srcTrack.codedWidth;
  in.main.height = srcTrack.codedHeight;
  in.main.displayWidth = srcTrack.displayWidth;
  in.main.displayHeight = srcTrack.displayHeight;
  in.main.transform = srcTrack.transform;
  in.main.nominalFps = srcTrack.nominalFps;
  in.fps = job.fps;
  in.maxSide = opts.maxSide;
  // Sizes first (the overlays are scaled into their boxes on the output).
  int outW = 0;
  int outH = 0;
  compose::ExportOutputSize(srcTrack.displayWidth, srcTrack.displayHeight, srcTrack.codedWidth,
                            srcTrack.codedHeight, srcTrack.transform.rotationDegrees, opts.maxSide,
                            &outW, &outH);

  // The source frames in output order, for the decode-ahead.
  std::vector<int64_t> sequence;
  {
    in.output = compose::OutputColorForExport(srcTrack, srcTrack.range, true);
    in.main.color = compose::SourceColorForTrack(srcTrack, srcTrack.range);
    auto probe = Composition::Prepare(in);
    if (!probe.ok()) {
      return probe.status;
    }
    for (int64_t k = 0; k < probe.value.frameCount(); ++k) {
      OutputFrame f;
      auto st = probe.value.FrameAt(k, &f);
      if (!st.ok) return st;
      if (!f.blank) sequence.push_back(f.sourceFrame);
    }
  }

  // The decoder first: the output range is the range the first decoder
  // delivers (as on the CPU path), known before the encoder is configured.
  GpuFrameSource source(job, platform.get(), sequence);
  if (plan.hasSource()) {
    auto st = source.Open();
    opts.decoderDecision = source.decision();
    if (!st.ok) {
      return st;
    }
    opts.report.decodePath = source.path();
  }
  const ColorRange pixelRange = plan.hasSource() ? source.firstRange() : srcTrack.range;

  // The output colour: the source's primaries, curve and matrix in that range,
  // every field written (bug B: untagged sources had no description).
  OutputColor declared = compose::OutputColorForExport(srcTrack, pixelRange, true);
  compose::CompleteOutputTag(&declared);
  in.output = declared;
  in.main.color = compose::SourceColorForTrack(srcTrack, pixelRange);
  in.main.color.bitDepth = srcTrack.bitDepth > 8 ? srcTrack.bitDepth : 8;

  // E3 overlays: decoded, premultiplied, uploaded once.
  OverlayTextures overlayTextures;
  overlayTextures.device = device;
  for (size_t i = 0; i < opts.overlays.size(); ++i) {
    OverlayImage img;
    auto st = LoadOverlayImage(opts.overlays[i], i, outW, outH, &img);
    if (!st.ok) return st;
    compose::TextureDesc td;
    td.format = compose::TextureFormat::Rgba8;
    td.width = img.width;
    td.height = img.height;
    auto tex = device->CreateTexture(td);
    if (!tex.ok()) return tex.status;
    overlayTextures.textures.push_back(tex.value);
    compose::TextureUpload up;
    up.data = img.rgba.data();
    up.stride = static_cast<size_t>(img.width) * 4;
    up.width = img.width;
    up.height = img.height;
    st = device->UploadTexture(tex.value, up);
    if (!st.ok) return st;
    compose::OverlayInput o;
    o.spec = opts.overlays[i];
    o.image.kind = compose::DrawKind::Image;
    o.image.width = img.width;
    o.image.height = img.height;
    o.image.color = compose::ImageSourceColor();
    o.image.alpha = compose::AlphaMode::Premultiplied;
    o.image.texture = tex.value;
    in.overlays.push_back(o);
  }
  auto prepared = Composition::Prepare(in);
  if (!prepared.ok()) {
    return prepared.status;
  }
  const Composition comp = std::move(prepared.value);

  // The encoder: each candidate the selector tries gets its input chosen (and
  // a Surface encoder its colour measured) before it is configured.
  VideoTrackInfo encTrack = srcTrack;
  encTrack.codec = opts.codec;
  encTrack.codedWidth = outW;
  encTrack.codedHeight = outH;
  encTrack.displayWidth = outW;
  encTrack.displayHeight = outH;
  encTrack.nominalFps = {comp.fps(), 1};
  encTrack.transform = {};
  encTrack.bitDepth = 8;
  encTrack.color = declared.tag;
  codec::Request creq;
  creq.media = codec::Media::Video;
  creq.dir = codec::Direction::Encode;
  creq.use = codec::Use::Export;
  creq.stream.codec = VideoCodecName(opts.codec);
  creq.stream.width = outW;
  creq.stream.height = outH;
  creq.stream.fps = static_cast<double>(comp.fps());
  creq.policy = codec::CodecRuntime::Instance().ResolveVideo(codec::Use::Export,
                                                             opts.encodePolicy, std::nullopt);
  creq.ownerKey = std::string("export:") + job.bufferId;
  std::map<std::string, EncoderPick> picks;
  auto selected = codec::Select<EncoderBackend>(
      creq, codec::CodecArbiter::Instance(), [&](const codec::Provider& p) {
        codec::Result<std::unique_ptr<EncoderBackend>> opened;
        EncoderPick pick;
        pick.track = encTrack;
        pick.plan.output = declared;
        pick.plan.compensation.m = compose::Identity3();
        pick.plan.trusted = true;
        EncoderInputQuery q = EncoderInputQueryFor(p, opts.codec, 8);
        const EncoderInputChoice pre = ChooseEncoderInput(q);
        if (pre.status.ok && pre.mode == EncoderInput::Surface) {
          pick.plan = platform->PlanSurfaceOutput(p.name, opts.codec, declared);
          if (!pick.plan.trusted) {
            // The codec's own conversion could not be measured: our matrix
            // through NV12 buffers instead of whatever it does with RGB.
            q.surfaceUntrusted = true;
            pick.plan.output = declared;
            pick.plan.compensation.m = compose::Identity3();
          } else {
            pick.track.color = pick.plan.output.tag;
          }
        }
        auto enc = OpenEncoderForOutput(p.name, q, pick.track, opts.bitrate, &pick.choice);
        if (!enc.ok()) {
          opened.status = codec::Status::Fail(enc.status.errorCode.c_str(), enc.status.errorMessage);
          return opened;
        }
        picks[p.name] = pick;
        opened.value = std::move(enc.value);
        return opened;
      });
  opts.encoderDecision = selected.decision;
  if (!selected.ok()) {
    Status fail = Status::Fail(selected.status.errorCode.c_str(), selected.status.errorMessage);
    fail.codecReason = codec::ReasonName(selected.decision.fallbackReason);
    fail.codecTier = codec::TierName(selected.decision.tier);
    return fail;
  }
  std::unique_ptr<EncoderBackend> encoder = std::move(selected.backend);
  struct EncoderCloser {
    EncoderBackend* enc;
    ~EncoderCloser() {
      if (enc) enc->Close();
    }
  } encoderCloser{encoder.get()};
  const EncoderPick pick = picks[selected.decision.provider];
  encTrack.color = pick.track.color;
  opts.report.encoderInput = EncoderInputName(pick.choice.mode);
  opts.report.encoderInputWhy = pick.choice.why;
  opts.report.colourPlan = pick.plan.why;
  opts.report.color = encTrack.color;

  auto sinkR = platform->MakeSink(encoder.get(), pick.choice.mode, pick.plan.output,
                                  pick.plan.compensation, outW, outH);
  if (!sinkR.ok()) {
    return sinkR.status;
  }
  std::unique_ptr<OutputSink> sink = std::move(sinkR.value);
  EncodePipeline pipe(&renderer, sink.get());
  {
    auto st = pipe.Begin(outW, outH, compose::TextureFormat::Rgba8);
    if (!st.ok) return st;
  }
  VIDEO_LOGI("video.export gpu %s %dx%d frames=%lld decode=%s encoder=%s input=%s colour=%s",
             opts.report.renderer.c_str(), outW, outH,
             static_cast<long long>(comp.frameCount()), opts.report.decodePath.c_str(),
             selected.decision.provider.c_str(), opts.report.encoderInput.c_str(),
             pick.plan.why.c_str());

  const int64_t frames = comp.frameCount();
  int64_t next = 0;
  const double t0 = NowMs();
  auto push = [&](std::vector<EncodedPacket>* out, bool* done) -> Status {
    if (Cancelled(job.cancel)) {
      return Status::Fail(kErrCancelled, "export");
    }
    if (next >= frames) {
      *done = true;
      return Status::Ok();
    }
    OutputFrame f;
    auto st = comp.FrameAt(next, &f);
    if (!st.ok) return st;
    auto scene = comp.SceneFor(f);
    if (!scene.ok()) return scene.status;
    std::shared_ptr<FrameBinding> binding;
    std::vector<std::shared_ptr<void>> leases;
    if (!f.blank) {
      auto b = source.Next(f.sourceFrame, &pipe, out);
      if (!b.ok()) return b.status;
      binding = std::move(b.value);
      leases.push_back(binding->lease);
      leases.push_back(binding);
    }
    const FrameBinding* bp = binding.get();
    st = pipe.Push(scene.value, [bp](const compose::Draw&) { return bp; }, std::move(leases),
                   f.outPtsUs, out);
    if (!st.ok) return st;
    ++next;
    return Status::Ok();
  };

  // H.264 / HEVC need their parameter sets before the muxer header; the
  // shared bounded wait (flush-for-config for 1-3-frame clips).
  std::vector<EncodedPacket> pending;
  bool framesDone = false;
  bool flushed = false;
  int primed = 0;
  if (opts.codec != VideoCodec::Vp9) {
    auto st = PrimeEncoderConfig([&] { return !encoder->CodecConfig().empty(); }, push,
                                 [&](std::vector<EncodedPacket>* out) { return pipe.Finish(out); },
                                 &pending, &framesDone, &flushed, &primed);
    if (!st.ok) return st;
  }

  ExportMuxer mux;
  {
    ExportMuxSpec ms;
    ms.outPath = job.outPath;
    ms.format = job.format;
    ms.codec = opts.codec;
    ms.width = outW;
    ms.height = outH;
    ms.bitrate = opts.bitrate;
    ms.frameDurUs = std::max(1, 1000000 / comp.fps());
    ms.totalUs = comp.durationUs();
    ms.color = encTrack.color;
    ms.codecConfig = encoder->CodecConfig();
    ms.pcm = job.pcm;
    ms.pcmRequired = opts.audioSource == ExportAudioSource::Pcm;
    ms.texts = &opts.textTracks;
    auto st = mux.Open(ms);
    if (!st.ok) return st;
  }
  auto write = [&](std::vector<EncodedPacket>* pkts) -> Status {
    for (auto& p : *pkts) {
      auto st = mux.WriteVideo(std::move(p), job.cancel);
      if (!st.ok) return st;
    }
    pkts->clear();
    if (job.progress) job.progress(mux.encodedUs(), ExportPhase::Video);
    return Status::Ok();
  };
  {
    auto st = write(&pending);
    if (!st.ok) return st;
  }
  while (!framesDone) {
    std::vector<EncodedPacket> pkts;
    auto st = push(&pkts, &framesDone);
    if (!st.ok) return st;
    st = write(&pkts);
    if (!st.ok) return st;
  }
  if (!flushed) {
    std::vector<EncodedPacket> tail;
    auto st = pipe.Finish(&tail);
    if (!st.ok) return st;
    st = write(&tail);
    if (!st.ok) return st;
  }
  const double ms = NowMs() - t0;
  const auto& ps = pipe.stats();
  opts.report.frames = frames;
  opts.report.videoMs = ms;
  opts.report.configAfterFrames = primed;
  opts.report.configByFlush = flushed;
  VIDEO_LOGI("video.export gpu done frames=%lld %.1f ms (%.1f fps) render %.1f ms wait %.1f ms "
             "slotWaits=%d maxInFlight=%d config=%d%s %s",
             static_cast<long long>(frames), ms, ms > 0 ? frames * 1000.0 / ms : 0.0, ps.renderMs,
             ps.waitMs, ps.slotWaits, ps.maxInFlight, primed, flushed ? " (flush)" : "",
             source.Stats().c_str());

  // The decoder and the encoder go before the rest of the mux.
  sink.reset();
  encoder->Close();
  encoderCloser.enc = nullptr;
  source.Close();
  opts.report.decodedFrames = source.decoded();
  opts.report.decoderSeeks = source.seeks();
  opts.decoderDecision = plan.hasSource() ? source.decision() : opts.decoderDecision;

  if (job.progress) job.progress(comp.durationUs(), ExportPhase::Finishing);
  auto st = mux.Finish(job.cancel);
  if (!st.ok) return st;
  VIDEO_LOGI("video.export ok format=%s muxer=%s codec=%s %dx%d dur=%lld path=%s",
             job.format.c_str(), mux.muxerName(), VideoCodecName(opts.codec), outW, outH,
             static_cast<long long>(comp.durationUs()), job.outPath.c_str());
  return Status::Ok();
}

}  // namespace video
}  // namespace sherpa_onnx

#else  // HAVE_FFMPEG

namespace sherpa_onnx {
namespace video {
Status RunGpuExportVideo(const GpuExportJob&) {
  return Status::Fail(kErrFfmpegDisabled, "exportVideo mux");
}
}  // namespace video
}  // namespace sherpa_onnx

#endif  // HAVE_FFMPEG
