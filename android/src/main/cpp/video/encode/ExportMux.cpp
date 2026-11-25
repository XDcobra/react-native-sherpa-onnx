#include "encode/ExportMux.h"

#ifdef HAVE_FFMPEG

#include <algorithm>
#include <cstring>
#include <unistd.h>

#include "VideoLog.h"
#include "demux/BitstreamUtil.h"

extern "C" {
#include <libavutil/dovi_meta.h>
#include <libavutil/error.h>
#include <libavutil/mastering_display_metadata.h>
}

namespace sherpa_onnx {
namespace video {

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

bool AvFmt::Finish() {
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

AvFmt::~AvFmt() {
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
  // Output time already: the frames are rendered at their output times (`OutputFrame::outPtsUs`).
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

Status ExportMuxer::Open(const ExportMuxSpec& spec) {
  spec_ = spec;
  muxer_ = MuxerName(spec.format, spec.codec);
  VIDEO_LOGI("video.export muxer=%s format=%s codec=%s", muxer_ ? muxer_ : "null",
             spec.format.c_str(), VideoCodecName(spec.codec));
  if (muxer_ == nullptr) {
    if (spec.format == "mov") {
      return Status::Fail(kErrEncodeFailed, "mov muxer unavailable in this FFmpeg build");
    }
    return Status::Fail(kErrInvalidArgument, "muxer");
  }
  if (avformat_alloc_output_context2(&av_.fmt, nullptr, muxer_, spec.outPath.c_str()) < 0 ||
      av_.fmt == nullptr) {
    return Status::Fail(kErrEncodeFailed, "alloc muxer");
  }
  vs_ = avformat_new_stream(av_.fmt, nullptr);
  if (!vs_) {
    return Status::Fail(kErrEncodeFailed, "video stream");
  }
  // The only video track: Matroska writes FlagDefault from this as-is, so
  // without it mkv / webm files have no default video track.
  vs_->disposition = AV_DISPOSITION_DEFAULT;
  vs_->time_base = AVRational{1, 1000000};
  vs_->codecpar->codec_type = AVMEDIA_TYPE_VIDEO;
  vs_->codecpar->codec_id = AvCodecIdFor(spec.codec);
  vs_->codecpar->width = spec.width;
  vs_->codecpar->height = spec.height;
  vs_->codecpar->format = spec.bitDepth > 8 ? AV_PIX_FMT_YUV420P10LE : AV_PIX_FMT_YUV420P;
  vs_->codecpar->bits_per_raw_sample = spec.bitDepth > 8 ? spec.bitDepth : 8;
  vs_->codecpar->bit_rate = spec.bitrate > 0 ? spec.bitrate : 2'000'000;
  // E25: static HDR metadata and Dolby Vision as stream side data; the mp4 /
  // mov muxer writes `mdcv` / `clli` / `dvvC` from it, Matroska its
  // MasteringMetadata / BlockAdditionMapping.
  if (spec.hdr.hasMastering) {
    AVPacketSideData* sd = av_packet_side_data_new(
        &vs_->codecpar->coded_side_data, &vs_->codecpar->nb_coded_side_data,
        AV_PKT_DATA_MASTERING_DISPLAY_METADATA, sizeof(AVMasteringDisplayMetadata), 0);
    if (sd != nullptr) {
      auto* md = reinterpret_cast<AVMasteringDisplayMetadata*>(sd->data);
      std::memset(md, 0, sizeof(*md));
      for (int c = 0; c < 3; ++c) {
        md->display_primaries[c][0] = av_make_q(static_cast<int>(spec.hdr.primaries[c * 2] * 50000 + 0.5), 50000);
        md->display_primaries[c][1] = av_make_q(static_cast<int>(spec.hdr.primaries[c * 2 + 1] * 50000 + 0.5), 50000);
      }
      md->white_point[0] = av_make_q(static_cast<int>(spec.hdr.primaries[6] * 50000 + 0.5), 50000);
      md->white_point[1] = av_make_q(static_cast<int>(spec.hdr.primaries[7] * 50000 + 0.5), 50000);
      md->max_luminance = av_make_q(static_cast<int>(spec.hdr.maxLuminance * 10000 + 0.5), 10000);
      md->min_luminance = av_make_q(static_cast<int>(spec.hdr.minLuminance * 10000 + 0.5), 10000);
      md->has_primaries = 1;
      md->has_luminance = 1;
    }
  }
  if (spec.hdr.hasContentLight) {
    AVPacketSideData* sd = av_packet_side_data_new(
        &vs_->codecpar->coded_side_data, &vs_->codecpar->nb_coded_side_data,
        AV_PKT_DATA_CONTENT_LIGHT_LEVEL, sizeof(AVContentLightMetadata), 0);
    if (sd != nullptr) {
      auto* cl = reinterpret_cast<AVContentLightMetadata*>(sd->data);
      cl->MaxCLL = static_cast<unsigned>(spec.hdr.maxCll);
      cl->MaxFALL = static_cast<unsigned>(spec.hdr.maxFall);
    }
  }
  if (spec.dolbyVision.profile >= 0) {
    AVPacketSideData* sd = av_packet_side_data_new(
        &vs_->codecpar->coded_side_data, &vs_->codecpar->nb_coded_side_data,
        AV_PKT_DATA_DOVI_CONF, sizeof(AVDOVIDecoderConfigurationRecord), 0);
    if (sd != nullptr) {
      auto* dv = reinterpret_cast<AVDOVIDecoderConfigurationRecord*>(sd->data);
      std::memset(dv, 0, sizeof(*dv));
      dv->dv_version_major = 1;
      dv->dv_version_minor = 0;
      dv->dv_profile = static_cast<uint8_t>(spec.dolbyVision.profile);
      dv->dv_level = static_cast<uint8_t>(spec.dolbyVision.level);
      dv->rpu_present_flag = spec.dolbyVision.rpu ? 1 : 0;
      dv->el_present_flag = spec.dolbyVision.enhancementLayer ? 1 : 0;
      dv->bl_present_flag = spec.dolbyVision.baseLayer ? 1 : 0;
      dv->dv_bl_signal_compatibility_id = static_cast<uint8_t>(spec.dolbyVision.compatibility);
    }
  }
  // Container level (mp4 / mov colr, Matroska / WebM Colour): the same
  // description the encoder was given.
  vs_->codecpar->color_primaries = static_cast<AVColorPrimaries>(spec.color.primaries);
  vs_->codecpar->color_trc = static_cast<AVColorTransferCharacteristic>(spec.color.transfer);
  vs_->codecpar->color_space = static_cast<AVColorSpace>(spec.color.matrix);
  vs_->codecpar->color_range = static_cast<AVColorRange>(spec.color.range);
  std::vector<uint8_t> extradata = spec.codecConfig;
  framing_.encoderAnnexB = BitstreamUtil::LooksAnnexB(extradata.data(), extradata.size());
  framing_.nalLenSize = BitstreamUtil::NalLengthSize(spec.codec, extradata);
  if (spec.codec == VideoCodec::H264) {
    extradata = MakeAvcc(extradata);
  }
  framing_.streamAnnexB = BitstreamUtil::LooksAnnexB(extradata.data(), extradata.size());
  if (spec.codec == VideoCodec::Hevc && (spec.format == "mp4" || spec.format == "mov")) {
    // `hvc1` (parameter sets only in hvcC) is what Apple players, and many
    // upload pipelines, accept; FFmpeg's default for HEVC in these containers
    // is `hev1`. Samples of an `hvc1` track must not repeat the parameter sets.
    vs_->codecpar->codec_tag = MKTAG('h', 'v', 'c', '1');
    framing_.stripHevcParameterSets = true;
  }
  if (!extradata.empty()) {
    vs_->codecpar->extradata = static_cast<uint8_t*>(
        av_mallocz(extradata.size() + AV_INPUT_BUFFER_PADDING_SIZE));
    if (!vs_->codecpar->extradata) {
      return Status::Fail(kErrEncodeFailed, "extradata");
    }
    std::memcpy(vs_->codecpar->extradata, extradata.data(), extradata.size());
    vs_->codecpar->extradata_size = static_cast<int>(extradata.size());
  }

  if (spec.pcm) {
    auto st = audio_.Open(av_.fmt, FormatWantsAac(spec.format), spec.pcm, spec.totalUs);
    if (!st.ok) {
      // Only a build without the encoder exports the clip's track as video
      // only; any other failure (the encoder, its stream, the resampler) fails
      // the export, as the encoder's own failures did before.
      if (spec.pcmRequired || st.errorCode != kErrEncoderUnavailable) {
        return st;
      }
      // Clip track without a matching encoder in this build: video only, as before.
      VIDEO_LOGI("video.export no audio encoder (%s), video-only", st.errorMessage.c_str());
    } else {
      VIDEO_LOGI("video.export audio enc %s rate=%d src=%d", audio_.codecName(),
                 audio_.encoderSampleRate(), spec.pcm->sampleRate());
    }
  }

  if (spec.texts) {
    texts_.reserve(spec.texts->size());
    for (const auto& t : *spec.texts) {
      ExportTextTrackWriter w;
      auto st = w.Open(av_.fmt, t, spec.totalUs);
      if (!st.ok) {
        return st;
      }
      texts_.push_back(std::move(w));
    }
  }

  if (avio_open(&av_.fmt->pb, spec.outPath.c_str(), AVIO_FLAG_WRITE) < 0) {
    return Status::Fail(kErrSpoolIo, "avio_open");
  }
  av_.openedPath = spec.outPath;
  // The mp4 / mov muxer writes the `colr` atom only when primaries, transfer
  // and matrix are all specified. A source that tagged only some of them
  // (a matrix alone, say) keeps those in the container only if asked to.
  AVDictionary* muxOpts = nullptr;
  if ((spec.format == "mp4" || spec.format == "mov") && spec.color.any()) {
    av_dict_set(&muxOpts, "movflags", "+write_colr", 0);
  }
  if (spec.dolbyVision.profile >= 0) {
    // FFmpeg's mp4 / mov muxer writes dvcC / dvvC only at "unofficial"
    // compliance (the box is Dolby's, not ISO's); players read it either way.
    av_.fmt->strict_std_compliance = FF_COMPLIANCE_UNOFFICIAL;
  }
  const int headerRc = avformat_write_header(av_.fmt, &muxOpts);
  av_dict_free(&muxOpts);
  if (headerRc < 0) {
    return Status::Fail(kErrEncodeFailed, "write header");
  }
  av_.header = true;
  return Status::Ok();
}

Status ExportMuxer::WriteVideo(EncodedPacket pkt, std::atomic<bool>* cancel) {
  const int64_t dts = pkt.dtsUs != 0 ? pkt.dtsUs : pkt.ptsUs;
  if (audio_.open()) {
    auto st = audio_.WriteUntil(dts, cancel);
    if (!st.ok) {
      return st;
    }
  }
  for (auto& t : texts_) {
    auto st = t.WriteUntil(dts);
    if (!st.ok) {
      return st;
    }
  }
  encodedUs_ = std::max(encodedUs_, pkt.ptsUs);
  const int64_t durationUs = VideoPacketDurationUs(pkt.ptsUs, spec_.frameDurUs, spec_.totalUs);
  return WriteVideoPacket(av_.fmt, vs_, std::move(pkt), durationUs, spec_.codec, framing_);
}

Status ExportMuxer::Finish(std::atomic<bool>* cancel) {
  // A cancel during the encoder's flush or here wins over the trailer, with or
  // without sound (the audio writer checks it too): no file is left.
  const auto cancelled = [cancel] { return cancel != nullptr && cancel->load(); };
  if (cancelled()) return Status::Fail(kErrCancelled, "export");
  if (audio_.open()) {
    auto st = audio_.Finish(cancel);
    if (!st.ok) {
      return st;
    }
  }
  for (auto& t : texts_) {
    auto st = t.Finish();
    if (!st.ok) {
      return st;
    }
  }
  if (cancelled()) return Status::Fail(kErrCancelled, "export");
  if (!av_.Finish()) {
    return Status::Fail(kErrEncodeFailed, "write trailer");
  }
  av_.finishedOk = true;
  return Status::Ok();
}

}  // namespace video
}  // namespace sherpa_onnx

#endif  // HAVE_FFMPEG
