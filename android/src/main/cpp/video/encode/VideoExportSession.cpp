#include "encode/VideoExportSession.h"

#include "VideoFrameAccess.h"
#include "VideoLog.h"
#include "VideoRegistry.h"
#include "audio/VideoAudioExtractor.h"
#include "codec/CodecRuntime.h"
#include "codec/CodecSelector.h"
#include "core/ColorConvert.h"
#include "core/Uuid.h"
#include "demux/BitstreamUtil.h"
#include "encode/EncoderBackend.h"
#include "compose/SceneBuilder.h"
#include "encode/ExportMux.h"
#include "encode/GpuExportVideo.h"
#include "live/LiveVideoEntry.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <optional>
#include <fcntl.h>
#include <memory>
#include <unistd.h>
#include <vector>
#include <cstdlib>
#ifdef __ANDROID__
#include <sys/system_properties.h>
#endif

#ifdef HAVE_FFMPEG
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/error.h>
}
#endif

namespace sherpa_onnx {
namespace video {

const char* ExportPhaseName(ExportPhase phase) {
  switch (phase) {
    case ExportPhase::Audio:
      return "audio";
    case ExportPhase::Finishing:
      return "finishing";
    case ExportPhase::Paused:
      return "paused";
    case ExportPhase::Resumed:
      return "resumed";
    case ExportPhase::Video:
    default:
      return "video";
  }
}

namespace {

std::string JsonString(const std::string& v) {
  std::string o = "\"";
  for (char c : v) {
    if (c == '"' || c == '\\') {
      o += '\\';
      o += c;
    } else if (static_cast<unsigned char>(c) < 0x20) {
      o += ' ';
    } else {
      o += c;
    }
  }
  return o + "\"";
}

}  // namespace

std::string ExportReportToJson(const ExportReport& r) {
  std::string j = "{";
  j += "\"renderer\":" + JsonString(r.renderer);
  j += ",\"decodePath\":" + JsonString(r.decodePath);
  j += ",\"encoderInput\":" + JsonString(r.encoderInput);
  j += ",\"encoderInputReason\":" + JsonString(r.encoderInputWhy);
  j += ",\"colourPlan\":" + JsonString(r.colourPlan);
  j += ",\"colour\":{\"primaries\":" + std::to_string(r.color.primaries) +
       ",\"transfer\":" + std::to_string(r.color.transfer) +
       ",\"matrix\":" + std::to_string(r.color.matrix) +
       ",\"range\":" + std::to_string(r.color.range) + "}";
  j += ",\"width\":" + std::to_string(r.width);
  j += ",\"height\":" + std::to_string(r.height);
  j += ",\"durationUs\":" + std::to_string(r.durationUs);
  j += ",\"frames\":" + std::to_string(r.frames);
  j += ",\"videoMs\":" + std::to_string(static_cast<int64_t>(r.videoMs + 0.5));
  j += ",\"decodedFrames\":" + std::to_string(r.decodedFrames);
  j += ",\"decoderSeeks\":" + std::to_string(r.decoderSeeks);
  j += ",\"configAfterFrames\":" + std::to_string(r.configAfterFrames);
  j += ",\"configByFlush\":" + std::string(r.configByFlush ? "true" : "false");
  j += ",\"pauses\":" + std::to_string(r.pauses);
  return j + "}";
}

namespace {

#ifdef HAVE_FFMPEG
/**
 * Temporary (G5, until the CPU path is removed): the CPU export stays
 * selectable for the parity and throughput comparison, with
 * `SHERPA_ONNX_EXPORT_PATH=cpu` (host, iOS) or the Android property
 * `debug.sherpaonnx.export cpu`.
 */
bool UseGpuExport() {
#ifdef __ANDROID__
  char value[PROP_VALUE_MAX] = {0};
  if (__system_property_get("debug.sherpaonnx.export", value) > 0 &&
      std::string(value) == "cpu") {
    return false;
  }
#endif
  const char* env = std::getenv("SHERPA_ONNX_EXPORT_PATH");
  return env == nullptr || std::string(env) != "cpu";
}

bool Cancelled(std::atomic<bool>* flag) {
  return flag != nullptr && flag->load();
}

RawFrame ViewToRaw(const Nv12View& nv12, int64_t ptsUs) {
  RawFrame f;
  f.ptsUs = ptsUs;
  f.nv12 = nv12;
  return f;
}

Nv12View FrameToNv12(const VideoFrameView& view) {
  Nv12View v;
  v.width = view.width;
  v.height = view.height;
  v.y.data = view.plane[0];
  v.y.stride = view.stride[0];
  v.uv.data = view.plane[1];
  v.uv.stride = view.stride[1];
  return v;
}

/**
 * The frames of an export. The first one is decoded ahead of the encoder (see
 * `Run`), so it can be handed out later. Every frame comes with the range of
 * the decoder that produced it (`VideoFrameView::encoding`, kept by the frame
 * cache), which changes once if the decoder falls back midstream (hardware to
 * FFmpeg) and holds even for a frame that was decoded before the fallback and
 * is delivered after it.
 */
class FrameFeed {
 public:
  explicit FrameFeed(VideoFrameIterator* it) : it_(it) {}

