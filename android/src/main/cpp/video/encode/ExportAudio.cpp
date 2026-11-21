#include "encode/ExportAudio.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>

#ifdef HAVE_FFMPEG
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/audio_fifo.h>
#include <libavutil/channel_layout.h>
#include <libswresample/swresample.h>
}
#endif

namespace sherpa_onnx {
namespace video {

namespace {

bool Cancelled(std::atomic<bool>* flag) {
  return flag != nullptr && flag->load();
}

int64_t FramesAt(int64_t us, int rate) {
  return static_cast<int64_t>(
      std::llround(static_cast<double>(us) * rate / 1000000.0));
}

constexpr int64_t kFeedChunk = 4096;

}  // namespace

// ---------------------------------------------------------------------------
// ConcatPcmSource

ConcatPcmSource::ConcatPcmSource(int sampleRate) : rate_(sampleRate) {}

ConcatPcmSource::~ConcatPcmSource() { RemoveFiles(); }

Status ConcatPcmSource::Append(Part part) {
  if (part.length < 0 || part.lead < 0 || part.available < 0) {
    return Status::Fail(kErrInvalidArgument, "pcm part");
  }
  Open o;
  o.outStart = total_;
  if (!part.path.empty()) {
    o.fd = ::open(part.path.c_str(), O_RDONLY);
    if (o.fd < 0) {
      return Status::Fail(kErrSpoolIo, "open pcm part");
    }
  }
  total_ += part.length;
  o.part = std::move(part);
  parts_.push_back(std::move(o));
  return Status::Ok();
}

void ConcatPcmSource::RemoveFiles() {
  for (auto& o : parts_) {
    if (o.fd >= 0) {
      ::close(o.fd);
      o.fd = -1;
    }
    if (!o.part.path.empty()) {
      ::unlink(o.part.path.c_str());
      o.part.path.clear();
    }
  }
}

int64_t ConcatPcmSource::Read(int64_t offset, float* dst, int64_t count) {
  if (offset < 0 || count <= 0 || offset >= total_) {
    return 0;
  }
  count = std::min(count, total_ - offset);
  int64_t done = 0;
  for (const auto& o : parts_) {
    if (done >= count) {
      break;
    }
    const int64_t pos = offset + done;
    const int64_t partEnd = o.outStart + o.part.length;
    if (pos >= partEnd || pos < o.outStart) {
      continue;
    }
    const int64_t n = std::min(count - done, partEnd - pos);
    float* out = dst + done;
    std::fill(out, out + n, 0.f);
    // Part-local range [local, local + n); file frames live in [lead, lead + available).
    const int64_t local = pos - o.outStart;
    const int64_t fileFrom = std::max(local, o.part.lead);
    const int64_t fileTo = std::min(local + n, o.part.lead + o.part.available);
    if (o.fd >= 0 && fileTo > fileFrom) {
      const size_t bytes = static_cast<size_t>(fileTo - fileFrom) * sizeof(float);
      const off_t at = static_cast<off_t>((fileFrom - o.part.lead) * sizeof(float));
      const ssize_t got = ::pread(o.fd, out + (fileFrom - local), bytes, at);
      (void)got;  // A short read leaves silence.
    }
    done += n;
  }
  return done;
}

// ---------------------------------------------------------------------------
// ExportAudioWriter

ExportAudioWriter::ExportAudioWriter() = default;

ExportAudioWriter::~ExportAudioWriter() {
#ifdef HAVE_FFMPEG
  if (pkt_) av_packet_free(&pkt_);
  if (frame_) av_frame_free(&frame_);
  if (fifo_) av_audio_fifo_free(fifo_);
  if (swr_) swr_free(&swr_);
  if (enc_) avcodec_free_context(&enc_);
#endif
}

const char* ExportAudioWriter::codecName() const {
#ifdef HAVE_FFMPEG
  return enc_ && enc_->codec ? enc_->codec->name : "";
#else
  return "";
#endif
}

int ExportAudioWriter::encoderSampleRate() const {
#ifdef HAVE_FFMPEG
  return enc_ ? enc_->sample_rate : 0;
#else
  return 0;
#endif
}

#ifndef HAVE_FFMPEG

Status ExportAudioWriter::Open(AVFormatContext*, bool, ExportPcmSource*, int64_t) {
  return Status::Fail(kErrFfmpegDisabled, "export audio");
}
Status ExportAudioWriter::WriteUntil(int64_t, std::atomic<bool>*) {
  return Status::Fail(kErrFfmpegDisabled, "export audio");
}
Status ExportAudioWriter::Finish(std::atomic<bool>*) {
  return Status::Fail(kErrFfmpegDisabled, "export audio");
}
Status ExportAudioWriter::Feed(int64_t, bool) { return Status::Ok(); }
Status ExportAudioWriter::Drain(bool) { return Status::Ok(); }
Status ExportAudioWriter::EncodeFrame(AVFrame*) { return Status::Ok(); }

#else

namespace {

// avcodec_get_supported_config() arrived in libavcodec 61.13 (FFmpeg 7.1); the
// AVCodec fields it replaces are gone in FFmpeg 9.
#define SHERPA_HAS_SUPPORTED_CONFIG \
  (LIBAVCODEC_VERSION_INT >= AV_VERSION_INT(61, 13, 100))

bool CodecSupportsRate(const AVCodecContext* ctx, const AVCodec* codec, int rate) {
  const void* configs = nullptr;
  int num = 0;
#if SHERPA_HAS_SUPPORTED_CONFIG
  if (avcodec_get_supported_config(ctx, codec, AV_CODEC_CONFIG_SAMPLE_RATE, 0,
                                   &configs, &num) < 0) {
    return false;
  }
#else
  (void)ctx;
  configs = codec->supported_samplerates;
  if (configs) {
    while (static_cast<const int*>(configs)[num] != 0) ++num;
  }
#endif
  if (configs == nullptr) {
    return true;  // Any rate.
  }
  const int* rates = static_cast<const int*>(configs);
  for (int i = 0; i < num; ++i) {
    if (rates[i] == rate) return true;
  }
  return false;
}

AVSampleFormat FirstSampleFormat(const AVCodecContext* ctx, const AVCodec* codec) {
  const void* configs = nullptr;
  int num = 0;
#if SHERPA_HAS_SUPPORTED_CONFIG
  avcodec_get_supported_config(ctx, codec, AV_CODEC_CONFIG_SAMPLE_FORMAT, 0,
                               &configs, &num);
#else
  (void)ctx;
  configs = codec->sample_fmts;
  num = configs ? 1 : 0;
#endif
  if (configs != nullptr && num > 0) {
    return static_cast<const AVSampleFormat*>(configs)[0];
  }
  return AV_SAMPLE_FMT_FLTP;
}

}  // namespace

Status ExportAudioWriter::Open(AVFormatContext* fmt, bool aac,
                               ExportPcmSource* source, int64_t durationUs) {
  if (fmt == nullptr || source == nullptr || source->sampleRate() <= 0 ||
      durationUs <= 0) {
    return Status::Fail(kErrInvalidArgument, "export audio source");
  }
  const AVCodec* codec =
      avcodec_find_encoder(aac ? AV_CODEC_ID_AAC : AV_CODEC_ID_OPUS);
  if (codec == nullptr) {
    return Status::Fail(kErrEncoderUnavailable,
                        aac ? "no AAC encoder in this FFmpeg build"
                            : "no Opus encoder in this FFmpeg build");
  }
  enc_ = avcodec_alloc_context3(codec);
  if (enc_ == nullptr) {
    return Status::Fail(kErrEncodeFailed, "audio enc alloc");
  }
  const int srcRate = source->sampleRate();
  int rate = 48000;
  if (aac && CodecSupportsRate(enc_, codec, srcRate)) {
    rate = srcRate;
  }
  enc_->sample_rate = rate;
  enc_->bit_rate = aac ? 128000 : 64000;
  av_channel_layout_default(&enc_->ch_layout, 1);
  enc_->sample_fmt = FirstSampleFormat(enc_, codec);
  enc_->time_base = AVRational{1, rate};
  if (fmt->oformat && (fmt->oformat->flags & AVFMT_GLOBALHEADER)) {
    enc_->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
  }
  if (avcodec_open2(enc_, codec, nullptr) < 0) {
    return Status::Fail(kErrEncodeFailed, "audio enc open");
  }
  stream_ = avformat_new_stream(fmt, nullptr);
  if (stream_ == nullptr) {
    return Status::Fail(kErrEncodeFailed, "audio stream");
  }
  // The only audio track: Matroska writes FlagDefault from this as-is.
  stream_->disposition = AV_DISPOSITION_DEFAULT;
  if (avcodec_parameters_from_context(stream_->codecpar, enc_) < 0) {
    return Status::Fail(kErrEncodeFailed, "audio params");
  }
  stream_->time_base = enc_->time_base;

  AVChannelLayout mono;
  av_channel_layout_default(&mono, 1);
  const int sr = swr_alloc_set_opts2(&swr_, &enc_->ch_layout, enc_->sample_fmt,
                                     rate, &mono, AV_SAMPLE_FMT_FLT, srcRate, 0,
                                     nullptr);
  av_channel_layout_uninit(&mono);
  if (sr < 0 || swr_ == nullptr || swr_init(swr_) < 0) {
    return Status::Fail(kErrEncodeFailed, "audio swr");
  }
  const int frameSize = enc_->frame_size > 0 ? enc_->frame_size : 1024;
  fifo_ = av_audio_fifo_alloc(enc_->sample_fmt, 1, frameSize * 4);
  frame_ = av_frame_alloc();
  pkt_ = av_packet_alloc();
  if (fifo_ == nullptr || frame_ == nullptr || pkt_ == nullptr) {
    return Status::Fail(kErrEncodeFailed, "audio alloc");
  }
  frame_->format = enc_->sample_fmt;
  frame_->sample_rate = rate;
  frame_->nb_samples = frameSize;
  av_channel_layout_copy(&frame_->ch_layout, &enc_->ch_layout);
  if (av_frame_get_buffer(frame_, 0) < 0) {
    return Status::Fail(kErrEncodeFailed, "audio frame buffer");
  }
  fmt_ = fmt;
  source_ = source;
  totalSrcFrames_ = FramesAt(durationUs, srcRate);
  totalEncFrames_ = FramesAt(durationUs, rate);
  in_.resize(static_cast<size_t>(kFeedChunk));
  return Status::Ok();
}

Status ExportAudioWriter::EncodeFrame(AVFrame* frame) {
  if (avcodec_send_frame(enc_, frame) < 0) {
    return Status::Fail(kErrEncodeFailed, "audio send");
  }
  for (;;) {
    const int r = avcodec_receive_packet(enc_, pkt_);
    if (r == AVERROR(EAGAIN) || r == AVERROR_EOF) {
      return Status::Ok();
    }
    if (r < 0) {
      return Status::Fail(kErrEncodeFailed, "audio receive");
    }
    pkt_->stream_index = stream_->index;
    av_packet_rescale_ts(pkt_, enc_->time_base, stream_->time_base);
    const int wr = av_interleaved_write_frame(fmt_, pkt_);
    av_packet_unref(pkt_);
    if (wr < 0) {
      return Status::Fail(kErrEncodeFailed, "write audio packet");
    }
  }
}

Status ExportAudioWriter::Feed(int64_t srcUntil, bool flush) {
  srcUntil = std::min(srcUntil, totalSrcFrames_);
  while (srcPos_ < srcUntil) {
    const int64_t n = std::min<int64_t>(kFeedChunk, srcUntil - srcPos_);
    float* in = in_.data();
    const int64_t got = source_->Read(srcPos_, in, n);
    if (got < n) {
      std::fill(in + std::max<int64_t>(got, 0), in + n, 0.f);
    }
    const int maxOut = std::max(swr_get_out_samples(swr_, static_cast<int>(n)), 1);
    const int bps = av_get_bytes_per_sample(enc_->sample_fmt);
    conv_.resize(static_cast<size_t>(maxOut) * static_cast<size_t>(bps));
    uint8_t* out = conv_.data();
    const uint8_t* inPtr = reinterpret_cast<const uint8_t*>(in);
    const int conv = swr_convert(swr_, &out, maxOut, &inPtr, static_cast<int>(n));
    if (conv < 0) {
      return Status::Fail(kErrEncodeFailed, "audio swr_convert");
    }
    if (conv > 0) {
      void* planes[1] = {conv_.data()};
      if (av_audio_fifo_write(fifo_, planes, conv) < conv) {
        return Status::Fail(kErrEncodeFailed, "audio fifo");
      }
    }
    srcPos_ += n;
  }
  if (flush && srcPos_ >= totalSrcFrames_ && !flushed_) {
    flushed_ = true;
    const int bps = av_get_bytes_per_sample(enc_->sample_fmt);
    conv_.resize(static_cast<size_t>(kFeedChunk) * static_cast<size_t>(bps));
    for (;;) {
      uint8_t* out = conv_.data();
      const int conv = swr_convert(swr_, &out, static_cast<int>(kFeedChunk), nullptr, 0);
      if (conv <= 0) {
        break;
      }
      void* planes[1] = {conv_.data()};
      if (av_audio_fifo_write(fifo_, planes, conv) < conv) {
        return Status::Fail(kErrEncodeFailed, "audio fifo");
      }
    }
  }
  return Status::Ok();
}

Status ExportAudioWriter::Drain(bool final) {
  const int frameSize = enc_->frame_size > 0 ? enc_->frame_size : 1024;
  for (;;) {
    const int64_t left = totalEncFrames_ - encPos_;
    if (left <= 0) {
      av_audio_fifo_reset(fifo_);
      return Status::Ok();
    }
    const int have = av_audio_fifo_size(fifo_);
    int take = 0;
    if (have >= frameSize) {
      take = frameSize;
    } else if (final && have > 0) {
      take = have;
    } else {
      return Status::Ok();
    }
    take = static_cast<int>(std::min<int64_t>(take, left));
    if (av_frame_make_writable(frame_) < 0) {
      return Status::Fail(kErrEncodeFailed, "audio frame writable");
    }
    void* planes[1] = {frame_->data[0]};
    if (av_audio_fifo_read(fifo_, planes, take) < take) {
      return Status::Fail(kErrEncodeFailed, "audio fifo read");
    }
    frame_->nb_samples = take;
    frame_->pts = encPos_;
    auto st = EncodeFrame(frame_);
    if (!st.ok) {
      return st;
    }
    encPos_ += take;
  }
}

Status ExportAudioWriter::WriteUntil(int64_t untilUs, std::atomic<bool>* cancel) {
  if (enc_ == nullptr) {
    return Status::Ok();
  }
  if (Cancelled(cancel)) {
    return Status::Fail(kErrCancelled, "export audio");
  }
  auto st = Feed(FramesAt(untilUs, source_->sampleRate()), false);
  if (!st.ok) {
    return st;
  }
  return Drain(false);
}

Status ExportAudioWriter::Finish(std::atomic<bool>* cancel) {
  if (enc_ == nullptr) {
    return Status::Ok();
  }
  if (Cancelled(cancel)) {
    return Status::Fail(kErrCancelled, "export audio");
  }
  auto st = Feed(totalSrcFrames_, true);
  if (!st.ok) {
    return st;
  }
  // The resampler may come out a few frames short of the exact length.
  const int64_t produced = encPos_ + av_audio_fifo_size(fifo_);
  if (produced < totalEncFrames_) {
    const int64_t pad = totalEncFrames_ - produced;
    const int bps = av_get_bytes_per_sample(enc_->sample_fmt);
    conv_.assign(static_cast<size_t>(pad) * static_cast<size_t>(bps), 0);
    void* planes[1] = {conv_.data()};
    if (av_audio_fifo_write(fifo_, planes, static_cast<int>(pad)) < pad) {
      return Status::Fail(kErrEncodeFailed, "audio fifo");
    }
  }
  st = Drain(true);
  if (!st.ok) {
    return st;
  }
  return EncodeFrame(nullptr);
}

#endif  // HAVE_FFMPEG

}  // namespace video
}  // namespace sherpa_onnx
