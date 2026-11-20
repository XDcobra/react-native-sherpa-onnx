#include "encode/ExportText.h"

#include <algorithm>
#include <cstring>
#include <utility>

#ifdef HAVE_FFMPEG
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/dict.h>
#include <libavutil/mem.h>
}
#endif

namespace sherpa_onnx {
namespace video {

namespace {

/** Default style the encoders parse (same fields as libavcodec's default header). */
constexpr const char* kAssHeader =
    "[Script Info]\r\n"
    "ScriptType: v4.00+\r\n"
    "PlayResX: 384\r\n"
    "PlayResY: 288\r\n"
    "ScaledBorderAndShadow: yes\r\n"
    "\r\n"
    "[V4+ Styles]\r\n"
    "Format: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, "
    "OutlineColour, BackColour, Bold, Italic, Underline, StrikeOut, ScaleX, "
    "ScaleY, Spacing, Angle, BorderStyle, Outline, Shadow, Alignment, MarginL, "
    "MarginR, MarginV, Encoding\r\n"
    "Style: Default,Arial,16,&Hffffff,&Hffffff,&H0,&H0,0,0,0,0,100,100,0,0,1,1,"
    "0,2,10,10,10,1\r\n"
    "\r\n"
    "[Events]\r\n"
    "Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, "
    "Text\r\n";

/** Plain text → ASS dialog text: line breaks as \N, CR dropped. */
std::string ToAssText(const std::string& text) {
  std::string out;
  out.reserve(text.size() + 8);
  for (char c : text) {
    if (c == '\r') continue;
    if (c == '\n') {
      out += "\\N";
    } else {
      out += c;
    }
  }
  return out;
}

}  // namespace

const char* ExportTextCodecName(ExportTextCodec codec) {
  switch (codec) {
    case ExportTextCodec::Subrip:
      return "subrip";
    case ExportTextCodec::Ass:
      return "ass";
    case ExportTextCodec::WebVtt:
      return "webvtt";
    case ExportTextCodec::MovText:
    default:
      return "mov_text";
  }
}

bool ExportTextCodecFromName(const std::string& name, ExportTextCodec* out) {
  if (name == "mov_text") *out = ExportTextCodec::MovText;
  else if (name == "subrip") *out = ExportTextCodec::Subrip;
  else if (name == "ass") *out = ExportTextCodec::Ass;
  else if (name == "webvtt") *out = ExportTextCodec::WebVtt;
  else return false;
  return true;
}

ExportTextCodec DefaultTextCodecFor(const std::string& format) {
  if (format == "mkv") return ExportTextCodec::Subrip;
  if (format == "webm") return ExportTextCodec::WebVtt;
  return ExportTextCodec::MovText;
}

bool ContainerSupportsTextCodec(const std::string& format, ExportTextCodec codec) {
  if (format == "mp4" || format == "mov") return codec == ExportTextCodec::MovText;
  if (format == "webm") return codec == ExportTextCodec::WebVtt;
  if (format == "mkv") return codec != ExportTextCodec::MovText;
  return false;
}

std::string ContainerLanguageCode(const std::string& format, const std::string& iso639) {
  if (format != "mov") {
    return iso639;
  }
  // ISO 639-2 terminology (T) → bibliographic (B) where they differ.
  static const char* const kTtoB[][2] = {
      {"sqi", "alb"}, {"hye", "arm"}, {"eus", "baq"}, {"mya", "bur"}, {"zho", "chi"},
      {"ces", "cze"}, {"nld", "dut"}, {"fra", "fre"}, {"kat", "geo"}, {"deu", "ger"},
      {"ell", "gre"}, {"isl", "ice"}, {"mkd", "mac"}, {"mri", "mao"}, {"msa", "may"},
      {"fas", "per"}, {"ron", "rum"}, {"slk", "slo"}, {"bod", "tib"}, {"cym", "wel"},
  };
  for (const auto& p : kTtoB) {
    if (iso639 == p[0]) return p[1];
  }
  return iso639;
}

ExportTextTrackWriter::ExportTextTrackWriter() = default;

ExportTextTrackWriter::ExportTextTrackWriter(ExportTextTrackWriter&& o) noexcept
    : fmt_(o.fmt_),
      stream_(o.stream_),
      enc_(o.enc_),
      cues_(std::move(o.cues_)),
      next_(o.next_),
      written_(o.written_),
      buf_(std::move(o.buf_)) {
  o.enc_ = nullptr;
  o.fmt_ = nullptr;
  o.stream_ = nullptr;
}

ExportTextTrackWriter::~ExportTextTrackWriter() {
#ifdef HAVE_FFMPEG
  if (enc_) avcodec_free_context(&enc_);
#endif
}

#ifndef HAVE_FFMPEG

Status ExportTextTrackWriter::Open(AVFormatContext*, const ExportTextTrackSpec&, int64_t) {
  return Status::Fail(kErrFfmpegDisabled, "export text track");
}
Status ExportTextTrackWriter::WriteUntil(int64_t) { return Status::Ok(); }
Status ExportTextTrackWriter::Finish() { return Status::Ok(); }
Status ExportTextTrackWriter::WriteCue(const ExportTextCue&, int) { return Status::Ok(); }

#else

namespace {

AVCodecID CodecId(ExportTextCodec c) {
  switch (c) {
    case ExportTextCodec::Subrip:
      return AV_CODEC_ID_SUBRIP;
    case ExportTextCodec::Ass:
      return AV_CODEC_ID_ASS;
    case ExportTextCodec::WebVtt:
      return AV_CODEC_ID_WEBVTT;
    case ExportTextCodec::MovText:
    default:
      return AV_CODEC_ID_MOV_TEXT;
  }
}

}  // namespace

Status ExportTextTrackWriter::Open(AVFormatContext* fmt, const ExportTextTrackSpec& spec,
                                   int64_t durationUs) {
  const std::string format =
      fmt->oformat && fmt->oformat->name && std::strcmp(fmt->oformat->name, "mov") == 0
          ? "mov"
          : "";
  const AVCodec* codec = avcodec_find_encoder(CodecId(spec.codec));
  if (codec == nullptr) {
    return Status::Fail(kErrEncoderUnavailable,
                        std::string("no ") + ExportTextCodecName(spec.codec) +
                            " subtitle encoder in this FFmpeg build");
  }
  enc_ = avcodec_alloc_context3(codec);
  if (enc_ == nullptr) {
    return Status::Fail(kErrEncodeFailed, "subtitle enc alloc");
  }
  enc_->time_base = AVRational{1, 1000};
  const size_t headerLen = std::strlen(kAssHeader);
  enc_->subtitle_header = static_cast<uint8_t*>(av_mallocz(headerLen + 1));
  if (enc_->subtitle_header == nullptr) {
    return Status::Fail(kErrEncodeFailed, "subtitle header");
  }
  std::memcpy(enc_->subtitle_header, kAssHeader, headerLen);
  enc_->subtitle_header_size = static_cast<int>(headerLen);
  if (avcodec_open2(enc_, codec, nullptr) < 0) {
    return Status::Fail(kErrEncodeFailed, "subtitle enc open");
  }
  stream_ = avformat_new_stream(fmt, nullptr);
  if (stream_ == nullptr || avcodec_parameters_from_context(stream_->codecpar, enc_) < 0) {
    return Status::Fail(kErrEncodeFailed, "subtitle stream");
  }
  stream_->time_base = AVRational{1, 1000};
  if (!spec.language.empty()) {
    av_dict_set(&stream_->metadata, "language",
                ContainerLanguageCode(format, spec.language).c_str(), 0);
  }
  if (!spec.title.empty()) {
    av_dict_set(&stream_->metadata, "title", spec.title.c_str(), 0);
  }
  if (spec.isDefault) {
    stream_->disposition |= AV_DISPOSITION_DEFAULT;
  }

  cues_.clear();
  for (const auto& c : spec.cues) {
    if (c.toUs <= c.fromUs || c.fromUs >= durationUs || c.fromUs < 0) {
      continue;
    }
    ExportTextCue cue = c;
    cue.toUs = std::min(cue.toUs, durationUs);
    cues_.push_back(std::move(cue));
  }
  std::stable_sort(cues_.begin(), cues_.end(),
                   [](const ExportTextCue& a, const ExportTextCue& b) {
                     return a.fromUs < b.fromUs;
                   });
  if (spec.codec == ExportTextCodec::MovText) {
    // tx3g samples follow each other; an overlapping cue ends where the next starts.
    for (size_t i = 0; i + 1 < cues_.size(); ++i) {
      cues_[i].toUs = std::min(cues_[i].toUs, cues_[i + 1].fromUs);
    }
    cues_.erase(std::remove_if(cues_.begin(), cues_.end(),
                               [](const ExportTextCue& c) { return c.toUs <= c.fromUs; }),
                cues_.end());
  }
  fmt_ = fmt;
  next_ = 0;
  written_ = 0;
  buf_.resize(64 * 1024);
  return Status::Ok();
}

Status ExportTextTrackWriter::WriteCue(const ExportTextCue& cue, int readOrder) {
  const std::string dialog = std::to_string(readOrder) + ",0,Default,,0,0,0,," +
                             ToAssText(cue.text);
  AVSubtitleRect rect{};
  rect.type = SUBTITLE_ASS;
  rect.ass = const_cast<char*>(dialog.c_str());
  AVSubtitleRect* rects[1] = {&rect};
  AVSubtitle sub{};
  sub.format = 1;
  sub.start_display_time = 0;
  sub.end_display_time = static_cast<uint32_t>((cue.toUs - cue.fromUs) / 1000);
  sub.num_rects = 1;
  sub.rects = rects;
  sub.pts = cue.fromUs;  // AV_TIME_BASE (µs)
  if (buf_.size() < dialog.size() * 4 + 1024) {
    buf_.resize(dialog.size() * 4 + 1024);
  }
  const int n = avcodec_encode_subtitle(enc_, buf_.data(), static_cast<int>(buf_.size()), &sub);
  if (n < 0) {
    return Status::Fail(kErrEncodeFailed, "subtitle encode");
  }
  AVPacket* pkt = av_packet_alloc();
  if (pkt == nullptr || av_new_packet(pkt, n) < 0) {
    if (pkt) av_packet_free(&pkt);
    return Status::Fail(kErrEncodeFailed, "subtitle packet");
  }
  std::memcpy(pkt->data, buf_.data(), static_cast<size_t>(n));
  pkt->stream_index = stream_->index;
  pkt->pts = av_rescale_q(cue.fromUs, AVRational{1, 1000000}, stream_->time_base);
  pkt->dts = pkt->pts;
  pkt->duration = av_rescale_q(cue.toUs - cue.fromUs, AVRational{1, 1000000},
                               stream_->time_base);
  const int wr = av_interleaved_write_frame(fmt_, pkt);
  av_packet_free(&pkt);
  if (wr < 0) {
    return Status::Fail(kErrEncodeFailed, "write subtitle packet");
  }
  ++written_;
  return Status::Ok();
}

Status ExportTextTrackWriter::WriteUntil(int64_t untilUs) {
  while (enc_ != nullptr && next_ < cues_.size() && cues_[next_].fromUs <= untilUs) {
    auto st = WriteCue(cues_[next_], static_cast<int>(next_));
    if (!st.ok) return st;
    ++next_;
  }
  return Status::Ok();
}

Status ExportTextTrackWriter::Finish() {
  return WriteUntil(INT64_MAX);
}

#endif  // HAVE_FFMPEG

}  // namespace video
}  // namespace sherpa_onnx