  Status Prefetch() {
    if (it_->done()) {
      return Status::Ok();
    }
    auto r = it_->Next();
    if (!r.ok()) {
      return r.status;
    }
    held_ = std::move(r.value);
    held_valid_ = true;
    firstRange_ = held_.view().encoding.range;
    return Status::Ok();
  }
  /** Range the first frame was delivered in (limited if there is none). */
  ColorRange firstRange() const { return firstRange_; }
  bool done() const { return !held_valid_ && it_->done(); }
  Result<VideoFrameLease> Next(ColorRange* range) {
    if (held_valid_) {
      held_valid_ = false;
      *range = firstRange_;
      Result<VideoFrameLease> r;
      r.value = std::move(held_);
      return r;
    }
    auto r = it_->Next();
    if (r.ok()) {
      *range = r.value.view().encoding.range;
    }
    return r;
  }

 private:
  VideoFrameIterator* it_;
  ColorRange firstRange_ = ColorRange::Limited;
  VideoFrameLease held_;
  bool held_valid_ = false;
};

/** Emits progress only when the percent or the phase changes; never goes back. */
class ProgressReporter {
 public:
  explicit ProgressReporter(VideoExportSession::ProgressFn fn)
      : fn_(std::move(fn)) {}

  void Report(int percent, int64_t encodedUs, ExportPhase phase) {
    if (!fn_) {
      return;
    }
    percent = std::clamp(percent, last_ < 0 ? 0 : last_, 99);
    if (percent == last_ && phase == phase_) {
      return;
    }
    last_ = percent;
    phase_ = phase;
    fn_(percent, encodedUs, phase);
  }

  void Done(int64_t encodedUs) {
    if (fn_) {
      fn_(100, encodedUs, ExportPhase::Finishing);
    }
  }

 private:
  VideoExportSession::ProgressFn fn_;
  int last_ = -1;
  ExportPhase phase_ = ExportPhase::Audio;
};

/** A black NV12 frame (Y at black level for the range, neutral chroma). */
class BlackFrame {
 public:
  BlackFrame(int width, int height, ColorRange range)
      : y_(static_cast<size_t>(width) * height,
           range == ColorRange::Full ? 0 : 16),
        uv_(static_cast<size_t>(width) * (height / 2), 128) {
    view_.width = width;
    view_.height = height;
    view_.y.data = y_.data();
    view_.y.stride = width;
    view_.uv.data = uv_.data();
    view_.uv.stride = width;
  }
  const Nv12View& view() const { return view_; }

 private:
  std::vector<uint8_t> y_;
  std::vector<uint8_t> uv_;
  Nv12View view_;
};

/**
 * Frames of every piece in output order, with their output time: decoded
 * frames of source pieces, `black` at `fps` for blank pieces. The plan must be
 * snapped (compose::SnapPlanToFrames): a source piece's `srcFromUs` is then the pts of
 * its first kept frame, so frame pts map to `outStartUs + (pts - srcFromUs)`.
 */
class PieceFrames {
 public:
  PieceFrames(std::string bufferId, const ExportPlan* plan, IterateRequest base,
              int fps)
      : bufferId_(std::move(bufferId)), plan_(plan), base_(base), fps_(fps) {}

  /** Blank pieces are `black` frames, which are in `range`. */
  void SetBlack(const BlackFrame* black, ColorRange range) {
    black_ = black;
    blackRange_ = range;
  }

  /**
   * Opens the first source piece and decodes its first frame, which stays
   * held until the pieces reach it (behind any blank before it). Gives the
   * range and HDR handling of the decoder that delivers it, before anything
   * is encoded. Does nothing for a plan of blanks only.
   */
  Status Prefetch() {
    for (size_t i = 0; i < plan_->pieces.size(); ++i) {
      if (plan_->pieces[i].blank) {
        continue;
      }
      auto st = OpenPiece(i);
      if (!st.ok) {
        return st;
      }
      hasSource_ = true;
      firstRange_ = feed_->firstRange();
      keepsHdr_ = it_.KeepsHdrTransfer();
      break;
    }
    return Status::Ok();
  }
  bool hasSource() const { return hasSource_; }
  /** Range the first source frame was delivered in. */
  ColorRange firstRange() const { return firstRange_; }
  bool keepsHdrTransfer() const { return keepsHdr_; }

