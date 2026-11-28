#include "demux/FfmpegDemuxer.h"
#include "demux/FfmpegProbe.h"
#include "demux/BitstreamUtil.h"

#include "VideoLog.h"
#include "audio/AudioPriming.h"
#include "core/FileIo.h"
#include "demux/BitstreamUtil.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cstring>
#include <vector>

#ifdef HAVE_FFMPEG
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/display.h>
#include <libavutil/dovi_meta.h>
#include <libavutil/error.h>
#include <libavutil/mastering_display_metadata.h>
#include <libavutil/pixdesc.h>
#include <libavutil/pixfmt.h>
}
#endif

namespace sherpa_onnx {
namespace video {

struct FfmpegDemuxer::Impl {
#ifdef HAVE_FFMPEG
  AVFormatContext* fmt = nullptr;
  AVIOContext* avio = nullptr;
  void* avioOpaque = nullptr;
  uint8_t* avioBuf = nullptr;
  int fd = -1;
  int videoStream = -1;
  int audioStream = -1;
  AVFormatContext* audioFmt = nullptr;
  int64_t pos = 0;
  int64_t size = 0;
  int64_t bytes = 0;
  bool counting = true;
  std::string name;
  bool isMov = false;
#endif
};

#ifdef HAVE_FFMPEG
struct AvioOpaque {
  FfmpegDemuxer::Impl* impl = nullptr;
};

namespace {

int AvioRead(void* opaque, uint8_t* buf, int buf_size) {
  auto* o = static_cast<AvioOpaque*>(opaque);
  if (o == nullptr || o->impl == nullptr || o->impl->fd < 0) {
    return AVERROR(EIO);
  }
  const int64_t n = DefaultFileIo().Pread(o->impl->fd, buf,
                                          static_cast<size_t>(buf_size),
                                          o->impl->pos);
  if (n < 0) {
    return AVERROR(EIO);
  }
  if (n == 0) {
    return AVERROR_EOF;
  }
  o->impl->pos += n;
  if (o->impl->counting) {
    o->impl->bytes += n;
  }
  return static_cast<int>(n);
}

int64_t AvioSeek(void* opaque, int64_t offset, int whence) {
  auto* o = static_cast<AvioOpaque*>(opaque);
  if (o == nullptr || o->impl == nullptr) {
    return AVERROR(EIO);
  }
  if (whence == AVSEEK_SIZE) {
    return o->impl->size;
  }
  int64_t np = o->impl->pos;
  if (whence == SEEK_SET) {
    np = offset;
  } else if (whence == SEEK_CUR) {
    np += offset;
  } else if (whence == SEEK_END) {
    np = o->impl->size + offset;
  }
  if (np < 0) {
    return AVERROR(EINVAL);
  }
  o->impl->pos = np;
  return np;
}

/** Marks a packet that came out of the demuxer without a dts. */
constexpr int64_t kNoDts = INT64_MIN;

/**
 * `packets` are in file (decode) order. Gives every one a dts that increases
 * strictly along that order, which is what the timeline sorts by to recover
 * decode order. Packets without a dts (the first ones of a stream with
 * B-frames in Matroska, which stores presentation times only) take the
 * spacing of the stream backwards from the first packet that has one; a dts
 * that does not advance is nudged by one microsecond.
 */
void RepairDecodeOrderDts(std::vector<SampleEntry>* packets) {
  const size_t n = packets->size();
  size_t firstValid = 0;
  while (firstValid < n && (*packets)[firstValid].dtsUs == kNoDts) {
    ++firstValid;
  }
  if (firstValid == n) {
    for (size_t i = 0; i < n; ++i) {
      (*packets)[i].dtsUs = static_cast<int64_t>(i);
    }
    return;
  }
  if (firstValid > 0) {
    int64_t step = 1;
    for (size_t i = firstValid + 1; i < n; ++i) {
      if ((*packets)[i].dtsUs != kNoDts &&
          (*packets)[i].dtsUs > (*packets)[firstValid].dtsUs) {
        step = std::max<int64_t>(1, (*packets)[i].dtsUs -
                                        (*packets)[firstValid].dtsUs);
        step /= static_cast<int64_t>(i - firstValid);
        step = std::max<int64_t>(1, step);
        break;
      }
    }
    for (size_t i = firstValid; i-- > 0;) {
      (*packets)[i].dtsUs =
          (*packets)[i + 1].dtsUs - step;
    }
  }
  for (size_t i = firstValid + 1; i < n; ++i) {
    auto& d = (*packets)[i].dtsUs;
    if (d == kNoDts || d <= (*packets)[i - 1].dtsUs) {
      d = (*packets)[i - 1].dtsUs + 1;
    }
  }
}

int64_t TbToUs(AVRational tb, int64_t ts) {
  if (ts == AV_NOPTS_VALUE) {
    return 0;
  }
  return av_rescale_q(ts, tb, {1, 1000000});
}

/** The encoder priming the container declares for audio stream `st`, whose first
 *  packet is at `firstTs` (in `tb`), into `info->initialPaddingSamples`. */
void ResolveAudioPrimingInto(AVFormatContext* fmt, AVStream* st, int64_t firstTs,
                             AVRational tb, AudioTrackInfo* info) {
  AudioPrimingSignals s;
  s.sampleRate = st->codecpar->sample_rate;
  s.initialPadding = st->codecpar->initial_padding;
  s.timeBase = {tb.num, tb.den};
  s.firstTs = firstTs;
  if (st->start_time != AV_NOPTS_VALUE) {
    s.startTime = av_rescale_q(st->start_time, st->time_base, tb);
  }
  const AVDictionaryEntry* smpb = av_dict_get(fmt->metadata, "iTunSMPB", nullptr, 0);
  if (smpb == nullptr) {
    smpb = av_dict_get(st->metadata, "iTunSMPB", nullptr, 0);
  }
  if (smpb != nullptr && smpb->value != nullptr) {
    s.iTunSmpb = smpb->value;
  }
  const AudioPriming p = ResolveAudioPriming(s);
  info->initialPaddingSamples = p.samples;
  VIDEO_LOGI("video.audio priming=%lld source=%s (initial_padding=%d)",
             static_cast<long long>(p.samples), AudioPrimingSourceName(p.source),
             st->codecpar->initial_padding);
}

/**
 * Duration of the last of `entries` (sorted audio packets): a whole frame (the
 * codec's frame size, else the spacing of the packets before it: FFmpeg 8 sets
 * no frame size for AAC in MP4), cut at `declaredEndUs` when the stream's
 * declared end lies inside it (the encoder's padding after the last sample is
 * not sound; FFmpeg 9 marks the same cut as discard padding). INT64_MIN: none.
 */
int32_t LastAudioPacketDurationUs(const std::vector<AudioPacketEntry>& entries,
                                  int frameSize, int sampleRate,
                                  int64_t declaredEndUs) {
  if (entries.empty()) {
    return 0;
  }
  int64_t whole = 0;
  if (sampleRate > 0 && frameSize > 0) {
    whole = (1000000LL * frameSize) / sampleRate;
  } else if (entries.size() > 1) {
    whole = entries.back().ptsUs - entries[entries.size() - 2].ptsUs;
  }
  const int64_t lastUs = entries.back().ptsUs;
  if (declaredEndUs != INT64_MIN && declaredEndUs > lastUs &&
      (whole <= 0 || declaredEndUs - lastUs < whole)) {
    whole = declaredEndUs - lastUs;
  }
  return static_cast<int32_t>(std::max<int64_t>(whole, 0));
}

/** Luma bits per sample of the coded stream: 8 when the container is silent. */
int StreamBitDepth(const AVCodecParameters* par) {
  if (par->bits_per_raw_sample > 0) {
    return par->bits_per_raw_sample;
  }
  if (par->format != AV_PIX_FMT_NONE) {
    const AVPixFmtDescriptor* d =
        av_pix_fmt_desc_get(static_cast<AVPixelFormat>(par->format));
    if (d != nullptr && d->comp[0].depth > 0) {
      return d->comp[0].depth;
    }
  }
  // MP4 / MOV are opened without a codec probe, so the parameters are still
  // bare. The codec configuration record names the bit depth (hvcC byte 17)
  // or the profile (avcC byte 1).
  if (par->codec_id == AV_CODEC_ID_HEVC && par->extradata_size >= 23 &&
      par->extradata[0] == 1) {
    return (par->extradata[17] & 7) + 8;
  }
  if (par->codec_id == AV_CODEC_ID_H264 && par->extradata_size >= 4 &&
      par->extradata[0] == 1 && par->extradata[1] == 110 /* High 10 */) {
    return 10;
  }
  // Probed streams (MKV, ...) expose the profile instead.
  if (par->codec_id == AV_CODEC_ID_HEVC && par->profile == 2 /* Main 10 */) {
    return 10;
  }
  if (par->codec_id == AV_CODEC_ID_H264 && par->profile == 110 /* High 10 */) {
    return 10;
  }
  return 8;
}

ColorMatrix MapColorSpace(AVColorSpace spc, int height) {
  switch (spc) {
    case AVCOL_SPC_BT709:
      return ColorMatrix::Bt709;
    case AVCOL_SPC_BT2020_NCL:
    case AVCOL_SPC_BT2020_CL:
      return ColorMatrix::Bt2020;
    case AVCOL_SPC_BT470BG:
    case AVCOL_SPC_SMPTE170M:
      return ColorMatrix::Bt601;
    default:
      return InferColorMatrix(height, ColorMatrix::Bt601, false);
  }
}

int DisplayRotationDegrees(AVStream* st) {
  const uint8_t* data = nullptr;
#if LIBAVFORMAT_VERSION_MAJOR >= 60
  const AVPacketSideData* sd =
      av_packet_side_data_get(st->codecpar->coded_side_data,
                              st->codecpar->nb_coded_side_data,
                              AV_PKT_DATA_DISPLAYMATRIX);
  if (sd && sd->data) {
    data = sd->data;
  }
#endif
  if (data == nullptr) {
    for (int i = 0; i < st->codecpar->nb_coded_side_data; ++i) {
      if (st->codecpar->coded_side_data[i].type == AV_PKT_DATA_DISPLAYMATRIX) {
        data = st->codecpar->coded_side_data[i].data;
        break;
      }
    }
  }
  if (data == nullptr) {
    return 0;
  }
  const double deg = av_display_rotation_get(reinterpret_cast<const int32_t*>(data));
  int r = static_cast<int>(deg >= 0 ? deg + 0.5 : deg - 0.5);
  r = ((r % 360) + 360) % 360;
  // Container rotate=90 is displayed with libyuv 270 (plan §2).
  if (r == 90) {
    return 270;
  }
  if (r == 270) {
    return 90;
  }
  return r;
}

// --- MOV composition offsets ------------------------------------------------
// FFmpeg's MOV index entries carry the DTS only. The PTS is DTS + ctts offset
// (+ a per-stream shift) and FFmpeg computes it on packet read from private
// state. Reading every packet would pull the whole file at open, so the ctts
// box is read from moov instead (the sample table is already there).

uint32_t Be32(const uint8_t* p) {
  return (static_cast<uint32_t>(p[0]) << 24) |
         (static_cast<uint32_t>(p[1]) << 16) |
         (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

uint64_t Be64(const uint8_t* p) {
  return (static_cast<uint64_t>(Be32(p)) << 32) | Be32(p + 4);
}

constexpr uint32_t BoxType(const char (&t)[5]) {
  return (static_cast<uint32_t>(static_cast<uint8_t>(t[0])) << 24) |
         (static_cast<uint32_t>(static_cast<uint8_t>(t[1])) << 16) |
         (static_cast<uint32_t>(static_cast<uint8_t>(t[2])) << 8) |
         static_cast<uint32_t>(static_cast<uint8_t>(t[3]));
}

struct Box {
  uint32_t type = 0;
  const uint8_t* payload = nullptr;
  size_t size = 0;
};

// Next box in [*p, end). False at the end or on a malformed header.
bool NextBox(const uint8_t** p, const uint8_t* end, Box* out) {
  const size_t avail = static_cast<size_t>(end - *p);
  if (avail < 8) {
    return false;
  }
  uint64_t size = Be32(*p);
  size_t header = 8;
  if (size == 1) {
    if (avail < 16) {
      return false;
    }
    size = Be64(*p + 8);
    header = 16;
  } else if (size == 0) {
    size = avail;
  }
  if (size < header || size > avail) {
    return false;
  }
  out->type = Be32(*p + 4);
  out->payload = *p + header;
  out->size = static_cast<size_t>(size) - header;
  *p += size;
  return true;
}

bool FindChild(const Box& parent, uint32_t type, Box* out) {
  const uint8_t* p = parent.payload;
  const uint8_t* end = parent.payload + parent.size;
  Box b;
  while (NextBox(&p, end, &b)) {
    if (b.type == type) {
      *out = b;
      return true;
    }
  }
  return false;
}

// Reads the top-level moov box payload. Counts the bytes like other open reads.
bool ReadMoov(FfmpegDemuxer::Impl* impl, std::vector<uint8_t>* out) {
  constexpr uint64_t kMaxMoov = 64ull << 20;
  int64_t off = 0;
  uint8_t hdr[16];
  while (off + 8 <= impl->size) {
    const int64_t n = DefaultFileIo().Pread(impl->fd, hdr, sizeof(hdr), off);
    if (n < 8) {
      return false;
    }
    if (impl->counting) {
      impl->bytes += n;
    }
    uint64_t size = Be32(hdr);
    uint64_t header = 8;
    if (size == 1) {
      if (n < 16) {
        return false;
      }
      size = Be64(hdr + 8);
      header = 16;
    } else if (size == 0) {
      size = static_cast<uint64_t>(impl->size - off);
    }
    if (size < header ||
        size > static_cast<uint64_t>(impl->size - off)) {
      return false;
    }
    if (Be32(hdr + 4) == BoxType("moov")) {
      const uint64_t payload = size - header;
      if (payload > kMaxMoov) {
        return false;
      }
      out->resize(static_cast<size_t>(payload));
      const int64_t got = DefaultFileIo().Pread(
          impl->fd, out->data(), out->size(),
          off + static_cast<int64_t>(header));
      if (got != static_cast<int64_t>(out->size())) {
        return false;
      }
      if (impl->counting) {
        impl->bytes += got;
      }
      return true;
    }
    off += static_cast<int64_t>(size);
  }
  return false;
}

enum class CttsResult { Found, Absent, Unusable };

// Per-sample composition offsets (decode order, track timescale) of the trak
// with `trackId`. Absent: the track has no ctts (PTS == DTS + shift).
CttsResult ReadMovCompositionOffsets(const std::vector<uint8_t>& moovPayload,
                                     int trackId, size_t expectedSamples,
                                     std::vector<int64_t>* offsets) {
  Box moov{BoxType("moov"), moovPayload.data(), moovPayload.size()};
  const uint8_t* p = moov.payload;
  const uint8_t* end = moov.payload + moov.size;
  Box trak;
  while (NextBox(&p, end, &trak)) {
    if (trak.type != BoxType("trak")) {
      continue;
    }
    Box tkhd;
    if (!FindChild(trak, BoxType("tkhd"), &tkhd) || tkhd.size < 24) {
      continue;
    }
    const size_t idOffset = tkhd.payload[0] == 1 ? 20 : 12;
    if (tkhd.size < idOffset + 4 ||
        static_cast<int>(Be32(tkhd.payload + idOffset)) != trackId) {
      continue;
    }
    Box mdia, minf, stbl, ctts;
    if (!FindChild(trak, BoxType("mdia"), &mdia) ||
        !FindChild(mdia, BoxType("minf"), &minf) ||
        !FindChild(minf, BoxType("stbl"), &stbl)) {
      return CttsResult::Unusable;
    }
    if (!FindChild(stbl, BoxType("ctts"), &ctts)) {
      return CttsResult::Absent;
    }
    if (ctts.size < 8) {
      return CttsResult::Unusable;
    }
    const uint32_t entries = Be32(ctts.payload + 4);
    if (ctts.size < 8 + static_cast<size_t>(entries) * 8) {
      return CttsResult::Unusable;
    }
    offsets->clear();
    offsets->reserve(expectedSamples);
    const uint8_t* e = ctts.payload + 8;
    for (uint32_t i = 0; i < entries; ++i, e += 8) {
      const uint32_t count = Be32(e);
      // Signed like FFmpeg reads it, for version 0 and 1 alike.
      const int64_t offset = static_cast<int32_t>(Be32(e + 4));
      if (count > expectedSamples - offsets->size()) {
        return CttsResult::Unusable;
      }
      offsets->insert(offsets->end(), count, offset);
    }
    return offsets->size() == expectedSamples ? CttsResult::Found
                                              : CttsResult::Unusable;
  }
  return CttsResult::Unusable;
}

/**
 * HEVC: the FFmpeg decoder exports the SPS VUI fields when it opens on the
 * hvcC extradata. (The H.264 decoder only does so once a slice is decoded,
 * hence the SPS reader in BitstreamUtil for H.264.)
 */
ColorDescription HevcVuiColour(const AVCodecParameters* par) {
  ColorDescription c;
  const AVCodec* dec = avcodec_find_decoder(AV_CODEC_ID_HEVC);
  if (dec == nullptr || par->extradata == nullptr || par->extradata_size <= 0) {
    return c;
  }
  AVCodecContext* ctx = avcodec_alloc_context3(dec);
  if (ctx == nullptr) {
    return c;
  }
  if (avcodec_parameters_to_context(ctx, par) >= 0) {
    ctx->thread_count = 1;
    if (avcodec_open2(ctx, dec, nullptr) >= 0) {
      c.primaries = static_cast<int>(ctx->color_primaries);
      c.transfer = static_cast<int>(ctx->color_trc);
      c.matrix = static_cast<int>(ctx->colorspace);
      c.range = ctx->color_range == AVCOL_RANGE_MPEG   ? 1
                : ctx->color_range == AVCOL_RANGE_JPEG ? 2
                                                       : 0;
    }
  }
  avcodec_free_context(&ctx);
  return c;
}

}  // namespace

int StreamDisplayRotationDegrees(AVStream* st) { return DisplayRotationDegrees(st); }

ColorDescription ReadStreamColour(const AVCodecParameters* par) {
  ColorDescription c;
  c.primaries = static_cast<int>(par->color_primaries);
  c.transfer = static_cast<int>(par->color_trc);
  c.matrix = static_cast<int>(par->color_space);
  c.range = par->color_range == AVCOL_RANGE_MPEG   ? 1
            : par->color_range == AVCOL_RANGE_JPEG ? 2
                                                   : 0;
  if (c.primaries != 2 && c.transfer != 2 && c.matrix != 2 && c.range != 0) {
    return c;  // the container said it all
  }
  if (par->extradata == nullptr || par->extradata_size <= 0) {
    return c;
  }
  ColorDescription vui;
  if (par->codec_id == AV_CODEC_ID_H264) {
    // avcC only: Annex-B extradata (raw streams) is not an MP4 / MOV case.
    const std::vector<uint8_t> avcc(par->extradata,
                                    par->extradata + par->extradata_size);
    BitstreamUtil::ReadH264SpsColour(avcc, &vui);
  } else if (par->codec_id == AV_CODEC_ID_HEVC) {
    vui = HevcVuiColour(par);
  }
  return FillUnspecifiedColour(c, vui);
}

int StreamCodedBitDepth(const AVCodecParameters* par) { return StreamBitDepth(par); }

namespace {

double Q(AVRational r) { return r.den != 0 ? static_cast<double>(r.num) / r.den : 0.0; }

}  // namespace

void ReadStreamColourExtras(AVStream* st, const PreadFn& pread, int64_t fileSize, bool isMov,
                            StreamColourExtras* out) {
  *out = StreamColourExtras{};
  const AVCodecParameters* par = st->codecpar;
  const AVPacketSideData* sd = par->coded_side_data;
  const int nsd = par->nb_coded_side_data;
  if (const AVPacketSideData* m =
          av_packet_side_data_get(sd, nsd, AV_PKT_DATA_MASTERING_DISPLAY_METADATA)) {
    const auto* md = reinterpret_cast<const AVMasteringDisplayMetadata*>(m->data);
    if (m->size >= sizeof(AVMasteringDisplayMetadata) && md->has_luminance) {
      out->hdr.hasMastering = true;
      out->hdr.maxLuminance = Q(md->max_luminance);
      out->hdr.minLuminance = Q(md->min_luminance);
      if (md->has_primaries) {
        for (int c = 0; c < 3; ++c) {
          out->hdr.primaries[c * 2] = Q(md->display_primaries[c][0]);
          out->hdr.primaries[c * 2 + 1] = Q(md->display_primaries[c][1]);
        }
        out->hdr.primaries[6] = Q(md->white_point[0]);
        out->hdr.primaries[7] = Q(md->white_point[1]);
      }
    }
  }
  if (const AVPacketSideData* l = av_packet_side_data_get(sd, nsd, AV_PKT_DATA_CONTENT_LIGHT_LEVEL)) {
    const auto* cl = reinterpret_cast<const AVContentLightMetadata*>(l->data);
    if (l->size >= sizeof(AVContentLightMetadata)) {
      out->hdr.hasContentLight = true;
      out->hdr.maxCll = static_cast<int>(cl->MaxCLL);
      out->hdr.maxFall = static_cast<int>(cl->MaxFALL);
    }
  }
  if (const AVPacketSideData* d = av_packet_side_data_get(sd, nsd, AV_PKT_DATA_DOVI_CONF)) {
    const auto* dv = reinterpret_cast<const AVDOVIDecoderConfigurationRecord*>(d->data);
    if (d->size >= sizeof(AVDOVIDecoderConfigurationRecord)) {
      out->dolbyVision.profile = dv->dv_profile;
      out->dolbyVision.level = dv->dv_level;
      out->dolbyVision.rpu = dv->rpu_present_flag != 0;
      out->dolbyVision.enhancementLayer = dv->el_present_flag != 0;
      out->dolbyVision.baseLayer = dv->bl_present_flag != 0;
      out->dolbyVision.compatibility = dv->dv_bl_signal_compatibility_id;
    }
  }
  if (par->codec_id == AV_CODEC_ID_HEVC) {
    if (par->extradata != nullptr && par->extradata_size > 0) {
      ScanHevcConfigForHdr(par->extradata, static_cast<size_t>(par->extradata_size), &out->hdr);
    }
  }
  if (isMov && pread) {
    std::vector<uint8_t> moov;
    if (ReadMoovPayload(pread, fileSize, &moov)) {
      out->log = FindMovLogCurve(moov.data(), moov.size());
    }
  }
}

void ApplyStreamColourExtras(const StreamColourExtras& x, HdrStaticInfo* hdr,
                             DolbyVisionConfig* dv, StreamLogCurve* log) {
  *hdr = x.hdr;
  *dv = x.dolbyVision;
  *log = x.log;
}
#endif  // HAVE_FFMPEG

FfmpegDemuxer::FfmpegDemuxer() : impl_(std::make_unique<Impl>()) {}

FfmpegDemuxer::~FfmpegDemuxer() { Close(); }

void FfmpegDemuxer::Close() {
#ifdef HAVE_FFMPEG
  if (impl_->audioFmt) {
    avformat_close_input(&impl_->audioFmt);
    impl_->audioFmt = nullptr;
  }
  if (impl_->fmt) {
    avformat_close_input(&impl_->fmt);
    impl_->fmt = nullptr;
  }
  if (impl_->avio) {
    av_freep(&impl_->avio->buffer);
    avio_context_free(&impl_->avio);
  }
  delete static_cast<AvioOpaque*>(impl_->avioOpaque);
  impl_->avioOpaque = nullptr;
  if (impl_->fd >= 0) {
    DefaultFileIo().Close(impl_->fd);
    impl_->fd = -1;
  }
#endif
}

Status FfmpegDemuxer::Open(const std::string& path) {
#ifndef HAVE_FFMPEG
  (void)path;
  return Status::Fail(kErrFfmpegDisabled, "FFmpeg disabled");
#else
  Close();
  path_ = path;
  impl_->fd = DefaultFileIo().Open(path.c_str(), O_RDONLY, 0);
  if (impl_->fd < 0) {
    return Status::Fail(kErrFileCorrupt, "open container");
  }
  struct stat stbuf {};
  if (::fstat(impl_->fd, &stbuf) != 0) {
    return Status::Fail(kErrFileCorrupt, "stat container");
  }
  impl_->size = stbuf.st_size;
  impl_->pos = 0;
  impl_->bytes = 0;
  impl_->counting = true;

  constexpr int kBuf = 4096;
  impl_->avioBuf = static_cast<uint8_t*>(av_malloc(kBuf));
  auto* opaque = new AvioOpaque{impl_.get()};
  impl_->avioOpaque = opaque;
  impl_->avio =
      avio_alloc_context(impl_->avioBuf, kBuf, 0, opaque, AvioRead, nullptr,
                         AvioSeek);
  if (!impl_->avio) {
    delete opaque;
    impl_->avioOpaque = nullptr;
    return Status::Fail(kErrFileCorrupt, "avio");
  }

  impl_->fmt = avformat_alloc_context();
  impl_->fmt->pb = impl_->avio;
  impl_->fmt->flags |= AVFMT_FLAG_CUSTOM_IO;
  AVDictionary* opts = nullptr;
  av_dict_set(&opts, "probesize", "32768", 0);
  av_dict_set(&opts, "analyzeduration", "0", 0);
  int err = avformat_open_input(&impl_->fmt, path.c_str(), nullptr, &opts);
  av_dict_free(&opts);
  if (err < 0) {
    char buf[128];
    av_strerror(err, buf, sizeof(buf));
    VIDEO_LOGE("video.demux open failed %s", buf);
    return Status::Fail(kErrContainerUnsupported, buf);
  }

  const char* name = impl_->fmt->iformat && impl_->fmt->iformat->name
                         ? impl_->fmt->iformat->name
                         : "";
  impl_->name = name;
  impl_->isMov = std::strstr(name, "mov") != nullptr ||
                 std::strstr(name, "mp4") != nullptr;
  usesPread_ = impl_->isMov;

  if (!impl_->isMov) {
    // MOV gets a full sample table from moov. Matroska Cues are optional and
    // often at EOF; find_stream_info walks clusters without a codec open
    // (pass nullptr — this is not format probesize).
    if (avformat_find_stream_info(impl_->fmt, nullptr) < 0) {
      VIDEO_LOGW("video.demux stream info incomplete format=%s", name);
    }
  }

  impl_->videoStream = -1;
  for (unsigned i = 0; i < impl_->fmt->nb_streams; ++i) {
    if (impl_->fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) {
      impl_->videoStream = static_cast<int>(i);
      break;
    }
  }
  if (impl_->videoStream < 0) {
    return Status::Fail(kErrNoVideoTrack, "no video stream");
  }
  for (unsigned i = 0; i < impl_->fmt->nb_streams; ++i) {
    if (impl_->fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) {
      impl_->audioStream = static_cast<int>(i);
      impl_->fmt->streams[i]->discard = AVDISCARD_ALL;
      break;
    }
  }
  if (impl_->audioStream < 0) {
    const int best = av_find_best_stream(impl_->fmt, AVMEDIA_TYPE_AUDIO, -1,
                                         impl_->videoStream, nullptr, 0);
    if (best >= 0) {
      impl_->audioStream = best;
      impl_->fmt->streams[best]->discard = AVDISCARD_ALL;
    }
  }
  AVStream* st = impl_->fmt->streams[impl_->videoStream];
  AVCodecParameters* par = st->codecpar;
  if (par->codec_id == AV_CODEC_ID_H264) {
    track_.codec = VideoCodec::H264;
  } else if (par->codec_id == AV_CODEC_ID_HEVC) {
    track_.codec = VideoCodec::Hevc;
  } else if (par->codec_id == AV_CODEC_ID_VP9) {
    track_.codec = VideoCodec::Vp9;
  } else {
    return Status::Fail(kErrCodecUnsupported, avcodec_get_name(par->codec_id));
  }
  track_.codedWidth = par->width;
  track_.codedHeight = par->height;
  track_.bitDepth = StreamBitDepth(par);
  track_.displayWidth = par->width;
  track_.displayHeight = par->height;
  track_.transform.rotationDegrees = DisplayRotationDegrees(st);
  if (track_.transform.rotationDegrees == 90 ||
      track_.transform.rotationDegrees == 270) {
    std::swap(track_.displayWidth, track_.displayHeight);
  }
  // Container tags, with the SPS VUI filling what they leave unspecified (an
  // MP4 / MOV is opened without a codec probe). Matrix and range both come
  // from this one description.
  track_.color = ReadStreamColour(par);
  {
    // E25: HDR metadata, Dolby Vision and Apple's log curve.
    StreamColourExtras extras;
    const int fd = impl_->fd;
    ReadStreamColourExtras(
        st,
        [fd](void* buf, size_t n, int64_t off) { return DefaultFileIo().Pread(fd, buf, n, off); },
        impl_->size, impl_->isMov, &extras);
    ApplyStreamColourExtras(extras, &track_.hdr, &track_.dolbyVision, &track_.log);
  }
  track_.matrix =
      MapColorSpace(static_cast<AVColorSpace>(track_.color.matrix), par->height);
  track_.range = track_.color.range == 2 ? ColorRange::Full : ColorRange::Limited;
  if (st->avg_frame_rate.num > 0 && st->avg_frame_rate.den > 0) {
    track_.nominalFps = {st->avg_frame_rate.num, st->avg_frame_rate.den};
  }
  if (par->extradata && par->extradata_size > 0) {
    track_.codecConfig.assign(par->extradata,
                              par->extradata + par->extradata_size);
  }

  auto stIdx = BuildIndex();
  if (!stIdx.ok) {
    return stIdx;
  }
  if (impl_->audioStream >= 0) {
    auto ast = BuildAudioIndex();
    if (!ast.ok) {
      VIDEO_LOGW("video.audio index failed %s", ast.errorMessage.c_str());
      audio_.reset();
    }
  }
  auto scanned = EnsurePacketIndex();
  if (!scanned.ok) {
    return scanned;
  }
  // E25: phone encoders often carry the HDR10 SEI only in the first access
  // unit (not in the hvcC): read it from the first sample when the
  // configuration and the container said nothing.
  if (track_.codec == VideoCodec::Hevc && !track_.hdr.hasMastering &&
      !track_.hdr.hasContentLight && timeline_.frameCount() > 0) {
    SampleEntry first;
    if (timeline_.Get(0, &first).ok && first.fileOffset >= 0 && first.size > 0 &&
        first.size <= (4u << 20)) {
      std::vector<uint8_t> au(first.size);
      if (DefaultFileIo().Pread(impl_->fd, au.data(), au.size(), first.fileOffset) ==
          static_cast<int64_t>(au.size())) {
        const int lengthSize = BitstreamUtil::NalLengthSize(VideoCodec::Hevc, track_.codecConfig);
        ScanHevcAccessUnitForHdr(au.data(), au.size(),
                                 BitstreamUtil::LooksAnnexB(au.data(), au.size()) ? 0 : lengthSize,
                                 &track_.hdr);
      }
    }
  }
  impl_->counting = false;
  openBytes_ = impl_->bytes;
  VIDEO_LOGI("video.demux open %s codec=%s config=%zu frames=%lld bytes=%lld",
             name, VideoCodecName(track_.codec), track_.codecConfig.size(),
             static_cast<long long>(timeline_.frameCount()),
             static_cast<long long>(openBytes_));
  return Status::Ok();
#endif
}

Status FfmpegDemuxer::BuildIndex() {
#ifndef HAVE_FFMPEG
  return Status::Fail(kErrFfmpegDisabled, "FFmpeg disabled");
#else
  AVStream* st = impl_->fmt->streams[impl_->videoStream];
  const int n = avformat_index_get_entries_count(st);
  std::vector<SampleEntry> samples;
  if (n > 0) {
    samples.reserve(static_cast<size_t>(n));
    std::vector<int64_t> dtsTb;
    dtsTb.reserve(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) {
      const AVIndexEntry* e = avformat_index_get_entry(st, i);
      if (!e) {
        continue;
      }
      SampleEntry s;
      // MOV index timestamps are DTS; Matroska cues carry the PTS.
      s.ptsUs = TbToUs(st->time_base, e->timestamp);
      s.dtsUs = s.ptsUs;
      s.fileOffset = e->pos;
      s.size = static_cast<uint32_t>(e->size > 0 ? e->size : 0);
      if (e->flags & AVINDEX_KEYFRAME) {
        s.flags |= kSampleKey;
      }
      samples.push_back(s);
      dtsTb.push_back(e->timestamp);
    }
    if (impl_->isMov) {
      auto pres = ApplyMovPresentationTimes(dtsTb, &samples);
      if (!pres.ok) {
        // Fragmented MP4 (offsets in moof/trun), compressed moov, edit lists
        // that re-map samples: take FFmpeg's packet times (reads the file).
        VIDEO_LOGW("video.demux mov pts from index unusable (%s), scanning",
                   pres.errorMessage.c_str());
        std::vector<SampleEntry> scanned;
        auto sc = ScanContainerPackets(&scanned, nullptr);
        if (!sc.ok) {
          return sc;
        }
        if (scanned.empty()) {
          return Status::Fail(kErrFileCorrupt, "no video samples");
        }
        samples = std::move(scanned);
      }
    }
    std::sort(samples.begin(), samples.end(),
              [](const SampleEntry& a, const SampleEntry& b) {
                return a.ptsUs < b.ptsUs;
              });
    frameCountExact_ = impl_->isMov;
    indexState_ = IndexState::Complete;
    if (!impl_->isMov) {
      // Matroska cues are keyframes only.
      bool onlyKeys = true;
      for (const auto& s : samples) {
        if ((s.flags & kSampleKey) == 0) {
          onlyKeys = false;
          break;
        }
      }
      if (onlyKeys && samples.size() < 2) {
        frameCountExact_ = false;
        indexState_ = IndexState::Building;
      } else if (onlyKeys) {
        frameCountExact_ = false;
        indexState_ = IndexState::Complete;
      }
    }
  } else {
    frameCountExact_ = false;
    indexState_ = IndexState::Building;
  }
  timeline_.AssignImmutable(std::move(samples));
  return Status::Ok();
#endif
}

Status FfmpegDemuxer::ApplyMovPresentationTimes(
    const std::vector<int64_t>& dtsTb, std::vector<SampleEntry>* samples) {
#ifndef HAVE_FFMPEG
  (void)dtsTb;
  (void)samples;
  return Status::Fail(kErrFfmpegDisabled, "FFmpeg disabled");
#else
  if (samples->empty() || dtsTb.size() != samples->size()) {
    return Status::Fail(kErrFileCorrupt, "index");
  }
  AVStream* st = impl_->fmt->streams[impl_->videoStream];
  std::vector<uint8_t> moov;
  if (!ReadMoov(impl_.get(), &moov)) {
    return Status::Fail(kErrFileCorrupt, "moov");
  }
  std::vector<int64_t> offsets;
  switch (ReadMovCompositionOffsets(moov, st->id, samples->size(), &offsets)) {
    case CttsResult::Found:
      break;
    case CttsResult::Absent:
      offsets.assign(samples->size(), 0);
      break;
    case CttsResult::Unusable:
      return Status::Fail(kErrFileCorrupt, "ctts");
  }

  // The per-stream shift (negative ctts, edit list) is FFmpeg-internal: take
  // it from the first packets FFmpeg reads and check the mapping on them.
  constexpr int kVerifyPackets = 8;
  constexpr int kMaxReads = 64;
  int64_t shift = 0;
  int verified = 0;
  Status result = Status::Ok();
  AVPacket* pkt = av_packet_alloc();
  if (pkt == nullptr) {
    return Status::Fail(kErrFileCorrupt, "packet alloc");
  }
  for (int reads = 0; reads < kMaxReads && verified < kVerifyPackets;
       ++reads) {
    if (av_read_frame(impl_->fmt, pkt) < 0) {
      break;
    }
    if (pkt->stream_index != impl_->videoStream) {
      av_packet_unref(pkt);
      continue;
    }
    const int64_t pos = pkt->pos;
    const int64_t dts = pkt->dts;
    const int64_t pts = pkt->pts;
    av_packet_unref(pkt);
    size_t k = 0;
    while (k < samples->size() &&
           ((*samples)[k].fileOffset != pos || dtsTb[k] != dts)) {
      ++k;
    }
    if (k == samples->size() || pts == AV_NOPTS_VALUE) {
      result = Status::Fail(kErrFileCorrupt, "packet not in index");
      break;
    }
    const int64_t s = pts - (dtsTb[k] + offsets[k]);
    if (verified == 0) {
      shift = s;
    } else if (s != shift) {
      result = Status::Fail(kErrFileCorrupt, "ctts mismatch");
      break;
    }
    ++verified;
  }
  av_packet_free(&pkt);
  // Packets are read by pread from here on; leave FFmpeg at the start anyway.
  (void)av_seek_frame(impl_->fmt, impl_->videoStream, INT64_MIN,
                      AVSEEK_FLAG_BACKWARD);
  if (!result.ok) {
    return result;
  }
  if (verified == 0) {
    return Status::Fail(kErrFileCorrupt, "no video packet");
  }
  for (size_t i = 0; i < samples->size(); ++i) {
    (*samples)[i].dtsUs = TbToUs(st->time_base, dtsTb[i]);
    (*samples)[i].ptsUs = TbToUs(st->time_base, dtsTb[i] + offsets[i] + shift);
  }
  return Status::Ok();
#endif
}

Status FfmpegDemuxer::ScanContainerPackets(std::vector<SampleEntry>* video,
                                           std::vector<AudioPacketEntry>* audio) {
#ifndef HAVE_FFMPEG
  (void)video;
  (void)audio;
  return Status::Fail(kErrFfmpegDisabled, "FFmpeg disabled");
#else
  if (impl_->fmt == nullptr || impl_->videoStream < 0) {
    return Status::Fail(kErrFileCorrupt, "scan: no format");
  }
  AVStream* vst = impl_->fmt->streams[impl_->videoStream];
  AVStream* ast = impl_->audioStream >= 0
                      ? impl_->fmt->streams[impl_->audioStream]
                      : nullptr;
  // Open() sets audio to AVDISCARD_ALL on the video demux context so video
  // packet reads stay pure. Temporarily accept audio while scanning indexes.
  AVDiscard prevAudioDiscard = AVDISCARD_NONE;
  if (audio && ast) {
    prevAudioDiscard = ast->discard;
    ast->discard = AVDISCARD_DEFAULT;
  }
  // After find_stream_info the demuxer is often at EOF. Seek by timestamp
  // (not byte 0 — that rewinds past the EBML header). When audio is scanned
  // the seek goes through the audio stream: Matroska drops every block before
  // the seek target, and a video seek to 0 lands on the first video cue at 0,
  // which left out the first audio packet (an Opus or MP3 stream starts with
  // a negative-pts packet that carries the priming). The audio stream has no
  // cues, so its seek starts at the first cluster and keeps every packet.
  const int seekStream =
      (audio && ast) ? impl_->audioStream : impl_->videoStream;
  const int seekErr =
      av_seek_frame(impl_->fmt, seekStream, (audio && ast) ? INT64_MIN : 0,
                    AVSEEK_FLAG_BACKWARD);
  VIDEO_LOGI("video.demux scan seek err=%d stream=%d", seekErr, seekStream);
  AVPacket* pkt = av_packet_alloc();
  if (pkt == nullptr) {
    if (audio && ast) {
      ast->discard = prevAudioDiscard;
    }
    return Status::Fail(kErrFileCorrupt, "scan: packet alloc");
  }
  while (true) {
    const int err = av_read_frame(impl_->fmt, pkt);
    if (err == AVERROR_EOF) {
      break;
    }
    if (err < 0) {
      av_packet_free(&pkt);
      if (audio && ast) {
        ast->discard = prevAudioDiscard;
      }
      return Status::Fail(kErrFileCorrupt, "scan: av_read_frame");
    }
    if (video && pkt->stream_index == impl_->videoStream) {
      const int64_t ts =
          pkt->pts != AV_NOPTS_VALUE ? pkt->pts : pkt->dts;
      SampleEntry s;
      s.ptsUs = TbToUs(vst->time_base, ts);
      // Matroska stores no dts, and the first packets of a reordered stream
      // have none at all: leave a marker, RepairDecodeOrderDts fills it.
      s.dtsUs = pkt->dts != AV_NOPTS_VALUE
                    ? TbToUs(vst->time_base, pkt->dts)
                    : kNoDts;
      s.fileOffset = pkt->pos;
      s.size = static_cast<uint32_t>(pkt->size > 0 ? pkt->size : 0);
      if (pkt->flags & AV_PKT_FLAG_KEY) {
        s.flags |= kSampleKey;
      }
      video->push_back(s);
    } else if (audio && ast && pkt->stream_index == impl_->audioStream) {
      const int64_t ts =
          pkt->pts != AV_NOPTS_VALUE ? pkt->pts : pkt->dts;
      AudioPacketEntry a;
      a.ptsUs = TbToUs(ast->time_base, ts);
      a.fileOffset = pkt->pos;
      a.size = static_cast<uint32_t>(pkt->size > 0 ? pkt->size : 0);
      audio->push_back(a);
    }
    av_packet_unref(pkt);
  }
  av_packet_free(&pkt);
  if (audio && ast) {
    ast->discard = prevAudioDiscard;
  }
  if (video) {
    RepairDecodeOrderDts(video);
  }
  (void)av_seek_frame(impl_->fmt, impl_->videoStream, INT64_MIN,
                      AVSEEK_FLAG_BACKWARD);
  return Status::Ok();
#endif
}

Status FfmpegDemuxer::EnsurePacketIndex() {
#ifndef HAVE_FFMPEG
  return Status::Ok();
#else
  if (impl_->isMov) {
    return Status::Ok();
  }
  // Cues are keyframes only. One cue → timeline size 1, which is enough for
  // decode-one-still but MediaCodec encode needs several frames for CSD.
  const bool needVideo =
      timeline_.empty() || indexState_ == IndexState::Building ||
      !frameCountExact_;
  const bool needAudio = impl_->audioStream >= 0 && audio_.has_value() &&
                         audioTimeline_.empty();
  if (!needVideo && !needAudio) {
    return Status::Ok();
  }
  std::vector<SampleEntry> video;
  std::vector<AudioPacketEntry> audio;
  auto st = ScanContainerPackets(needVideo ? &video : nullptr,
                                 needAudio ? &audio : nullptr);
  if (!st.ok) {
    return st;
  }
  if (needVideo) {
    std::sort(video.begin(), video.end(),
              [](const SampleEntry& a, const SampleEntry& b) {
                return a.ptsUs < b.ptsUs;
              });
    VIDEO_LOGI("video.demux scan packets=%zu had=%lld", video.size(),
               static_cast<long long>(timeline_.frameCount()));
    if (!video.empty() &&
        video.size() >= static_cast<size_t>(std::max<int64_t>(0, timeline_.frameCount()))) {
      timeline_.AssignImmutable(std::move(video));
      packetOffsets_ = true;
      frameCountExact_ = true;
      indexState_ = IndexState::Complete;
    } else if (timeline_.empty()) {
      return Status::Fail(kErrFileCorrupt, "no video samples");
    }
  }
  if (needAudio) {
    std::sort(audio.begin(), audio.end(),
              [](const AudioPacketEntry& a, const AudioPacketEntry& b) {
                return a.ptsUs < b.ptsUs;
              });
    const int frameSize = audio_->frameSize;
    const int sampleRate = audio_->sampleRate;
    if (!audio.empty()) {
      audio_->startUs = audio.front().ptsUs;
      ResolveAudioPrimingInto(impl_->fmt, impl_->fmt->streams[impl_->audioStream],
                              audio.front().ptsUs, {1, 1000000}, &*audio_);
    }
    for (size_t i = 0; i + 1 < audio.size(); ++i) {
      audio[i].durationUs =
          static_cast<int32_t>(audio[i + 1].ptsUs - audio[i].ptsUs);
    }
    if (!audio.empty()) {
      audio.back().durationUs =
          LastAudioPacketDurationUs(audio, frameSize, sampleRate, INT64_MIN);
    }
    VIDEO_LOGI("video.audio scan packets=%zu", audio.size());
    audioTimeline_.AssignImmutable(std::move(audio));
  }
  return Status::Ok();
#endif
}

Status FfmpegDemuxer::GetSample(int64_t decodeIndex, SampleEntry* out) const {
  const int64_t p = timeline_.PresentationOfDecode(decodeIndex);
  return timeline_.Get(p, out);
}

Status FfmpegDemuxer::ReadPacket(int64_t decodeIndex, EncodedPacket* out) {
#ifndef HAVE_FFMPEG
  (void)decodeIndex;
  (void)out;
  return Status::Fail(kErrFfmpegDisabled, "FFmpeg disabled");
#else
  if (usesPread_) {
    return ReadMovByPread(decodeIndex, out);
  }
  return ReadMatroska(decodeIndex, out);
#endif
}

Status FfmpegDemuxer::ReadMovByPread(int64_t decodeIndex, EncodedPacket* out) {
#ifndef HAVE_FFMPEG
  (void)decodeIndex;
  (void)out;
  return Status::Fail(kErrFfmpegDisabled, "FFmpeg disabled");
#else
  SampleEntry s;
  auto st = GetSample(decodeIndex, &s);
  if (!st.ok) {
    return st;
  }
  if (s.fileOffset < 0 || s.size == 0) {
    return Status::Fail(kErrFileCorrupt, "sample offset");
  }
  EncodedPacket pkt;
  pkt.ptsUs = s.ptsUs;
  pkt.dtsUs = s.dtsUs;
  pkt.flags = s.flags;
  pkt.payload.resize(s.size);
  const int64_t n =
      DefaultFileIo().Pread(impl_->fd, pkt.payload.data(), s.size, s.fileOffset);
  if (n != static_cast<int64_t>(s.size)) {
    return Status::Fail(kErrFileCorrupt, "pread sample");
  }
  *out = std::move(pkt);
  return Status::Ok();
#endif
}

Status FfmpegDemuxer::ReadMatroska(int64_t decodeIndex, EncodedPacket* out) {
#ifndef HAVE_FFMPEG
  (void)decodeIndex;
  (void)out;
  return Status::Fail(kErrFfmpegDisabled, "FFmpeg disabled");
#else
  SampleEntry s;
  auto gst = GetSample(decodeIndex, &s);
  if (!gst.ok) {
    return gst;
  }
  AVStream* st = impl_->fmt->streams[impl_->videoStream];
  const int64_t ts = av_rescale_q(s.ptsUs, {1, 1000000}, st->time_base);
  int err = av_seek_frame(impl_->fmt, impl_->videoStream, ts,
                          AVSEEK_FLAG_BACKWARD);
  if (err < 0) {
    return Status::Fail(kErrDecodeFailed, "av_seek_frame");
  }
  AVPacket* pkt = av_packet_alloc();
  while (true) {
    err = av_read_frame(impl_->fmt, pkt);
    if (err < 0) {
      av_packet_free(&pkt);
      return Status::Fail(kErrFileCorrupt, "av_read_frame");
    }
    if (pkt->stream_index != impl_->videoStream) {
      av_packet_unref(pkt);
      continue;
    }
    // Packets come in decode order, which differs from presentation order
    // with B-frames: the first packet at or after the target's pts is not
    // necessarily the target. Identify it by where it sits in the file (the
    // scan recorded the same offset). A timeline built from the cues alone
    // (keyframes only, offsets point at clusters) has no packet offsets and
    // keeps matching by pts.
    const bool byOffset = packetOffsets_ && s.fileOffset >= 0;
    const bool isTarget =
        byOffset
            ? pkt->pos == s.fileOffset
            : TbToUs(st->time_base, pkt->pts != AV_NOPTS_VALUE ? pkt->pts
                                                                : pkt->dts) >=
                  s.ptsUs;
    if (!isTarget) {
      if (byOffset && pkt->pos > s.fileOffset) {
        av_packet_free(&pkt);
        return Status::Fail(kErrFileCorrupt, "packet offset passed");
      }
      av_packet_unref(pkt);
      continue;
    }
    EncodedPacket ep;
    ep.ptsUs = s.ptsUs;
    ep.dtsUs = s.dtsUs;
    ep.flags = s.flags;
    ep.payload.assign(pkt->data, pkt->data + pkt->size);
    *out = std::move(ep);
    av_packet_free(&pkt);
    return Status::Ok();
  }
#endif
}

#ifdef HAVE_FFMPEG
namespace {

AudioCodec MapAudioCodec(AVCodecID id) {
  switch (id) {
    case AV_CODEC_ID_AAC:
      return AudioCodec::Aac;
    case AV_CODEC_ID_MP3:
      return AudioCodec::Mp3;
    case AV_CODEC_ID_OPUS:
      return AudioCodec::Opus;
    case AV_CODEC_ID_VORBIS:
      return AudioCodec::Vorbis;
    case AV_CODEC_ID_FLAC:
      return AudioCodec::Flac;
    case AV_CODEC_ID_PCM_S16LE:
      return AudioCodec::PcmS16le;
    case AV_CODEC_ID_PCM_F32LE:
      return AudioCodec::PcmF32le;
    default:
      return AudioCodec::Unsupported;
  }
}

}  // namespace
#endif

Status FfmpegDemuxer::BuildAudioIndex() {
#ifndef HAVE_FFMPEG
  return Status::Fail(kErrFfmpegDisabled, "FFmpeg disabled");
#else
  if (impl_->audioStream < 0 || impl_->fmt == nullptr) {
    return Status::Fail(kErrNoAudioTrack, "no audio stream");
  }
  AVStream* st = impl_->fmt->streams[impl_->audioStream];
  AVCodecParameters* par = st->codecpar;
  AudioTrackInfo info;
  info.codec = MapAudioCodec(par->codec_id);
  info.codecName = avcodec_get_name(par->codec_id);
  info.sampleRate = par->sample_rate;
  info.channels = par->ch_layout.nb_channels;
  info.channelLayoutMask = par->ch_layout.order == AV_CHANNEL_ORDER_NATIVE
                               ? par->ch_layout.u.mask
                               : 0;
  info.frameSize = par->frame_size;
  info.initialPaddingSamples = par->initial_padding;
  info.timeBase = {st->time_base.num, st->time_base.den};
  if (par->extradata && par->extradata_size > 0) {
    info.extradata.assign(par->extradata, par->extradata + par->extradata_size);
  }
  // Host Homebrew FFmpeg may ship AC-3/DTS/ALAC; our prebuilts do not. The
  // AudioCodec mapping is the product decoder set (aac/mp3/opus/vorbis/flac/pcm).
  info.decodable = info.codec != AudioCodec::Unsupported &&
                   avcodec_find_decoder(par->codec_id) != nullptr;
  audio_ = info;

  // MOV/MP4 sample tables list every audio chunk. Matroska/WebM stream indexes
  // from libavformat are cue-sparse (often a handful of seek points). Seeding
  // audioTimeline_ with those cues made ReadAudioPacket stop after cue count
  // (e.g. 2) instead of the real packet count (~100). Leave empty for non-MOV
  // so EnsurePacketIndex can scan every packet.
  if (!impl_->isMov) {
    VIDEO_LOGI(
        "video.audio open codec=%s decodable=%d rate=%d ch=%d packets=0 "
        "(defer matroska scan)",
        info.codecName.c_str(), info.decodable ? 1 : 0, info.sampleRate,
        info.channels);
    return Status::Ok();
  }

  std::vector<AudioPacketEntry> entries;
  const int n = avformat_index_get_entries_count(st);
  int64_t firstTs = INT64_MIN;
  if (n > 0) {
    entries.reserve(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) {
      const AVIndexEntry* e = avformat_index_get_entry(st, i);
      if (!e) continue;
      if (firstTs == INT64_MIN || e->timestamp < firstTs) {
        firstTs = e->timestamp;
      }
      AudioPacketEntry a;
      a.ptsUs = TbToUs(st->time_base, e->timestamp);
      a.fileOffset = e->pos;
      a.size = static_cast<uint32_t>(e->size > 0 ? e->size : 0);
      entries.push_back(a);
    }
    std::sort(entries.begin(), entries.end(),
              [](const AudioPacketEntry& a, const AudioPacketEntry& b) {
                return a.ptsUs < b.ptsUs;
              });
    if (!entries.empty()) {
      audio_->startUs = entries.front().ptsUs;
    }
    // FFmpeg 8 reports the priming of an MP4 edit list (AAC, MP3) only by
    // moving the first packets before the stream's start, not as
    // initial_padding: take it from there, for every path that decodes.
    ResolveAudioPrimingInto(impl_->fmt, st, firstTs, st->time_base, &*audio_);
    for (size_t i = 0; i + 1 < entries.size(); ++i) {
      entries[i].durationUs = static_cast<int32_t>(
          entries[i + 1].ptsUs - entries[i].ptsUs);
    }
    // The track ends at its declared duration (the edit list's, else the
    // sample table's), which may end inside the last packet.
    const int64_t declaredEndUs = st->duration != AV_NOPTS_VALUE && st->duration > 0
                                      ? TbToUs(st->time_base, st->duration)
                                      : INT64_MIN;
    if (!entries.empty()) {
      entries.back().durationUs = LastAudioPacketDurationUs(
          entries, info.frameSize, info.sampleRate, declaredEndUs);
    }
  }
  audioTimeline_.AssignImmutable(std::move(entries));
  VIDEO_LOGI("video.audio open codec=%s decodable=%d rate=%d ch=%d packets=%lld",
             info.codecName.c_str(), info.decodable ? 1 : 0, info.sampleRate,
             info.channels,
             static_cast<long long>(audioTimeline_.size()));
  return Status::Ok();
#endif
}

Status FfmpegDemuxer::EnsureAudioContext() {
#ifndef HAVE_FFMPEG
  return Status::Fail(kErrFfmpegDisabled, "FFmpeg disabled");
#else
  if (impl_->isMov || impl_->audioFmt != nullptr) {
    return Status::Ok();
  }
  if (path_.empty()) {
    return Status::Fail(kErrFileCorrupt, "audio context path");
  }
  AVFormatContext* fmt = nullptr;
  AVDictionary* opts = nullptr;
  av_dict_set(&opts, "probesize", "32768", 0);
  av_dict_set(&opts, "analyzeduration", "0", 0);
  int err = avformat_open_input(&fmt, path_.c_str(), nullptr, &opts);
  av_dict_free(&opts);
  if (err < 0 || fmt == nullptr) {
    return Status::Fail(kErrFileCorrupt, "audio avformat_open_input");
  }
  for (unsigned i = 0; i < fmt->nb_streams; ++i) {
    if (static_cast<int>(i) != impl_->audioStream) {
      fmt->streams[i]->discard = AVDISCARD_ALL;
    }
  }
  impl_->audioFmt = fmt;
  return Status::Ok();
#endif
}

Status FfmpegDemuxer::ReadAudioPacket(int64_t index, EncodedPacket* out) {
#ifndef HAVE_FFMPEG
  (void)index;
  (void)out;
  return Status::Fail(kErrFfmpegDisabled, "FFmpeg disabled");
#else
  if (!audio_) {
    return Status::Fail(kErrNoAudioTrack, "no audio");
  }
  if (usesPread_) {
    return ReadAudioMov(index, out);
  }
  return ReadAudioMatroska(index, out);
#endif
}

Status FfmpegDemuxer::ReadAudioMov(int64_t index, EncodedPacket* out) {
#ifndef HAVE_FFMPEG
  (void)index;
  (void)out;
  return Status::Fail(kErrFfmpegDisabled, "FFmpeg disabled");
#else
  AudioPacketEntry e;
  auto st = audioTimeline_.Get(index, &e);
  if (!st.ok) return st;
  if (e.fileOffset < 0 || e.size == 0) {
    return Status::Fail(kErrFileCorrupt, "audio sample offset");
  }
  EncodedPacket pkt;
  pkt.ptsUs = e.ptsUs;
  pkt.dtsUs = e.ptsUs;
  pkt.durationUs = e.durationUs;
  pkt.payload.resize(e.size);
  const int64_t n =
      DefaultFileIo().Pread(impl_->fd, pkt.payload.data(), e.size, e.fileOffset);
  if (n != static_cast<int64_t>(e.size)) {
    return Status::Fail(kErrFileCorrupt, "audio pread");
  }
  *out = std::move(pkt);
  return Status::Ok();
#endif
}

Status FfmpegDemuxer::ReadAudioMatroska(int64_t index, EncodedPacket* out) {
#ifndef HAVE_FFMPEG
  (void)index;
  (void)out;
  return Status::Fail(kErrFfmpegDisabled, "FFmpeg disabled");
#else
  auto est = EnsureAudioContext();
  if (!est.ok) return est;
  AudioPacketEntry target;
  auto gst = audioTimeline_.Get(index, &target);
  int64_t seekUs = 0;
  if (gst.ok) {
    seekUs = target.ptsUs;
  } else if (audioTimeline_.size() == 0) {
    seekUs = 0;
  } else {
    return gst;
  }
  AVFormatContext* fmt = impl_->audioFmt ? impl_->audioFmt : impl_->fmt;
  AVStream* st = fmt->streams[impl_->audioStream];
  const int64_t ts = av_rescale_q(seekUs, {1, 1000000}, st->time_base);
  int err = av_seek_frame(fmt, impl_->audioStream, ts, AVSEEK_FLAG_BACKWARD);
  if (err < 0) {
    return Status::Fail(kErrDecodeFailed, "audio av_seek_frame");
  }
  AVPacket* pkt = av_packet_alloc();
  int seen = 0;
  while (true) {
    err = av_read_frame(fmt, pkt);
    if (err < 0) {
      av_packet_free(&pkt);
      return Status::Fail(kErrFileCorrupt, "audio av_read_frame");
    }
    if (pkt->stream_index != impl_->audioStream) {
      av_packet_unref(pkt);
      continue;
    }
    EncodedPacket ep;
    ep.ptsUs = TbToUs(st->time_base, pkt->pts);
    ep.dtsUs = TbToUs(st->time_base, pkt->dts);
    ep.durationUs = gst.ok ? target.durationUs
                           : (pkt->duration > 0 ? TbToUs(st->time_base, pkt->duration) : 0);
    ep.payload.assign(pkt->data, pkt->data + pkt->size);
    if (!gst.ok) {
      AudioPacketEntry a;
      a.ptsUs = ep.ptsUs;
      a.size = static_cast<uint32_t>(ep.payload.size());
      audioTimeline_.Append(a);
      if (seen == index) {
        *out = std::move(ep);
        av_packet_free(&pkt);
        return Status::Ok();
      }
      ++seen;
      av_packet_unref(pkt);
      continue;
    }
    if (ep.ptsUs < target.ptsUs) {
      av_packet_unref(pkt);
      continue;
    }
    *out = std::move(ep);
    av_packet_free(&pkt);
    return Status::Ok();
  }
#endif
}

}  // namespace video
}  // namespace sherpa_onnx
