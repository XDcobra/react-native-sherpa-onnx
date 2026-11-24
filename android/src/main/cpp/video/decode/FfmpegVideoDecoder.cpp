#ifdef HAVE_FFMPEG

#include "decode/FfmpegVideoDecoder.h"

#include "VideoLog.h"
#include "codec/CodecCaps.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/imgutils.h>
#include <libavutil/pixdesc.h>
}

#include "libyuv/convert.h"

#include <cstring>
#include <string>

namespace sherpa_onnx {
namespace video {

struct FfmpegVideoDecoder::Impl {
  AVCodecContext* ctx = nullptr;
  AVFrame* frame = nullptr;
  VideoTrackInfo track;
};

FfmpegVideoDecoder::FfmpegVideoDecoder()
    : impl_(std::make_unique<Impl>()) {}

FfmpegVideoDecoder::~FfmpegVideoDecoder() { Close(); }

Status FfmpegVideoDecoder::Configure(const VideoTrackInfo& track) {
  Close();
  impl_->track = track;
  AVCodecID id = AV_CODEC_ID_H264;
  if (track.codec == VideoCodec::Hevc) {
    id = AV_CODEC_ID_HEVC;
  } else if (track.codec == VideoCodec::Vp9) {
    id = AV_CODEC_ID_VP9;
  }
  const AVCodec* codec = avcodec_find_decoder(id);
  if (codec == nullptr) {
    return Status::Fail(kErrSwDecoderDisabled, "avcodec_find_decoder");
  }
  impl_->ctx = avcodec_alloc_context3(codec);
  if (impl_->ctx == nullptr) {
    return Status::Fail(kErrDecoderUnavailable, "alloc ctx");
  }
  impl_->ctx->width = track.codedWidth;
  impl_->ctx->height = track.codedHeight;
  impl_->ctx->thread_count = sherpa_onnx::codec::FfmpegThreadCount();
  impl_->ctx->thread_type = FF_THREAD_FRAME;
  if (!track.codecConfig.empty()) {
    impl_->ctx->extradata = static_cast<uint8_t*>(
        av_mallocz(track.codecConfig.size() + AV_INPUT_BUFFER_PADDING_SIZE));
    if (impl_->ctx->extradata == nullptr) {
      Close();
      return Status::Fail(kErrDecoderUnavailable, "extradata");
    }
    std::memcpy(impl_->ctx->extradata, track.codecConfig.data(),
                track.codecConfig.size());
    impl_->ctx->extradata_size = static_cast<int>(track.codecConfig.size());
  }
  const int opened = avcodec_open2(impl_->ctx, codec, nullptr);
  if (opened < 0) {
    Close();
    return Status::Fail(kErrDecoderUnavailable, "avcodec_open2");
  }
  VIDEO_LOGI("video.decode ffmpeg open %s threads=%d type=%d %dx%d",
             VideoCodecName(track.codec), impl_->ctx->thread_count,
             impl_->ctx->thread_type, track.codedWidth, track.codedHeight);
  impl_->frame = av_frame_alloc();
  if (impl_->frame == nullptr) {
    Close();
    return Status::Fail(kErrDecoderUnavailable, "av_frame");
  }
  configured_ = true;
  VIDEO_LOGI("video.decode ffmpeg %s threads=%d %dx%d",
             VideoCodecName(track.codec), impl_->ctx->thread_count,
             track.codedWidth, track.codedHeight);
  return Status::Ok();
}

Status FfmpegVideoDecoder::Submit(const EncodedPacket& packet) {
  if (!configured_ || impl_->ctx == nullptr) {
    return Status::Fail(kErrDecoderUnavailable, "ffmpeg not configured");
  }
  AVPacket* pkt = av_packet_alloc();
  if (pkt == nullptr) {
    return Status::Fail(kErrDecodeFailed, "av_packet_alloc");
  }
  pkt->data = const_cast<uint8_t*>(packet.payload.data());
  pkt->size = static_cast<int>(packet.payload.size());
  pkt->pts = packet.ptsUs;
  pkt->dts = packet.dtsUs;
  if (packet.flags & kSampleKey) {
    pkt->flags |= AV_PKT_FLAG_KEY;
  }
  const int sent = avcodec_send_packet(impl_->ctx, pkt);
  av_packet_free(&pkt);
  if (sent < 0) {
    VIDEO_LOGW("video.decode ffmpeg send fail ptsUs=%lld rc=%d",
               static_cast<long long>(packet.ptsUs), sent);
    return Status::Fail(kErrDecodeFailed, "avcodec_send_packet");
  }
  ++submitCount_;
  int got = 0;
  auto st = DrainReceived(&got);
  if (!st.ok) {
    return st;
  }
  VIDEO_LOGI("video.decode ffmpeg submit ptsUs=%lld sent=0 got=%d queued=%zu",
             static_cast<long long>(packet.ptsUs), got, out_.size());
  return Status::Ok();
}

Status FfmpegVideoDecoder::DrainReceived(int* gotOut) {
  int got = 0;
  AVFrame* fr = impl_->frame;
  while (fr && avcodec_receive_frame(impl_->ctx, fr) == 0) {
    ++got;
    const bool tenBit = fr->format == AV_PIX_FMT_YUV420P10LE;
    if (!tenBit && fr->format != AV_PIX_FMT_YUV420P &&
        fr->format != AV_PIX_FMT_YUVJ420P) {
      VIDEO_LOGW("video.decode ffmpeg pix_fmt=%d %dx%d", fr->format, fr->width,
                 fr->height);
      const char* name = av_get_pix_fmt_name(static_cast<AVPixelFormat>(fr->format));
      av_frame_unref(fr);
      return Status::Fail(kErrCodecUnsupported,
                          std::string("pixel format not supported: ") +
                              (name ? name : "unknown"));
    }
    const int w = fr->width;
    const int h = fr->height;
    const int64_t pts = fr->pts;
    if (tenBit && keepHighBitDepth_) {
      // GPU input: P010, 2 bytes per sample, for the plane upload.
      DecodedRawFrame out;
      const int stride = AlignUp(w * 2);
      auto st = out.storage.Allocate(static_cast<size_t>(stride) * h +
                                     static_cast<size_t>(stride) * ((h + 1) / 2));
      if (!st.ok) {
        av_frame_unref(fr);
        return st;
      }
      auto* dstY = reinterpret_cast<uint16_t*>(out.storage.data());
      auto* dstUv = reinterpret_cast<uint16_t*>(out.storage.data() + static_cast<size_t>(stride) * h);
      const int rc = libyuv::I010ToP010(
          reinterpret_cast<const uint16_t*>(fr->data[0]), fr->linesize[0] / 2,
          reinterpret_cast<const uint16_t*>(fr->data[1]), fr->linesize[1] / 2,
          reinterpret_cast<const uint16_t*>(fr->data[2]), fr->linesize[2] / 2, dstY, stride / 2,
          dstUv, stride / 2, w, h);
      av_frame_unref(fr);
      if (rc != 0) {
        return Status::Fail(kErrDecodeFailed, "YUV to P010");
      }
      out.bitDepth = 10;
      out.view.y = {reinterpret_cast<const uint8_t*>(dstY), stride};
      out.view.uv = {reinterpret_cast<const uint8_t*>(dstUv), stride};
      out.view.width = w;
      out.view.height = h;
      out.ptsUs = pts;
      std::lock_guard<std::mutex> lock(outMu_);
      out_.push_back(std::move(out));
      continue;
    }
    const int yStride = AlignUp(w);
    const int uvStride = AlignUp(w);
    DecodedRawFrame out;
    const size_t bytes =
        static_cast<size_t>(yStride) * static_cast<size_t>(h) +
        static_cast<size_t>(uvStride) * static_cast<size_t>((h + 1) / 2);
    auto st = out.storage.Allocate(bytes);
    if (!st.ok) {
      av_frame_unref(fr);
      return st;
    }
    uint8_t* dstY = out.storage.data();
    uint8_t* dstUv = dstY + static_cast<size_t>(yStride) * static_cast<size_t>(h);
    // 10-bit (HEVC Main10, ...) is narrowed to 8-bit NV12, the format the
    // rest of the pipeline works in. libyuv scales 10 -> 8 bit exactly
    // (limited-range 64..940 lands on 16..235). The transfer function is not
    // touched: HDR (PQ / HLG) sources keep their HDR curve in 8 bits.
    const int rc =
        tenBit
            ? libyuv::I010ToNV12(
                  reinterpret_cast<const uint16_t*>(fr->data[0]),
                  fr->linesize[0] / 2,
                  reinterpret_cast<const uint16_t*>(fr->data[1]),
                  fr->linesize[1] / 2,
                  reinterpret_cast<const uint16_t*>(fr->data[2]),
                  fr->linesize[2] / 2, dstY, yStride, dstUv, uvStride, w, h)
            : libyuv::I420ToNV12(fr->data[0], fr->linesize[0], fr->data[1],
                                 fr->linesize[1], fr->data[2], fr->linesize[2],
                                 dstY, yStride, dstUv, uvStride, w, h);
    av_frame_unref(fr);
    if (rc != 0) {
      return Status::Fail(kErrDecodeFailed, "YUV to NV12");
    }
    out.view.y.data = dstY;
    out.view.y.stride = yStride;
    out.view.uv.data = dstUv;
    out.view.uv.stride = uvStride;
    out.view.width = w;
    out.view.height = h;
    out.ptsUs = pts;
    VIDEO_LOGI("video.decode ffmpeg frame pts=%lld %dx%d queued=%zu",
               static_cast<long long>(pts), w, h, out_.size() + 1);
    std::lock_guard<std::mutex> lock(outMu_);
    out_.push_back(std::move(out));
  }
  if (gotOut) {
    *gotOut = got;
  }
  return Status::Ok();
}

Status FfmpegVideoDecoder::SignalEnd() {
  if (!configured_ || impl_->ctx == nullptr) {
    return Status::Fail(kErrDecoderUnavailable, "ffmpeg not configured");
  }
  avcodec_send_packet(impl_->ctx, nullptr);
  int got = 0;
  auto st = DrainReceived(&got);
  VIDEO_LOGI("video.decode ffmpeg signal-end got=%d queued=%zu", got,
             out_.size());
  return st;
}

Status FfmpegVideoDecoder::Flush() {
  if (impl_->ctx) {
    avcodec_send_packet(impl_->ctx, nullptr);
    AVFrame* fr = impl_->frame;
    while (fr && avcodec_receive_frame(impl_->ctx, fr) == 0) {
      av_frame_unref(fr);
    }
    avcodec_flush_buffers(impl_->ctx);
  }
  {
    std::lock_guard<std::mutex> lock(outMu_);
    out_.clear();
  }
  ++flushCount_;
  return Status::Ok();
}

bool FfmpegVideoDecoder::Receive(DecodedRawFrame* out) {
  if (out == nullptr) return false;
  std::lock_guard<std::mutex> lock(outMu_);
  if (out_.empty()) return false;
  *out = std::move(out_.front());
  out_.pop_front();
  return true;
}

void FfmpegVideoDecoder::Close() {
  if (impl_->frame) {
    av_frame_free(&impl_->frame);
  }
  if (impl_->ctx) {
    avcodec_free_context(&impl_->ctx);
  }
  {
    std::lock_guard<std::mutex> lock(outMu_);
    out_.clear();
  }
  configured_ = false;
}

}  // namespace video
}  // namespace sherpa_onnx

#endif  // HAVE_FFMPEG