  /**
   * `*frame` is valid until the next call; it points into `*lease` for a
   * decoded frame (the lease is empty for a black one). `*range` is the range
   * of its pixels: that of the decoder that produced a decoded frame, which
   * changes if the decoder falls back midstream. `*done` true when every
   * piece is through.
   */
  Status Next(VideoFrameLease* lease, Nv12View* frame, ColorRange* range,
              int64_t* outPtsUs, bool* done) {
    for (;;) {
      if (piece_ >= plan_->pieces.size()) {
        *done = true;
        return Status::Ok();
      }
      const ExportPiece& p = plan_->pieces[piece_];
      if (p.blank) {
        // Frame k on the exact fps grid from the start of the blank.
        const int64_t pts = p.outStartUs + compose::FrameGridUs(blankFrame_, fps_);
        if (pts >= p.outEndUs() || black_ == nullptr) {
          blankFrame_ = 0;
          ++piece_;
          continue;
        }
        ++blankFrame_;
        *lease = VideoFrameLease();
        *frame = black_->view();
        *range = blackRange_;
        *outPtsUs = pts;
        *done = false;
        return Status::Ok();
      }
      if (!open_ || openPiece_ != piece_) {
        auto st = OpenPiece(piece_);
        if (!st.ok) {
          return st;
        }
      }
      if (feed_->done()) {
        CloseOpen();
        ++piece_;
        continue;
      }
      auto next = feed_->Next(range);
      if (!next.ok()) {
        return next.status;
      }
      const VideoFrameView& view = next.value.view();
      if (view.format != VideoPixelFormat::Nv12 || view.plane[0] == nullptr ||
          view.plane[1] == nullptr) {
        return Status::Fail(kErrDecodeFailed, "export nv12");
      }
      *outPtsUs = p.outStartUs + (view.ptsUs - p.srcFromUs);
      *lease = std::move(next.value);
      *frame = FrameToNv12(lease->view());
      *done = false;
      return Status::Ok();
    }
  }

  void Close() {
    CloseOpen();
    piece_ = plan_->pieces.size();
  }

 private:
  /** Opens the iterator of source piece `i` and decodes its first frame. */
  Status OpenPiece(size_t i) {
    CloseOpen();
    const ExportPiece& p = plan_->pieces[i];
    IterateRequest req = base_;
    // Half-open, midpoint rule: the frames the plan was snapped to.
    req.startUs = p.srcFromUs;
    req.endUs = p.srcToUs;
    auto it = VideoFrameAccess::Iterate(bufferId_, req);
    if (!it.ok()) {
      return it.status;
    }
    it_ = std::move(it.value);
    feed_ = std::make_unique<FrameFeed>(&it_);
    open_ = true;
    openPiece_ = i;
    return feed_->Prefetch();
  }

  void CloseOpen() {
    feed_.reset();
    it_ = VideoFrameIterator();
    open_ = false;
  }

