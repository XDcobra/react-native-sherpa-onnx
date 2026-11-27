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
#include <libavutil/channel_layout.h>
#include <libavutil/error.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
}
#endif

namespace sherpa_onnx {
namespace video {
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

RawFrame ViewToRaw(const VideoFrameView& view) {
  RawFrame f;
  f.ptsUs = view.ptsUs;
  f.nv12.width = view.width;
  f.nv12.height = view.height;
  f.nv12.y.data = view.plane[0];
  f.nv12.y.stride = view.stride[0];
  f.nv12.uv.data = view.plane[1];
  f.nv12.uv.stride = view.stride[1];
  return f;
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
                        VideoCodec codec, int64_t baseUs,
                        const SampleFraming& framing) {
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
  // Output time 0 is the first exported frame (the audio track starts there).
  avpkt->pts = pkt.ptsUs - baseUs;
  avpkt->dts = (pkt.dtsUs != 0 ? pkt.dtsUs : pkt.ptsUs) - baseUs;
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

/**
 * Encodes the f32 PCM at `pcmPath` into `as`, after `leadSamples` of silence:
 * output time 0 is the first exported frame, and sound that starts later than
 * it (late audio, or a live buffer that holds its sound from a little after its
 * oldest frame) keeps its time.
 */
Status MuxAudioFromPcm(AVFormatContext* fmt, AVStream* as, AVCodecContext* enc,
                       SwrContext* swr, const std::string& pcmPath,
                       int64_t leadSamples, std::atomic<bool>* cancel) {
  const int fd = open(pcmPath.c_str(), O_RDONLY);
  if (fd < 0) {
    return Status::Fail(kErrSpoolIo, "open pcm");
  }
  std::vector<float> in(static_cast<size_t>(enc->frame_size > 0 ? enc->frame_size
                                                                : 1024) *
                        8);
  AVFrame* frame = av_frame_alloc();
  AVPacket* pkt = av_packet_alloc();
  if (!frame || !pkt) {
    if (frame) av_frame_free(&frame);
    if (pkt) av_packet_free(&pkt);
    close(fd);
    return Status::Fail(kErrEncodeFailed, "audio frame alloc");
  }
  frame->format = enc->sample_fmt;
  frame->sample_rate = enc->sample_rate;
  frame->nb_samples = enc->frame_size > 0 ? enc->frame_size : 1024;
#if LIBAVUTIL_VERSION_MAJOR >= 57
  av_channel_layout_copy(&frame->ch_layout, &enc->ch_layout);
#else
  frame->channel_layout = enc->channel_layout;
  frame->channels = enc->channels;
#endif
  if (av_frame_get_buffer(frame, 0) < 0) {
    av_frame_free(&frame);
    av_packet_free(&pkt);
    close(fd);
    return Status::Fail(kErrEncodeFailed, "audio frame buffer");
  }

  int64_t samplesSent = 0;
  Status fail = Status::Ok();
  auto receive = [&]() -> bool {
    for (;;) {
      const int r = avcodec_receive_packet(enc, pkt);
      if (r == AVERROR(EAGAIN) || r == AVERROR_EOF) {
        return true;
      }
      if (r < 0) {
        fail = Status::Fail(kErrEncodeFailed, "audio receive");
        return false;
      }
      pkt->stream_index = as->index;
      av_packet_rescale_ts(pkt, enc->time_base, as->time_base);
      if (av_interleaved_write_frame(fmt, pkt) < 0) {
        av_packet_unref(pkt);
        fail = Status::Fail(kErrEncodeFailed, "write audio packet");
        return false;
      }
      av_packet_unref(pkt);
    }
  };

  for (;;) {
    if (Cancelled(cancel)) {
      fail = Status::Fail(kErrCancelled, "export audio");
      break;
    }
    const size_t want = static_cast<size_t>(frame->nb_samples) * sizeof(float);
    // Whole encoder frames: the silence first, then the PCM right after it.
    size_t filled = 0;
    if (leadSamples > 0) {
      const int64_t z = std::min<int64_t>(leadSamples, frame->nb_samples);
      std::fill(in.begin(), in.begin() + z, 0.f);
      leadSamples -= z;
      filled = static_cast<size_t>(z);
    }
    if (leadSamples == 0 && filled < static_cast<size_t>(frame->nb_samples)) {
      const ssize_t n = read(fd, in.data() + filled, want - filled * sizeof(float));
      if (n < 0) {
        fail = Status::Fail(kErrSpoolIo, "read pcm");
        break;
      }
      filled += static_cast<size_t>(n) / sizeof(float);
    }
    if (filled == 0) {
      break;
    }
    const int inSamples = static_cast<int>(filled);
    const uint8_t* inPtr = reinterpret_cast<const uint8_t*>(in.data());
    uint8_t* outPtr = frame->data[0];
    const int got = swr_convert(swr, &outPtr, frame->nb_samples, &inPtr, inSamples);
    if (got < 0) {
      fail = Status::Fail(kErrEncodeFailed, "audio swr");
      break;
    }
    if (got == 0) {
      continue;
    }
    frame->nb_samples = got;
    frame->pts = samplesSent;
    samplesSent += got;
    if (avcodec_send_frame(enc, frame) < 0) {
      fail = Status::Fail(kErrEncodeFailed, "audio send");
      break;
    }
    if (!receive()) {
      break;
    }
    frame->nb_samples = enc->frame_size > 0 ? enc->frame_size : 1024;
  }
  if (fail.ok) {
    avcodec_send_frame(enc, nullptr);
    receive();
  }
  av_frame_free(&frame);
  av_packet_free(&pkt);
  close(fd);
  return fail;
}

#endif  // HAVE_FFMPEG

}  // namespace

Status VideoExportSession::Run(const std::string& bufferId,
                               const std::string& outPath,
                               const std::string& format,
                               VideoExportOptions& opts,
                               std::atomic<bool>* cancel, ProgressFn progress) {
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
  VIDEO_LOGI("video.export begin format=%s codec=%s buffer=%s includeAudio=%d",
             format.c_str(), VideoCodecName(opts.codec), bufferId.c_str(),
             opts.includeAudio ? 1 : 0);
#ifndef HAVE_FFMPEG
  (void)opts;
  (void)cancel;
  (void)progress;
  return Status::Fail(kErrFfmpegDisabled, "exportVideo mux");
#else
  if (Cancelled(cancel)) {
    return Status::Fail(kErrCancelled, "export");
  }

  const VideoTrackInfo& srcTrack = entry->packets()->track();
  int outW = 0;
  int outH = 0;
  OutputSize(srcTrack, opts.maxSide, &outW, &outH);
  const int fps = FpsFrom(entry->timeline(), srcTrack);
  const int64_t frameDurUs = std::max(1, 1000000 / fps);

  int64_t fromUs = opts.fromUs;
  int64_t toUs = opts.toUs;
  const int64_t tlStart = entry->timeline()->startUs();
  const int64_t tlEnd = entry->timeline()->endUs();
  // What the buffer still holds. A live buffer's timeline keeps the entries of
  // the frames it dropped (the ring moved on, the spool was capped), so its
  // start is not the start of what can be read.
  const int64_t seekableStart = entry->Info().seekableRange.startUs;
  const bool droppedStart = seekableStart > tlStart;
  if (droppedStart && toUs >= 0 && toUs <= seekableStart) {
    return Status::Fail(kErrFrameEvicted, "toUs is not after the seekable start " +
                                              std::to_string(seekableStart));
  }
  if (fromUs < 0) {
    // Not given: the seekable start.
    fromUs = std::max(tlStart, seekableStart);
  } else if (droppedStart && fromUs < seekableStart) {
    return Status::Fail(kErrFrameEvicted, "fromUs is before the seekable start " +
                                              std::to_string(seekableStart));
  } else if (fromUs < tlStart) {
    fromUs = tlStart;
  }
  if (toUs < 0) {
    toUs = tlEnd;
  }
  if (toUs <= fromUs) {
    return Status::Fail(kErrInvalidArgument, "empty export range");
  }
  const int64_t rangeUs = toUs - fromUs;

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

  IterateRequest ireq;
  ireq.startUs = fromUs;
  ireq.endUs = toUs;
  ireq.sampling = SamplingMode::All;
  ireq.format = VideoPixelFormat::Nv12;
  ireq.maxSide = opts.maxSide;
  ireq.applyTransform = true;
  ireq.packed = true;
  // One forward pass: each frame is encoded once, so the export keeps only
  // the decoder's look-ahead window cached, whatever the clip length.
  ireq.retainInCache = false;
  // Range rule (see Timeline::FirstSampleAtOrAfterMid): the clip is the whole
  // frames whose midpoint lies in [fromUs, toUs). Picture and sound are both
  // cut at the edges of those frames, so the output starts at time 0 with the
  // first frame and the audio is exactly as long as the picture.
  int64_t baseUs = fromUs;
  int64_t audioFromUs = fromUs;
  int64_t audioToUs = toUs;
  {
    const auto picked = SelectPresentationIndices(*entry->timeline(), ireq);
    SampleEntry firstS;
    SampleEntry lastS;
    SampleEntry nextS;
    if (!picked.empty() && entry->timeline()->Get(picked.front(), &firstS).ok &&
        entry->timeline()->Get(picked.back(), &lastS).ok) {
      baseUs = firstS.ptsUs;
      audioFromUs = baseUs;
      audioToUs = entry->timeline()->Get(picked.back() + 1, &nextS).ok
                      ? nextS.ptsUs
                      : tlEnd;
    }
  }
  auto itRes = VideoFrameAccess::Iterate(bufferId, ireq);
  if (!itRes.ok()) {
    return itRes.status;
  }
  VideoFrameIterator it = std::move(itRes.value);

  // The first frame is decoded before the encoder is opened: the encoder is
  // configured once, with the colour description of the pixels it will get,
  // and that is only known from the decoder that really delivers them (a
  // MediaCodec decoder reports its output `color-range` with its first
  // output). The frame is kept and is the first one the encoder sees.
  FrameFeed feed(&it);
  {
    auto first = feed.Prefetch();
    if (!first.ok) {
      return first;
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
  const ColorRange pixelRange = feed.firstRange();
  encTrack.color = ExportColorDescription(srcTrack, pixelRange,
                                          it.KeepsHdrTransfer());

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
    // The decoder was opened first (see above); do not leave it held.
    it = VideoFrameIterator();
    entry->DropStickySession();
    Status fail = Status::Fail(selected.status.errorCode.c_str(),
                               selected.status.errorMessage);
    fail.codecReason =
        sherpa_onnx::codec::ReasonName(selected.decision.fallbackReason);
    fail.codecTier = sherpa_onnx::codec::TierName(selected.decision.tier);
    return fail;
  }
  auto encoder = std::move(selected.backend);

  std::vector<EncodedPacket> pending;
  int64_t lastPts = fromUs;
  auto emitProgress = [&](int64_t pts) {
    lastPts = pts;
    if (!progress) {
      return;
    }
    int pct = 0;
    if (rangeUs > 0) {
      pct = static_cast<int>(
          std::min<int64_t>(100, ((pts - fromUs) * 100) / rangeUs));
    }
    progress(pct, pts);
  };

  // The encoder was told the range of the first frame. A frame that arrives
  // in another range (the decoder fell back midstream, say hardware to FFmpeg,
  // and the new one does not rescale) is converted to that range, so the
  // description stays true for every frame: full to limited is what the
  // first decoder did to the pixels anyway.
  AlignedBuffer rangeBuf;
  auto encodeLease = [&](const VideoFrameLease& lease, ColorRange range,
                         std::vector<EncodedPacket>* dest) -> Status {
    const VideoFrameView& view = lease.view();
    if (view.format != VideoPixelFormat::Nv12 || view.plane[0] == nullptr ||
        view.plane[1] == nullptr) {
      return Status::Fail(kErrDecodeFailed, "export nv12");
    }
    RawFrame raw = ViewToRaw(view);
    if (range != pixelRange) {
      const size_t yBytes = static_cast<size_t>(view.width) * view.height;
      const size_t uvBytes =
          static_cast<size_t>(view.width) * ((view.height + 1) / 2);
      if (rangeBuf.size() < yBytes + uvBytes) {
        auto st = rangeBuf.Allocate(yBytes + uvBytes);
        if (!st.ok) {
          return st;
        }
      }
      MutableNv12 dst;
      dst.width = view.width;
      dst.height = view.height;
      dst.y = {rangeBuf.data(), view.width};
      dst.uv = {rangeBuf.data() + yBytes, view.width};
      ColorConvert::ConvertNv12Range(raw.nv12, range, pixelRange, &dst);
      raw.nv12.y = {dst.y.data, dst.y.stride};
      raw.nv12.uv = {dst.uv.data, dst.uv.stride};
    }
    return encoder->Encode(raw, dest);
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
  size_t pendingBytes = 0;
  bool flushed = false;
  int primed = 0;
  while (needsConfig && encoder->CodecConfig().empty() && !feed.done()) {
    if (primed >= kMaxPrimeFrames || pendingBytes > kMaxPrimeBytes) {
      encoder->Close();
      return Status::Fail(kErrEncodeFailed, "encoder produced no config");
    }
    if (Cancelled(cancel)) {
      encoder->Close();
      return Status::Fail(kErrCancelled, "export");
    }
    ColorRange range = pixelRange;
    auto lease = feed.Next(&range);
    if (!lease.ok()) {
      encoder->Close();
      return lease.status;
    }
    auto st = encodeLease(lease.value, range, &pending);
    if (!st.ok) {
      encoder->Close();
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
      encoder->Close();
      return fl;
    }
    if (encoder->CodecConfig().empty()) {
      encoder->Close();
      return Status::Fail(kErrEncodeFailed, "encoder produced no config");
    }
  }

  const char* muxer = MuxerName(format, opts.codec);
  VIDEO_LOGI("video.export muxer=%s format=%s codec=%s", muxer ? muxer : "null",
             format.c_str(), VideoCodecName(opts.codec));
  if (muxer == nullptr) {
    encoder->Close();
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
    encoder->Close();
    return Status::Fail(kErrEncodeFailed, "alloc muxer");
  }
  AVStream* vs = avformat_new_stream(av.fmt, nullptr);
  if (!vs) {
    encoder->Close();
    return Status::Fail(kErrEncodeFailed, "video stream");
  }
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
      encoder->Close();
      return Status::Fail(kErrEncodeFailed, "extradata");
    }
    std::memcpy(vs->codecpar->extradata, extradata.data(), extradata.size());
    vs->codecpar->extradata_size = static_cast<int>(extradata.size());
  }

  const bool wantAudio = opts.includeAudio &&
                         entry->audioTrack() != nullptr &&
                         entry->audioTrack()->decodable &&
                         entry->audioTimeline() != nullptr &&
                         !entry->audioTimeline()->empty();
  AVStream* as = nullptr;
  AVCodecContext* aenc = nullptr;
  SwrContext* swr = nullptr;
  std::string pcmPath;
  int pcmRate = 0;
  int64_t pcmLeadSamples = 0;
  struct AudioCleanup {
    AVCodecContext** aenc;
    SwrContext** swr;
    std::string* path;
    ~AudioCleanup() {
      if (aenc && *aenc) {
        avcodec_free_context(aenc);
      }
      if (swr && *swr) {
        swr_free(swr);
      }
      if (path && !path->empty()) {
        unlink(path->c_str());
      }
    }
  } audioCleanup{&aenc, &swr, &pcmPath};

  if (wantAudio) {
    AudioExtractOptions aopts;
    aopts.rangeStartUs = audioFromUs;
    aopts.rangeEndUs = audioToUs;
    aopts.targetSampleRate = entry->audioTrack()->sampleRate > 0
                                 ? entry->audioTrack()->sampleRate
                                 : 48000;
    const std::string dir = VideoRegistry::Instance().cacheDir();
    pcmPath = (dir.empty() ? std::string("/tmp") : dir) + "/vid_exp_" +
              UuidV4() + ".f32";
    AudioExtractResult ares;
    auto ast = VideoAudioExtractor::Run(entry, aopts, pcmPath, cancel, nullptr,
                                        &ares);
    if (!ast.ok || ares.numSamples <= 0) {
      VIDEO_LOGI("video.export skip audio code=%s", ast.errorCode.c_str());
      unlink(pcmPath.c_str());
      pcmPath.clear();
    } else {
      pcmRate = ares.sampleRate > 0 ? ares.sampleRate : aopts.targetSampleRate;
      // The extract starts where the sound does, which can be after the
      // range's start: the output has silence until then.
      if (ares.mediaStartUs > audioFromUs) {
        pcmLeadSamples = static_cast<int64_t>(std::llround(
            static_cast<double>(ares.mediaStartUs - audioFromUs) * pcmRate / 1e6));
      }
      const bool aac = FormatWantsAac(format);
      const AVCodec* codec =
          avcodec_find_encoder(aac ? AV_CODEC_ID_AAC : AV_CODEC_ID_OPUS);
      if (!codec) {
        VIDEO_LOGI("video.export no audio encoder, video-only");
        unlink(pcmPath.c_str());
        pcmPath.clear();
      } else {
        aenc = avcodec_alloc_context3(codec);
        if (!aenc) {
          encoder->Close();
          return Status::Fail(kErrEncodeFailed, "audio enc alloc");
        }
        aenc->sample_rate = aac ? pcmRate : 48000;
        aenc->bit_rate = aac ? 128000 : 64000;
#if LIBAVUTIL_VERSION_MAJOR >= 57
        av_channel_layout_default(&aenc->ch_layout, 1);
#else
        aenc->channel_layout = AV_CH_LAYOUT_MONO;
        aenc->channels = 1;
#endif
        aenc->sample_fmt = AV_SAMPLE_FMT_FLTP;
#if defined(AV_CODEC_CONFIG_SAMPLE_FORMAT)
        {
          const void* fmtConfigs = nullptr;
          int fmtNum = 0;
          avcodec_get_supported_config(aenc, codec, AV_CODEC_CONFIG_SAMPLE_FORMAT,
                                       0, &fmtConfigs, &fmtNum);
          if (fmtConfigs && fmtNum > 0) {
            aenc->sample_fmt =
                static_cast<const AVSampleFormat*>(fmtConfigs)[0];
          }
        }
#endif
        aenc->time_base = AVRational{1, aenc->sample_rate};
        if (avcodec_open2(aenc, codec, nullptr) < 0) {
          encoder->Close();
          return Status::Fail(kErrEncodeFailed, "audio enc open");
        }
        VIDEO_LOGI("video.export audio enc %s fmt=%d rate=%d frame=%d",
                   codec->name ? codec->name : "?",
                   static_cast<int>(aenc->sample_fmt), aenc->sample_rate,
                   aenc->frame_size);
        as = avformat_new_stream(av.fmt, nullptr);
        if (!as) {
          encoder->Close();
          return Status::Fail(kErrEncodeFailed, "audio stream");
        }
        if (avcodec_parameters_from_context(as->codecpar, aenc) < 0) {
          encoder->Close();
          return Status::Fail(kErrEncodeFailed, "audio params");
        }
        as->time_base = aenc->time_base;
        AVChannelLayout inLayout;
        AVChannelLayout outLayout;
        av_channel_layout_default(&inLayout, 1);
        av_channel_layout_copy(&outLayout, &aenc->ch_layout);
        const int sr = swr_alloc_set_opts2(
            &swr, &outLayout, aenc->sample_fmt, aenc->sample_rate, &inLayout,
            AV_SAMPLE_FMT_FLT, pcmRate, 0, nullptr);
        av_channel_layout_uninit(&inLayout);
        av_channel_layout_uninit(&outLayout);
        if (sr < 0 || swr == nullptr || swr_init(swr) < 0) {
          encoder->Close();
          return Status::Fail(kErrEncodeFailed, "audio swr");
        }
      }
    }
  }

  if (avio_open(&av.fmt->pb, outPath.c_str(), AVIO_FLAG_WRITE) < 0) {
    encoder->Close();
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
    encoder->Close();
    return Status::Fail(kErrEncodeFailed, "write header");
  }
  av.header = true;

  for (auto& pkt : pending) {
    auto st =
        WriteVideoPacket(av.fmt, vs, std::move(pkt), frameDurUs, opts.codec,
                         baseUs, framing);
    if (!st.ok) {
      encoder->Close();
      return st;
    }
  }
  pending.clear();
  emitProgress(lastPts);

  while (!feed.done()) {
    if (Cancelled(cancel)) {
      encoder->Close();
      return Status::Fail(kErrCancelled, "export");
    }
    ColorRange range = pixelRange;
    auto lease = feed.Next(&range);
    if (!lease.ok()) {
      encoder->Close();
      return lease.status;
    }
    std::vector<EncodedPacket> pkts;
    auto st = encodeLease(lease.value, range, &pkts);
    if (!st.ok) {
      encoder->Close();
      return st;
    }
    for (auto& pkt : pkts) {
      const int64_t pts = pkt.ptsUs;
      auto wr = WriteVideoPacket(av.fmt, vs, std::move(pkt), frameDurUs,
                                opts.codec, baseUs, framing);
      if (!wr.ok) {
        encoder->Close();
        return wr;
      }
      emitProgress(pts);
    }
    if (pkts.empty()) {
      emitProgress(lease.value.view().ptsUs);
    }
  }

  std::vector<EncodedPacket> tail;
  if (!flushed) {
    auto fl = encoder->Flush(&tail);
    if (!fl.ok) {
      encoder->Close();
      return fl;
    }
  }
  encoder->Close();
  for (auto& pkt : tail) {
    const int64_t pts = pkt.ptsUs;
    auto wr =
        WriteVideoPacket(av.fmt, vs, std::move(pkt), frameDurUs, opts.codec,
                         baseUs, framing);
    if (!wr.ok) {
      return wr;
    }
    emitProgress(pts);
  }

  // Drop the HW decoder (AImageReader) before Opus mux / return-to-JS so Mali
  // is not holding GraphicBuffers while HWUI redraws the File I/O result.
  it = VideoFrameIterator();
  // A midstream fallback may have changed the decoder since the export began.
  opts.decoderDecision = entry->lastDecoderDecision();
  entry->DropStickySession();

  if (as && aenc && swr && !pcmPath.empty()) {
    auto ast = MuxAudioFromPcm(av.fmt, as, aenc, swr, pcmPath, pcmLeadSamples, cancel);
    if (!ast.ok) {
      return ast;
    }
  }

  if (!av.Finish()) {
    return Status::Fail(kErrEncodeFailed, "write trailer");
  }
  av.finishedOk = true;

  if (progress) {
    progress(100, toUs);
  }
  VIDEO_LOGI("video.export ok format=%s muxer=%s codec=%s %dx%d path=%s",
             format.c_str(), muxer, VideoCodecName(opts.codec), outW, outH,
             outPath.c_str());
  return Status::Ok();
#endif
}

}  // namespace video
}  // namespace sherpa_onnx
