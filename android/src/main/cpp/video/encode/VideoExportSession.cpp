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
#include "live/LiveVideoEntry.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <optional>
#include <fcntl.h>
#include <memory>
#include <unistd.h>
#include <vector>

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
    case ExportPhase::Video:
    default:
      return "video";
  }
}

namespace {

#ifdef HAVE_FFMPEG
bool Cancelled(std::atomic<bool>* flag) {
  return flag != nullptr && flag->load();
}

void EvenDim(int* v) {
  if (*v < 2) {
    *v = 2;
  }
  *v &= ~1;
}

void OutputSize(const VideoTrackInfo& track, int maxSide, int* w, int* h) {
  // displayWidth/Height are already the upright (post-rotation) size. Only the
  // coded-size fallback still needs the rotation applied.
  int dw = track.displayWidth;
  int dh = track.displayHeight;
  if (dw <= 0 || dh <= 0) {
    dw = track.codedWidth;
    dh = track.codedHeight;
    int rot = track.transform.rotationDegrees % 360;
    if (rot < 0) {
      rot += 360;
    }
    if (rot == 90 || rot == 270) {
      std::swap(dw, dh);
    }
  }
  if (maxSide > 0) {
    const int longest = std::max(dw, dh);
    if (longest > maxSide && longest > 0) {
      dw = std::max(2, dw * maxSide / longest);
      dh = std::max(2, dh * maxSide / longest);
    }
  }
  EvenDim(&dw);
  EvenDim(&dh);
  *w = dw;
  *h = dh;
}

int FpsFrom(const Timeline* tl, const VideoTrackInfo& track) {
  if (track.nominalFps.num > 0 && track.nominalFps.den > 0) {
    const int fps =
        (track.nominalFps.num + track.nominalFps.den / 2) / track.nominalFps.den;
    return std::max(1, fps);
  }
  if (tl && tl->frameCount() > 1) {
    const int64_t dur = tl->endUs() - tl->startUs();
    if (dur > 0) {
      return std::max(
          1, static_cast<int>((tl->frameCount() * 1000000LL) / dur));
    }
  }
  return 30;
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

void ParseAnnexBNals(const uint8_t* data, size_t size,
                     std::vector<std::vector<uint8_t>>* nals) {
  nals->clear();
  size_t i = 0;
  auto start = [&](size_t p) -> int {
    if (p + 3 < size && data[p] == 0 && data[p + 1] == 0 && data[p + 2] == 1) {
      return 3;
    }
    if (p + 4 <= size && data[p] == 0 && data[p + 1] == 0 && data[p + 2] == 0 &&
        data[p + 3] == 1) {
      return 4;
    }
    return 0;
  };
  while (i < size) {
    int sc = start(i);
    if (sc == 0) {
      ++i;
      continue;
    }
    i += static_cast<size_t>(sc);
    size_t begin = i;
    size_t j = i;
    while (j < size && start(j) == 0) {
      ++j;
    }
    if (j > begin) {
      nals->emplace_back(data + begin, data + j);
    }
    i = j;
  }
}

std::vector<uint8_t> MakeAvcc(const std::vector<uint8_t>& csd) {
  if (csd.size() >= 7 && csd[0] == 1) {
    return csd;
  }
  if (!BitstreamUtil::LooksAnnexB(csd.data(), csd.size())) {
    return csd;
  }
  std::vector<std::vector<uint8_t>> nals;
  ParseAnnexBNals(csd.data(), csd.size(), &nals);
  std::vector<uint8_t> sps;
  std::vector<uint8_t> pps;
  for (const auto& n : nals) {
    if (n.empty()) {
      continue;
    }
    const uint8_t type = n[0] & 0x1f;
    if (type == 7 && sps.empty()) {
      sps = n;
    } else if (type == 8 && pps.empty()) {
      pps = n;
    }
  }
  if (sps.empty() || pps.empty()) {
    return csd;
  }
  std::vector<uint8_t> avcc;
  avcc.push_back(1);
  avcc.push_back(sps.size() > 1 ? sps[1] : 0x42);
  avcc.push_back(sps.size() > 2 ? sps[2] : 0);
  avcc.push_back(sps.size() > 3 ? sps[3] : 0x1e);
  avcc.push_back(0xff);
  avcc.push_back(0xe1);
  avcc.push_back(static_cast<uint8_t>((sps.size() >> 8) & 0xff));
  avcc.push_back(static_cast<uint8_t>(sps.size() & 0xff));
  avcc.insert(avcc.end(), sps.begin(), sps.end());
  avcc.push_back(1);
  avcc.push_back(static_cast<uint8_t>((pps.size() >> 8) & 0xff));
  avcc.push_back(static_cast<uint8_t>(pps.size() & 0xff));
  avcc.insert(avcc.end(), pps.begin(), pps.end());
  return avcc;
}

/** What the encoder's samples look like and what the muxer must be given. */
struct SampleFraming {
  /** Framing of the encoder's own samples, which is that of its own config. */
  bool encoderAnnexB = false;
  /** Framing the muxer expects, read from the extradata it is given. */
  bool streamAnnexB = false;
  /** Byte width of the length prefix of length-prefixed samples. */
  int nalLenSize = 4;
  /** HEVC `hvc1`: the parameter sets live in the sample entry only. */
  bool stripHevcParameterSets = false;
};

/**
 * Makes a sample use the same framing as the extradata the muxer was given.
 * FFmpeg's mov and matroska muxers read the extradata to decide what the
 * samples look like: Annex-B extradata means "the samples are Annex-B too" and
 * they are rewritten to length-prefixed on the way out. Handing them
 * length-prefixed samples next to Annex-B extradata (what a MediaCodec HEVC
 * encoder produces) makes that rewrite discard every NAL, so the file keeps its
 * sample table and loses all of the data.
 *
 * An encoder's samples always have the framing of its own codec config
 * (MediaCodec and FFmpeg: Annex-B; VideoToolbox: avcC/hvcC with length
 * prefixes), so the framing is known per stream. It is not sniffed per sample:
 * a length-prefixed NAL of 256..511 bytes starts `00 00 01 xx`, which reads as
 * an Annex-B start code.
 */
Status ConformPacketToExtradata(EncodedPacket* pkt, const SampleFraming& f) {
  if (pkt->payload.empty() || f.encoderAnnexB == f.streamAnnexB) {
    return Status::Ok();
  }
  const uint8_t* d = pkt->payload.data();
  const size_t n = pkt->payload.size();
  std::vector<uint8_t> converted;
  auto st = f.encoderAnnexB
                ? BitstreamUtil::AnnexBToAvcc(d, n, &converted)
                : BitstreamUtil::LengthPrefixedToAnnexB(d, n, f.nalLenSize,
                                                        &converted);
  if (!st.ok) {
    return st;
  }
  pkt->payload = std::move(converted);
  return Status::Ok();
}

const char* MuxerName(const std::string& format, VideoCodec codec) {
  if (format == "mp4") {
    return "mp4";
  }
  if (format == "mov") {
    return av_guess_format("mov", nullptr, nullptr) != nullptr ? "mov" : nullptr;
  }
  if (format == "webm" && codec == VideoCodec::Vp9) {
    return "webm";
  }
  if (format == "mkv" || format == "webm") {
    return "matroska";
  }
  return nullptr;
}

AVCodecID AvCodecIdFor(VideoCodec codec) {
  switch (codec) {
    case VideoCodec::Hevc:
      return AV_CODEC_ID_HEVC;
    case VideoCodec::Vp9:
      return AV_CODEC_ID_VP9;
    case VideoCodec::H264:
    default:
      return AV_CODEC_ID_H264;
  }
}

bool FormatWantsAac(const std::string& format) {
  return format == "mp4" || format == "mov";
}

/**
 * Output muxer. The file only counts as an export once Finish() wrote the
 * trailer. Any other exit (error, cancel) writes no trailer and removes the
 * partial file, so a failed export never leaves something that plays like a
 * finished one.
 */
struct AvFmt {
  AVFormatContext* fmt = nullptr;
  bool header = false;
  std::string openedPath;  // set once the output file has been created
  bool finishedOk = false;  // trailer written and file closed

  bool Finish() {
    int rc = 0;
    if (fmt && header) {
      rc = av_write_trailer(fmt);
      header = false;
    }
    if (fmt && fmt->pb) {
      const int cl = avio_closep(&fmt->pb);
      if (rc >= 0) rc = cl;
    }
    return rc >= 0;
  }

  ~AvFmt() {
    if (fmt) {
      if (fmt->pb) {
        avio_closep(&fmt->pb);
      }
      avformat_free_context(fmt);
    }
    if (!openedPath.empty() && !finishedOk) {
      unlink(openedPath.c_str());
    }
  }
};

Status WriteVideoPacket(AVFormatContext* fmt, AVStream* vs,
                        EncodedPacket pkt, int64_t durationUs,
                        VideoCodec codec, const SampleFraming& framing) {
  if (codec != VideoCodec::Vp9) {
    if (framing.stripHevcParameterSets && !pkt.payload.empty()) {
      std::vector<uint8_t> bare;
      bool stripped = false;
      auto sp = BitstreamUtil::StripHevcParameterSets(
          pkt.payload.data(), pkt.payload.size(), framing.encoderAnnexB,
          framing.nalLenSize, &bare, &stripped);
      if (!sp.ok) {
        return sp;
      }
      if (stripped) {
        if (bare.empty()) {
          return Status::Ok();  // a sample of parameter sets only
        }
        pkt.payload = std::move(bare);
      }
    }
    auto st = ConformPacketToExtradata(&pkt, framing);
    if (!st.ok) {
      return st;
    }
  }
  AVPacket* avpkt = av_packet_alloc();
  if (!avpkt) {
    return Status::Fail(kErrEncodeFailed, "av_packet_alloc");
  }
  if (av_new_packet(avpkt, static_cast<int>(pkt.payload.size())) < 0) {
    av_packet_free(&avpkt);
    return Status::Fail(kErrEncodeFailed, "av_new_packet");
  }
  std::memcpy(avpkt->data, pkt.payload.data(), pkt.payload.size());
  // Output time already: PieceFrames numbers the frames from 0.
  avpkt->pts = pkt.ptsUs;
  avpkt->dts = pkt.dtsUs != 0 ? pkt.dtsUs : pkt.ptsUs;
  avpkt->duration = durationUs > 0 ? durationUs : 33333;
  avpkt->stream_index = vs->index;
  if (pkt.flags & kSampleKey) {
    avpkt->flags |= AV_PKT_FLAG_KEY;
  }
  av_packet_rescale_ts(avpkt, AVRational{1, 1000000}, vs->time_base);
  const int wr = av_interleaved_write_frame(fmt, avpkt);
  av_packet_free(&avpkt);
  if (wr < 0) {
    return Status::Fail(kErrEncodeFailed, "write video packet");
  }
  return Status::Ok();
}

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

int64_t FrameGridUs(int64_t frame, int fps) {
  return static_cast<int64_t>(
      std::llround(static_cast<double>(frame) * 1000000.0 / fps));
}

/**
 * Frames a blank of `blankUs` holds on the `fps` grid, by the rule source
 * frames follow: frame k belongs to the blank when its midpoint
 * (k + 1/2) / fps lies in [0, blankUs). A blank shorter than half a frame
 * still holds one frame.
 */
int64_t BlankFrameCount(int64_t blankUs, int fps) {
  // (2k + 1) * 1e6 < 2 * blankUs * fps
  const int64_t num = 2 * blankUs * fps - 1000000;
  const int64_t count = num <= 0 ? 0 : (num + 1999999) / 2000000;
  return std::max<int64_t>(1, count);
}

/**
 * Puts every piece on whole frames, the unit the picture is cut in, so the
 * sound (cut at the same edges), overlays, text cues and the file length all
 * follow the frames that are encoded:
 * - a source piece keeps the frames whose midpoint lies in
 *   [srcFromUs, srcToUs) (SelectPresentationIndices; a piece shorter than a
 *   frame keeps the frame covering its start) and becomes
 *   [first kept pts, end of the last kept frame). Selecting that range again
 *   gives the same frames.
 * - a blank becomes whole frames on the fps grid (BlankFrameCount).
 * The pieces are then laid out back to back from 0 again.
 */
void SnapPlanToFrames(const Timeline& tl, int fps, ExportPlan* plan) {
  const int64_t tlEnd = tl.endUs();
  IterateRequest req;
  req.sampling = SamplingMode::All;
  int64_t cursor = 0;
  for (ExportPiece& p : plan->pieces) {
    p.outStartUs = cursor;
    if (p.blank) {
      p.blankUs = FrameGridUs(BlankFrameCount(p.blankUs, fps), fps);
    } else {
      req.startUs = p.srcFromUs;
      req.endUs = p.srcToUs;
      const std::vector<int64_t> kept = SelectPresentationIndices(tl, req);
      SampleEntry first;
      SampleEntry next;
      if (!kept.empty() && tl.Get(kept.front(), &first).ok) {
        p.srcFromUs = first.ptsUs;
        p.srcToUs = tl.Get(kept.back() + 1, &next).ok ? next.ptsUs : tlEnd;
      }
    }
    cursor += p.durationUs();
  }
  plan->durationUs = cursor;
}

/**
 * Frames of every piece in output order, with their output time: decoded
 * frames of source pieces, `black` at `fps` for blank pieces. The plan must be
 * snapped (SnapPlanToFrames): a source piece's `srcFromUs` is then the pts of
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
        const int64_t pts = p.outStartUs + FrameGridUs(blankFrame_, fps_);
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
  OutputSize(srcTrack, opts.maxSide, &outW, &outH);
  const int fps = FpsFrom(entry->timeline(), srcTrack);
  const int64_t frameDurUs = std::max(1, 1000000 / fps);
  // Range rule (see Timeline::FirstSampleAtOrAfterMid): a piece is the whole
  // frames whose midpoint lies in its range. Picture and sound are both cut
  // at the edges of those frames, so every piece's audio is exactly as long as
  // its picture and A/V stays aligned at every seam.
  SnapPlanToFrames(*entry->timeline(), fps, &plan);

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