  std::string bufferId_;
  const ExportPlan* plan_;
  IterateRequest base_;
  const BlackFrame* black_ = nullptr;
  ColorRange blackRange_ = ColorRange::Limited;
  int fps_;
  size_t piece_ = 0;
  bool open_ = false;
  size_t openPiece_ = 0;
  int64_t blankFrame_ = 0;
  bool hasSource_ = false;
  ColorRange firstRange_ = ColorRange::Limited;
  bool keepsHdr_ = true;
  VideoFrameIterator it_;
  std::unique_ptr<FrameFeed> feed_;
};

int64_t FramesAt(int64_t us, int rate) {
  return static_cast<int64_t>(
      std::llround(static_cast<double>(us) * rate / 1000000.0));
}

/**
 * Decodes the clip's audio for every piece into one PCM source in output
 * order; each piece covers exactly its duration (silence for a blank and where
 * the track has no audio, e.g. before a late audio start).
 */
Status ExtractTrackAudio(const std::shared_ptr<VideoEntry>& entry,
                         const ExportPlan& plan, int rate,
                         std::atomic<bool>* cancel, ProgressReporter* progress,
                         int phaseSpan,
                         std::shared_ptr<ConcatPcmSource>* out) {
  auto concat = std::make_shared<ConcatPcmSource>(rate);
  const std::string dir = VideoRegistry::Instance().cacheDir();
  const size_t n = plan.pieces.size();
  for (size_t i = 0; i < n; ++i) {
    const ExportPiece& p = plan.pieces[i];
    const int64_t length =
        FramesAt(p.outEndUs(), rate) - FramesAt(p.outStartUs, rate);
    if (p.blank) {
      auto ap = concat->Append({"", 0, 0, length});
      if (!ap.ok) {
        return ap;
      }
      progress->Report(static_cast<int>((i + 1) * phaseSpan / n), 0,
                       ExportPhase::Audio);
      continue;
    }
    const std::string path = (dir.empty() ? std::string("/tmp") : dir) +
                             "/vid_exp_" + UuidV4() + ".f32";
    AudioExtractOptions a;
    a.rangeStartUs = p.srcFromUs;
    a.rangeEndUs = p.srcToUs;
    a.targetSampleRate = rate;
    AudioExtractResult res;
    auto st = VideoAudioExtractor::Run(
        entry, a, path, cancel,
        [&](int pct, int64_t) {
          progress->Report(static_cast<int>((i * 100 + pct) * phaseSpan /
                                            (n * 100)),
                           0, ExportPhase::Audio);
        },
        &res);
    if (!st.ok) {
      unlink(path.c_str());
      if (st.errorCode == kErrCancelled) {
        return st;
      }
      if (st.errorCode == kErrInvalidArgument ||
          st.errorCode == kErrAudioDecodeFailed) {
        // The track has no audio in this range (it ends early or starts late).
        VIDEO_LOGI("video.export piece %zu: no audio in range (%s), silence", i,
                   st.errorMessage.c_str());
        auto ap = concat->Append({"", 0, 0, length});
        if (!ap.ok) {
          return ap;
        }
        continue;
      }
      return st;
    }
    ConcatPcmSource::Part part;
    part.path = path;
    part.lead = std::max<int64_t>(0, FramesAt(res.mediaStartUs - p.srcFromUs, rate));
    part.available = res.numSamples;
    part.length = length;
    auto ap = concat->Append(std::move(part));
    if (!ap.ok) {
      unlink(path.c_str());
      return ap;
    }
  }
  *out = std::move(concat);
  return Status::Ok();
}
#endif  // HAVE_FFMPEG

}  // namespace

Status VideoExportSession::Run(const std::string& bufferId,
                               const std::string& outPath,
                               const std::string& format,
                               VideoExportOptions& opts,
                               std::atomic<bool>* cancel, ProgressFn progressFn) {
  if (bufferId.empty() || outPath.empty()) {
    return Status::Fail(kErrInvalidArgument, "export path");
  }
  if (format != "mp4" && format != "mov" && format != "mkv" &&
      format != "webm") {
    return Status::Fail(kErrInvalidArgument, "export format");
  }
  if (opts.codec == VideoCodec::Vp9 && format != "webm" && format != "mkv") {
    return Status::Fail(kErrInvalidArgument,
                        "codec vp9 requires format webm or mkv");
  }
  if (opts.audioSource == ExportAudioSource::Pcm &&
      (!opts.audioPcm || opts.audioPcm->sampleRate() <= 0)) {
    return Status::Fail(kErrInvalidArgument, "audio buffer missing");
  }
  for (size_t i = 0; i < opts.textTracks.size(); ++i) {
    if (!ContainerSupportsTextCodec(format, opts.textTracks[i].codec)) {
      return Status::Fail(
          kErrInvalidArgument,
          "text track " + std::to_string(i) + ": " +
              ExportTextCodecName(opts.textTracks[i].codec) + " cannot go into " + format);
    }
  }
  auto entry = VideoRegistry::Instance().Get(bufferId);
  if (!entry) {
    return Status::Fail(kErrBufferNotFound, bufferId);
  }
  if (entry->state() == VideoBufferState::Recording) {
    return Status::Fail(kErrInvalidState, "recording live has no export");
  }
  if (!entry->timeline() || entry->timeline()->empty()) {
    return Status::Fail(kErrInvalidArgument, "empty timeline");
  }
  VIDEO_LOGI(
      "video.export begin format=%s codec=%s buffer=%s audio=%d segments=%zu "
      "blanks=%zu overlays=%zu",
      format.c_str(), VideoCodecName(opts.codec), bufferId.c_str(),
      static_cast<int>(opts.audioSource), opts.segments.size(),
      static_cast<size_t>(std::count_if(
          opts.segments.begin(), opts.segments.end(),
          [](const ExportRange& r) { return r.isBlank(); })),
      opts.overlays.size());
#ifndef HAVE_FFMPEG
  (void)cancel;
  (void)progressFn;
  return Status::Fail(kErrFfmpegDisabled, "exportVideo mux");
#else
  if (Cancelled(cancel)) {
    return Status::Fail(kErrCancelled, "export");
  }
  ProgressReporter progress(std::move(progressFn));

  const int64_t tlStart = entry->timeline()->startUs();
  const int64_t tlEnd = entry->timeline()->endUs();
  std::vector<ExportRange> ranges = opts.segments;
  if (ranges.empty()) {
    ExportRange r;
    r.fromUs = std::max(opts.fromUs, tlStart);
    r.toUs = opts.toUs < 0 ? tlEnd : opts.toUs;
    if (r.toUs <= r.fromUs) {
      return Status::Fail(kErrInvalidArgument, "empty export range");
    }
    ranges.push_back(r);
  }
  ExportPlan plan;
  {
    auto st = BuildExportPlan(ranges, tlStart, tlEnd, &plan);
    if (!st.ok) {
      return st;
    }
  }

  const VideoTrackInfo& srcTrack = entry->packets()->track();
  int outW = 0;
  int outH = 0;
  compose::ExportOutputSize(srcTrack.displayWidth, srcTrack.displayHeight,
                            srcTrack.codedWidth, srcTrack.codedHeight,
                            srcTrack.transform.rotationDegrees, opts.maxSide, &outW,
                            &outH);
  const int fps = compose::ExportFps(entry->timeline(), srcTrack.nominalFps);
  const int64_t frameDurUs = std::max(1, 1000000 / fps);
  // Range rule (see Timeline::FirstSampleAtOrAfterMid): a piece is the whole
  // frames whose midpoint lies in its range. Picture and sound are both cut
  // at the edges of those frames, so every piece's audio is exactly as long as
  // its picture and A/V stays aligned at every seam.
  compose::SnapPlanToFrames(entry->timeline(), fps, &plan);

  // Sound first: decoding the clip's track for the exported ranges.
  std::shared_ptr<ExportPcmSource> pcm;
  int audioSpan = 0;
  if (opts.audioSource == ExportAudioSource::Pcm) {
    pcm = opts.audioPcm;
  } else if (opts.audioSource == ExportAudioSource::Track &&
             entry->audioTrack() != nullptr && entry->audioTrack()->decodable &&
             entry->audioTimeline() != nullptr &&
             !entry->audioTimeline()->empty()) {
    audioSpan = 5;
    const int rate = entry->audioTrack()->sampleRate > 0
                         ? entry->audioTrack()->sampleRate
                         : 48000;
    std::shared_ptr<ConcatPcmSource> concat;
    progress.Report(0, 0, ExportPhase::Audio);
    auto st = ExtractTrackAudio(entry, plan, rate, cancel, &progress, audioSpan,
                                &concat);
    if (!st.ok) {
      return st;
    }
    pcm = std::move(concat);
  }

  struct StickyDropper {
    VideoEntry* e;
    ~StickyDropper() {
      if (e) e->DropStickySession();
    }
  } stickyDropper{nullptr};
  if (UseGpuExport()) {
    // The picture on the GPU compositor (G5), muxed with the sound above.
    GpuExportJob job;
    job.bufferId = bufferId;
    job.entry = entry;
    job.outPath = outPath;
    job.format = format;
    job.opts = &opts;
    job.plan = &plan;
    job.fps = fps;
    job.pcm = pcm.get();
    job.cancel = cancel;
    const int64_t planUs = plan.durationUs;
    job.progress = [&progress, audioSpan, planUs](int64_t encodedUs, ExportPhase phase) {
      if (phase != ExportPhase::Finishing) {
        const int64_t clamped = std::clamp<int64_t>(encodedUs, 0, planUs);
        progress.Report(audioSpan + static_cast<int>((clamped * (99 - audioSpan)) /
                                                     std::max<int64_t>(planUs, 1)),
                        encodedUs, phase);
      } else {
        progress.Report(99, encodedUs, phase);
      }
    };
    auto st = RunGpuExportVideo(job);
    if (!st.ok) {
      return st;
    }
    progress.Done(planUs);
    return Status::Ok();
  }
  // Blanks only: nothing to decode, so no decoder session is taken.
  if (plan.hasSource()) {
    if (opts.decodePolicy) {
      entry->SetDecodePolicy(opts.decodePolicy);
    }
    if (!entry->StickySession(opts.decodePolicy)) {
      const Status sticky = entry->lastStickyError();
      if (!sticky.ok) {
        return sticky;
      }
      return Status::Fail(kErrDecoderBusy, "cpu decoder busy");
    }
    opts.decoderDecision = entry->lastDecoderDecision();
    stickyDropper.e = entry.get();
  }

  IterateRequest ireq;
  ireq.sampling = SamplingMode::All;
  ireq.format = VideoPixelFormat::Nv12;
  ireq.maxSide = opts.maxSide;
  ireq.applyTransform = true;
  ireq.packed = true;
  // One forward pass per piece: each frame is encoded once, so the export
  // keeps only the decoder's look-ahead window cached, whatever the length.
  ireq.retainInCache = false;
  PieceFrames frames(bufferId, &plan, ireq, fps);

  // The first frame of the first source piece is decoded before the encoder
  // is opened: the encoder is configured once, with the colour description of
  // the pixels it will get, and that is only known from the decoder that
  // really delivers them (a MediaCodec decoder reports its output
  // `color-range` with its first output). The frame is kept and is handed out
  // when the pieces reach it, behind any blank that leads the plan. A plan of
  // blanks only has no decoder; its pixels are black in the source's range.
  {
    auto st = frames.Prefetch();
    if (!st.ok) {
      return st;
    }
  }
  const ColorRange pixelRange =
      frames.hasSource() ? frames.firstRange() : srcTrack.range;

  // Blank frames and overlays are made in the range the encoder was told, so
  // they match the decoded frames whichever decoder produced those.
  std::unique_ptr<BlackFrame> black;
  if (plan.hasBlank()) {
    black = std::make_unique<BlackFrame>(outW, outH, pixelRange);
    frames.SetBlack(black.get(), pixelRange);
  }

  OverlayCompositor overlays;
  {
    auto st = overlays.Init(opts.overlays, outW, outH, srcTrack.matrix,
                            pixelRange);
    if (!st.ok) {
      return st;
    }
  }

  VideoTrackInfo encTrack = srcTrack;
  encTrack.codec = opts.codec;
  encTrack.codedWidth = outW;
  encTrack.codedHeight = outH;
  encTrack.displayWidth = outW;
  encTrack.displayHeight = outH;
  encTrack.nominalFps = {fps, 1};
  encTrack.transform = {};
  encTrack.bitDepth = 8;  // the export pipeline is 8-bit NV12
  // Pixels reach the encoder with the source's matrix and transfer; their
  // range is the range the decoder delivered the first frame in.
  encTrack.color = ExportColorDescription(srcTrack, pixelRange,
                                          frames.keepsHdrTransfer());

  sherpa_onnx::codec::Request creq;
  creq.media = sherpa_onnx::codec::Media::Video;
  creq.dir = sherpa_onnx::codec::Direction::Encode;
  creq.use = sherpa_onnx::codec::Use::Export;
  creq.stream.codec = VideoCodecName(opts.codec);
  creq.stream.width = outW;
  creq.stream.height = outH;
  creq.stream.fps = static_cast<double>(fps);
  creq.policy = sherpa_onnx::codec::CodecRuntime::Instance().ResolveVideo(
      sherpa_onnx::codec::Use::Export, opts.encodePolicy, std::nullopt);
  creq.ownerKey = std::string("export:") + bufferId;
  auto selected = sherpa_onnx::codec::Select<EncoderBackend>(
      creq, sherpa_onnx::codec::CodecArbiter::Instance(),
      [&](const sherpa_onnx::codec::Provider& p) {
        sherpa_onnx::codec::Result<std::unique_ptr<EncoderBackend>> opened;
        auto enc = OpenEncoderForProvider(p.name);
        if (!enc) {
          opened.status = sherpa_onnx::codec::Status::Fail(
              kErrEncoderUnavailable, "no encoder factory");
          return opened;
        }
        auto cfg = enc->Configure(encTrack, opts.bitrate);
        if (!cfg.ok) {
          enc->Close();
          opened.status = sherpa_onnx::codec::Status::Fail(
              cfg.errorCode.c_str(), cfg.errorMessage);
          return opened;
        }
        opened.value = std::move(enc);
        return opened;
      });
  opts.encoderDecision = selected.decision;
  if (!selected.ok()) {
    // The decoder was opened first (see above); `frames` and `stickyDropper`
    // release it on this return.
    Status fail = Status::Fail(selected.status.errorCode.c_str(),
                               selected.status.errorMessage);
    fail.codecReason =
        sherpa_onnx::codec::ReasonName(selected.decision.fallbackReason);
    fail.codecTier = sherpa_onnx::codec::TierName(selected.decision.tier);
    return fail;
  }
  auto encoder = std::move(selected.backend);
  struct EncoderCloser {
    EncoderBackend* enc;
    ~EncoderCloser() {
      if (enc) enc->Close();
    }
  } encoderCloser{encoder.get()};

  const int64_t totalUs = plan.durationUs;
  auto videoPercent = [&](int64_t outUs) {
    const int64_t clamped = std::clamp<int64_t>(outUs, 0, totalUs);
    return audioSpan +
           static_cast<int>((clamped * (99 - audioSpan)) / std::max<int64_t>(totalUs, 1));
  };

  // The encoder was told the range of the first frame. A frame that arrives
  // in another range (the decoder fell back midstream, say hardware to FFmpeg,
  // and the new one does not rescale) is converted to that range, so the
  // description stays true for every frame: full to limited is what the
  // first decoder did to the pixels anyway. Blank frames are already in it.
  AlignedBuffer rangeBuf;
  Nv12View composed;
  auto encodeFrame = [&](const Nv12View& nv12, ColorRange range,
                         int64_t outPts,
                         std::vector<EncodedPacket>* dest) -> Status {
    Nv12View in = nv12;
    if (range != pixelRange) {
      const size_t yBytes = static_cast<size_t>(nv12.width) * nv12.height;
      const size_t uvBytes =
          static_cast<size_t>(nv12.width) * ((nv12.height + 1) / 2);
      if (rangeBuf.size() < yBytes + uvBytes) {
        auto st = rangeBuf.Allocate(yBytes + uvBytes);
        if (!st.ok) {
          return st;
        }
      }
      MutableNv12 dst;
      dst.width = nv12.width;
      dst.height = nv12.height;
      dst.y = {rangeBuf.data(), nv12.width};
      dst.uv = {rangeBuf.data() + yBytes, nv12.width};
      ColorConvert::ConvertNv12Range(nv12, range, pixelRange, &dst);
      in.y = {dst.y.data, dst.y.stride};
      in.uv = {dst.uv.data, dst.uv.stride};
    }
    auto drawn = overlays.Compose(outPts, in, &composed);
    if (!drawn.ok()) {
      return drawn.status;
    }
    return encoder->Encode(ViewToRaw(drawn.value ? composed : in, outPts),
                           dest);
  };

  // H.264 / HEVC need their parameter sets before the muxer header. VP9 has no
  // codec-config (WebM / MKV carry none for it), so there is nothing to wait
  // for; the encoder may also buffer frames (libvpx lag) and emit them on flush.
  const bool needsConfig = opts.codec != VideoCodec::Vp9;
  // An encoder hands over its parameter sets when it likes: some with the
  // first buffer, a hardware encoder only once it has seen as many frames as
  // its pipeline is deep, or after end of stream when the clip is shorter.
  // Packets are held back until the header can be written, so keep encoding
  // until the config shows up. That wait is bounded: past these limits the
  // encoder is considered broken instead of buffering the clip in memory.
  constexpr int kMaxPrimeFrames = 60;
  constexpr size_t kMaxPrimeBytes = 32u * 1024u * 1024u;
  std::vector<EncodedPacket> pending;
  size_t pendingBytes = 0;
  bool flushed = false;
  int primed = 0;
  bool framesDone = false;
  while (needsConfig && encoder->CodecConfig().empty() && !framesDone) {
    if (primed >= kMaxPrimeFrames || pendingBytes > kMaxPrimeBytes) {
      return Status::Fail(kErrEncodeFailed, "encoder produced no config");
    }
    if (Cancelled(cancel)) {
      return Status::Fail(kErrCancelled, "export");
    }
    VideoFrameLease lease;
    Nv12View frame;
    ColorRange range = pixelRange;
    int64_t outPts = 0;
    auto st = frames.Next(&lease, &frame, &range, &outPts, &framesDone);
    if (!st.ok) {
      return st;
    }
    if (framesDone) {
      break;
    }
    st = encodeFrame(frame, range, outPts, &pending);
    if (!st.ok) {
      return st;
    }
    ++primed;
    pendingBytes = 0;
    for (const auto& p : pending) {
      pendingBytes += p.payload.size();
    }
  }
  if (needsConfig && encoder->CodecConfig().empty()) {
    // Every frame is in. Ending the stream is what makes such an encoder
    // release its config (and the frames it still holds).
    auto fl = encoder->Flush(&pending);
    flushed = true;
    if (!fl.ok) {
      return fl;
    }
    if (encoder->CodecConfig().empty()) {
      return Status::Fail(kErrEncodeFailed, "encoder produced no config");
    }
  }

  const char* muxer = MuxerName(format, opts.codec);
  VIDEO_LOGI("video.export muxer=%s format=%s codec=%s", muxer ? muxer : "null",
             format.c_str(), VideoCodecName(opts.codec));
  if (muxer == nullptr) {
    if (format == "mov") {
      return Status::Fail(kErrEncodeFailed,
                          "mov muxer unavailable in this FFmpeg build");
    }
    return Status::Fail(kErrInvalidArgument, "muxer");
  }

  AvFmt av;
  if (avformat_alloc_output_context2(&av.fmt, nullptr, muxer, outPath.c_str()) <
          0 ||
      av.fmt == nullptr) {
    return Status::Fail(kErrEncodeFailed, "alloc muxer");
  }
  AVStream* vs = avformat_new_stream(av.fmt, nullptr);
  if (!vs) {
    return Status::Fail(kErrEncodeFailed, "video stream");
  }
  // The only video track: Matroska writes FlagDefault from this as-is, so
  // without it mkv / webm files have no default video track.
  vs->disposition = AV_DISPOSITION_DEFAULT;
  vs->time_base = AVRational{1, 1000000};
  vs->codecpar->codec_type = AVMEDIA_TYPE_VIDEO;
  vs->codecpar->codec_id = AvCodecIdFor(opts.codec);
  vs->codecpar->width = outW;
  vs->codecpar->height = outH;
  vs->codecpar->format = AV_PIX_FMT_YUV420P;
  vs->codecpar->bit_rate = opts.bitrate > 0 ? opts.bitrate : 2'000'000;
  // Container level (mp4 / mov colr, Matroska / WebM Colour): the same
  // description the encoder was given.
  vs->codecpar->color_primaries =
      static_cast<AVColorPrimaries>(encTrack.color.primaries);
  vs->codecpar->color_trc =
      static_cast<AVColorTransferCharacteristic>(encTrack.color.transfer);
  vs->codecpar->color_space = static_cast<AVColorSpace>(encTrack.color.matrix);
  vs->codecpar->color_range = static_cast<AVColorRange>(encTrack.color.range);
  std::vector<uint8_t> extradata = encoder->CodecConfig();
  SampleFraming framing;
  framing.encoderAnnexB =
      BitstreamUtil::LooksAnnexB(extradata.data(), extradata.size());
  framing.nalLenSize = BitstreamUtil::NalLengthSize(opts.codec, extradata);
  if (opts.codec == VideoCodec::H264) {
    extradata = MakeAvcc(extradata);
  }
  framing.streamAnnexB =
      BitstreamUtil::LooksAnnexB(extradata.data(), extradata.size());
  if (opts.codec == VideoCodec::Hevc && (format == "mp4" || format == "mov")) {
    // `hvc1` (parameter sets only in hvcC) is what Apple players, and many
    // upload pipelines, accept; FFmpeg's default for HEVC in these containers
    // is `hev1`. Samples of an `hvc1` track must not repeat the parameter sets.
    vs->codecpar->codec_tag = MKTAG('h', 'v', 'c', '1');
    framing.stripHevcParameterSets = true;
  }
  if (!extradata.empty()) {
    vs->codecpar->extradata = static_cast<uint8_t*>(
        av_mallocz(extradata.size() + AV_INPUT_BUFFER_PADDING_SIZE));
    if (!vs->codecpar->extradata) {
      return Status::Fail(kErrEncodeFailed, "extradata");
    }
    std::memcpy(vs->codecpar->extradata, extradata.data(), extradata.size());
    vs->codecpar->extradata_size = static_cast<int>(extradata.size());
  }

  ExportAudioWriter audio;
  if (pcm) {
    auto st = audio.Open(av.fmt, FormatWantsAac(format), pcm.get(), totalUs);
    if (!st.ok) {
      if (opts.audioSource == ExportAudioSource::Pcm) {
        return st;
      }
      // Clip track without a matching encoder in this build: video only, as before.
      VIDEO_LOGI("video.export no audio encoder (%s), video-only",
                 st.errorMessage.c_str());
      pcm.reset();
    } else {
      VIDEO_LOGI("video.export audio enc %s rate=%d src=%d", audio.codecName(),
                 audio.encoderSampleRate(), pcm->sampleRate());
    }
  }

  std::vector<ExportTextTrackWriter> texts;
  texts.reserve(opts.textTracks.size());
  for (const auto& spec : opts.textTracks) {
    ExportTextTrackWriter w;
    auto st = w.Open(av.fmt, spec, totalUs);
    if (!st.ok) {
      return st;
    }
    texts.push_back(std::move(w));
  }

  if (avio_open(&av.fmt->pb, outPath.c_str(), AVIO_FLAG_WRITE) < 0) {
    return Status::Fail(kErrSpoolIo, "avio_open");
  }
  av.openedPath = outPath;
  // The mp4 / mov muxer writes the `colr` atom only when primaries, transfer
  // and matrix are all specified. A source that tagged only some of them
  // (a matrix alone, say) keeps those in the container only if asked to.
  AVDictionary* muxOpts = nullptr;
  if ((format == "mp4" || format == "mov") && encTrack.color.any()) {
    av_dict_set(&muxOpts, "movflags", "+write_colr", 0);
  }
  const int headerRc = avformat_write_header(av.fmt, &muxOpts);
  av_dict_free(&muxOpts);
  if (headerRc < 0) {
    return Status::Fail(kErrEncodeFailed, "write header");
  }
  av.header = true;

  int64_t encodedUs = 0;
  auto writePacket = [&](EncodedPacket pkt) -> Status {
    const int64_t dts = pkt.dtsUs != 0 ? pkt.dtsUs : pkt.ptsUs;
    if (audio.open()) {
      auto st = audio.WriteUntil(dts, cancel);
      if (!st.ok) {
        return st;
      }
    }
    for (auto& t : texts) {
      auto st = t.WriteUntil(dts);
      if (!st.ok) {
        return st;
      }
    }
    encodedUs = std::max(encodedUs, pkt.ptsUs);
    auto st = WriteVideoPacket(av.fmt, vs, std::move(pkt), frameDurUs,
                               opts.codec, framing);
    if (!st.ok) {
      return st;
    }
    progress.Report(videoPercent(encodedUs), encodedUs, ExportPhase::Video);
    return Status::Ok();
  };

  for (auto& pkt : pending) {
    auto st = writePacket(std::move(pkt));
    if (!st.ok) {
      return st;
    }
  }
  pending.clear();

  while (!framesDone) {
    if (Cancelled(cancel)) {
      return Status::Fail(kErrCancelled, "export");
    }
    VideoFrameLease lease;
    Nv12View frame;
    ColorRange range = pixelRange;
    int64_t outPts = 0;
    auto st = frames.Next(&lease, &frame, &range, &outPts, &framesDone);
    if (!st.ok) {
      return st;
    }
    if (framesDone) {
      break;
    }
    std::vector<EncodedPacket> pkts;
    st = encodeFrame(frame, range, outPts, &pkts);
    if (!st.ok) {
      return st;
    }
    for (auto& pkt : pkts) {
      auto wr = writePacket(std::move(pkt));
      if (!wr.ok) {
        return wr;
      }
    }
    if (pkts.empty()) {
      progress.Report(videoPercent(outPts), outPts, ExportPhase::Video);
    }
  }

  std::vector<EncodedPacket> tail;
  if (!flushed) {
    auto fl = encoder->Flush(&tail);
    if (!fl.ok) {
      return fl;
    }
  }
  for (auto& pkt : tail) {
    auto wr = writePacket(std::move(pkt));
    if (!wr.ok) {
      return wr;
    }
  }
  encoder->Close();
  encoderCloser.enc = nullptr;

  // Drop the HW decoder (AImageReader) before the rest of the mux / return-to-JS
  // so Mali is not holding GraphicBuffers while HWUI redraws the File I/O result.
  frames.Close();
  if (stickyDropper.e != nullptr) {
    // A midstream fallback may have changed the decoder since the export began.
    opts.decoderDecision = entry->lastDecoderDecision();
    entry->DropStickySession();
    stickyDropper.e = nullptr;
  }

  progress.Report(99, totalUs, ExportPhase::Finishing);
  if (audio.open()) {
    auto st = audio.Finish(cancel);
    if (!st.ok) {
      return st;
    }
  }
  for (auto& t : texts) {
    auto st = t.Finish();
    if (!st.ok) {
      return st;
    }
  }
  if (!av.Finish()) {
    return Status::Fail(kErrEncodeFailed, "write trailer");
  }
  av.finishedOk = true;

  progress.Done(totalUs);
  VIDEO_LOGI("video.export ok format=%s muxer=%s codec=%s %dx%d dur=%lld path=%s",
             format.c_str(), muxer, VideoCodecName(opts.codec), outW, outH,
             static_cast<long long>(totalUs), outPath.c_str());
  return Status::Ok();
#endif
}

}  // namespace video
}  // namespace sherpa_onnx
