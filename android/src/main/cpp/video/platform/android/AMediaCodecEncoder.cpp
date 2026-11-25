#ifdef __ANDROID__

#include "platform/android/AMediaCodecEncoder.h"

#include "VideoLog.h"
#include "encode/EosDrainWait.h"
#include "encode/InputSlotWait.h"

#include "libyuv/planar_functions.h"

#include <algorithm>
#include <chrono>
#include <string>

namespace sherpa_onnx {
namespace video {

namespace {

int FpsFromTrack(const VideoTrackInfo& track) {
  if (track.nominalFps.num > 0 && track.nominalFps.den > 0) {
    const int fps =
        (track.nominalFps.num + track.nominalFps.den / 2) / track.nominalFps.den;
    return std::max(1, fps);
  }
  return 30;
}

size_t PackedNv12Bytes(int w, int h) {
  return static_cast<size_t>(w) * static_cast<size_t>(h) +
         static_cast<size_t>(w) * static_cast<size_t>((h + 1) / 2);
}

bool PackNv12Into(const Nv12View& nv12, uint8_t* dst, size_t cap) {
  const int w = nv12.width;
  const int h = nv12.height;
  if (dst == nullptr || nv12.y.data == nullptr || nv12.uv.data == nullptr ||
      w <= 0 || h <= 0 || nv12.y.stride < w || nv12.uv.stride < w) {
    return false;
  }
  const size_t need = PackedNv12Bytes(w, h);
  if (cap < need) {
    return false;
  }
  const size_t yBytes = static_cast<size_t>(w) * static_cast<size_t>(h);
  libyuv::CopyPlane(nv12.y.data, nv12.y.stride, dst, w, w, h);
  libyuv::CopyPlane(nv12.uv.data, nv12.uv.stride, dst + yBytes, w, w,
                    (h + 1) / 2);
  return true;
}

}  // namespace

AMediaCodecEncoder::AMediaCodecEncoder() = default;
AMediaCodecEncoder::~AMediaCodecEncoder() { Close(); }

Status AMediaCodecEncoder::Configure(const VideoTrackInfo& track, int bitrate) {
  Close();
  if (allowedName_.empty()) {
    return Status::Fail(kErrEncoderUnavailable, "no encoder name");
  }
  if (track.codedWidth <= 0 || track.codedHeight <= 0) {
    return Status::Fail(kErrInvalidArgument, "encoder size");
  }
  fps_ = FpsFromTrack(track);
  const char* mime = VideoCodecMime(track.codec);
  AMediaFormat* fmt = AMediaFormat_new();
  AMediaFormat_setString(fmt, AMEDIAFORMAT_KEY_MIME, mime);
  AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_WIDTH, track.codedWidth);
  AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_HEIGHT, track.codedHeight);
  AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_BIT_RATE,
                        bitrate > 0 ? bitrate : 2'000'000);
  AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_FRAME_RATE, fps_);
  AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_I_FRAME_INTERVAL, 1);
  AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_COLOR_FORMAT, 21);  // NV12
  // Colour description, so the encoder writes it into the bitstream (VUI).
  // String keys: the AMEDIAFORMAT_KEY_COLOR_* constants need API 28, minSdk is
  // 24; MediaCodec reads these keys on every release that has them.
  if (const int v = MediaCodecColorStandard(track.color)) {
    AMediaFormat_setInt32(fmt, "color-standard", v);
  }
  if (const int v = MediaCodecColorTransfer(track.color)) {
    AMediaFormat_setInt32(fmt, "color-transfer", v);
  }
  if (const int v = MediaCodecColorRange(track.color)) {
    AMediaFormat_setInt32(fmt, "color-range", v);
  }
  codec_ = AMediaCodec_createCodecByName(allowedName_.c_str());
  if (!codec_) {
    AMediaFormat_delete(fmt);
    return Status::Fail(kErrEncoderUnavailable, allowedName_.c_str());
  }
  media_status_t ms =
      AMediaCodec_configure(codec_, fmt, nullptr, nullptr,
                            AMEDIACODEC_CONFIGURE_FLAG_ENCODE);
  AMediaFormat_delete(fmt);
  if (ms != AMEDIA_OK) {
    Close();
    return Status::Fail(kErrEncoderUnavailable, "encoder configure");
  }
  AMediaCodec_start(codec_);
  configured_ = true;
  sawEos_ = false;
  outputsSeen_ = 0;
  codecConfig_.clear();
  VIDEO_LOGI("video.encode amc %s fps=%d %dx%d", allowedName_.c_str(), fps_,
             track.codedWidth, track.codedHeight);
  return Status::Ok();
}

/**
 * Some encoders never emit a BUFFER_FLAG_CODEC_CONFIG buffer and only carry
 * their parameter sets as csd-0 / csd-1 of the output format (announced with
 * INFO_OUTPUT_FORMAT_CHANGED, which a short clip gets only at end of stream).
 * Both are Annex-B, so csd-0 followed by csd-1 is the same stream a config
 * buffer would hold.
 */
void AMediaCodecEncoder::TakeConfigFromOutputFormat() {
  if (!codecConfig_.empty() || !codec_) {
    return;
  }
  AMediaFormat* fmt = AMediaCodec_getOutputFormat(codec_);
  if (!fmt) {
    return;
  }
  for (const char* key : {"csd-0", "csd-1"}) {
    void* data = nullptr;
    size_t size = 0;
    if (AMediaFormat_getBuffer(fmt, key, &data, &size) && data && size > 0) {
      const auto* b = static_cast<const uint8_t*>(data);
      codecConfig_.insert(codecConfig_.end(), b, b + size);
    }
  }
  AMediaFormat_delete(fmt);
  if (!codecConfig_.empty()) {
    VIDEO_LOGI("video.encode amc csd from output format bytes=%zu",
               codecConfig_.size());
  }
}

EncoderPoll AMediaCodecEncoder::PollOutput(std::vector<EncodedPacket>* out,
                                           int64_t timeoutUs) {
  AMediaCodecBufferInfo info;
  const ssize_t oix = AMediaCodec_dequeueOutputBuffer(codec_, &info, timeoutUs);
  if (oix == AMEDIACODEC_INFO_TRY_AGAIN_LATER) {
    return EncoderPoll::Idle;
  }
  if (oix == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
    TakeConfigFromOutputFormat();
    return EncoderPoll::Progress;
  }
  if (oix == AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) {
    return EncoderPoll::Progress;
  }
  if (oix < 0) {
    return EncoderPoll::Error;
  }
  ++outputsSeen_;
  size_t osz = 0;
  uint8_t* obuf =
      AMediaCodec_getOutputBuffer(codec_, static_cast<size_t>(oix), &osz);
  const bool eos = (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) != 0;
  const bool csd = (info.flags & AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG) != 0;
  if (obuf && info.size > 0) {
    const uint8_t* begin = obuf + info.offset;
    const uint8_t* end = begin + info.size;
    if (csd) {
      codecConfig_.assign(begin, end);
      VIDEO_LOGI("video.encode amc csd bytes=%d", info.size);
    } else {
      EncodedPacket pkt;
      pkt.ptsUs = static_cast<int64_t>(info.presentationTimeUs);
      pkt.dtsUs = pkt.ptsUs;
      if (info.flags & AMEDIACODEC_BUFFER_FLAG_KEY_FRAME) {
        pkt.flags = kSampleKey;
      }
      pkt.payload.assign(begin, end);
      out->push_back(std::move(pkt));
    }
  }
  AMediaCodec_releaseOutputBuffer(codec_, static_cast<size_t>(oix), false);
  if (eos) {
    sawEos_ = true;
    return EncoderPoll::Eos;
  }
  return EncoderPoll::Progress;
}

/** Takes what the encoder has ready now; never waits (per-frame path). */
Status AMediaCodecEncoder::DrainOutputs(std::vector<EncodedPacket>* out) {
  if (!codec_ || out == nullptr) {
    return Status::Fail(kErrEncodeFailed, "drain");
  }
  // A bounded batch per call: the next frame's call continues, nothing is lost.
  for (int loops = 0; loops < 8; ++loops) {
    const EncoderPoll r = PollOutput(out, 0);
    if (r == EncoderPoll::Idle || r == EncoderPoll::Error ||
        r == EncoderPoll::Eos) {
      break;
    }
  }
  return Status::Ok();
}

/** Takes the encoder's last output after end of stream, up to its EOS buffer. */
Status AMediaCodecEncoder::DrainUntilEndOfStream(
    std::vector<EncodedPacket>* out) {
  if (!codec_ || out == nullptr) {
    return Status::Fail(kErrEncodeFailed, "drain");
  }
  if (sawEos_) {
    return Status::Ok();
  }
  const EosDrain r = DrainUntilEos(
      [&] { return PollOutput(out, 20000); },
      [] {
        return static_cast<int64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now().time_since_epoch())
                .count());
      },
      kEncoderInputStallNs);
  if (r == EosDrain::Stalled) {
    return Status::Fail(kErrEncodeFailed, "enc eos not reached (stalled)");
  }
  if (r == EosDrain::Error) {
    return Status::Fail(kErrEncodeFailed, "enc eos drain");
  }
  return Status::Ok();
}

ssize_t AMediaCodecEncoder::AcquireInputSlot(std::vector<EncodedPacket>* out,
                                             Status* drainStatus) {
  return AcquireEncoderInputSlot(
      [&] { return AMediaCodec_dequeueInputBuffer(codec_, 10000); },
      [&] {
        *drainStatus = DrainOutputs(out);
        return drainStatus->ok;
      },
      [&] { return outputsSeen_; },
      [] {
        return static_cast<int64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now().time_since_epoch())
                .count());
      },
      kEncoderInputStallNs);
}

Status AMediaCodecEncoder::Encode(const RawFrame& frame,
                                  std::vector<EncodedPacket>* out) {
  if (!configured_ || !codec_ || out == nullptr) {
    return Status::Fail(kErrEncoderUnavailable, "encoder");
  }
  if (frame.nv12.width <= 0 || frame.nv12.height <= 0 ||
      frame.nv12.y.data == nullptr || frame.nv12.uv.data == nullptr ||
      frame.nv12.y.stride < frame.nv12.width ||
      frame.nv12.uv.stride < frame.nv12.width) {
    return Status::Fail(kErrInvalidArgument, "enc nv12");
  }
  const size_t need =
      PackedNv12Bytes(frame.nv12.width, frame.nv12.height);
  Status drainStatus = Status::Ok();
  const ssize_t ix = AcquireInputSlot(out, &drainStatus);
  if (ix == -2) {
    return drainStatus;
  }
  if (ix < 0) {
    return Status::Fail(kErrEncodeFailed, "enc input");
  }
  size_t cap = 0;
  uint8_t* buf = AMediaCodec_getInputBuffer(codec_, static_cast<size_t>(ix), &cap);
  if (buf == nullptr || !PackNv12Into(frame.nv12, buf, cap)) {
    // The slot was dequeued: queue it back empty so the encoder keeps it.
    AMediaCodec_queueInputBuffer(codec_, static_cast<size_t>(ix), 0, 0, 0, 0);
    return Status::Fail(kErrEncodeFailed, "enc size");
  }
  media_status_t q = AMediaCodec_queueInputBuffer(
      codec_, static_cast<size_t>(ix), 0, need,
      static_cast<uint64_t>(frame.ptsUs), 0);
  if (q != AMEDIA_OK) {
    return Status::Fail(kErrEncodeFailed, "enc queue");
  }
  return DrainOutputs(out);
}

Status AMediaCodecEncoder::Flush(std::vector<EncodedPacket>* out) {
  if (!configured_ || !codec_ || out == nullptr) {
    return Status::Fail(kErrEncoderUnavailable, "encoder flush");
  }
  Status drainStatus = Status::Ok();
  const ssize_t ix = AcquireInputSlot(out, &drainStatus);
  if (ix == -2) {
    return drainStatus;
  }
  if (ix < 0) {
    return Status::Fail(kErrEncodeFailed, "enc eos input");
  }
  media_status_t q = AMediaCodec_queueInputBuffer(
      codec_, static_cast<size_t>(ix), 0, 0, 0,
      AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM);
  if (q != AMEDIA_OK) {
    return Status::Fail(kErrEncodeFailed, "enc eos queue");
  }
  return DrainUntilEndOfStream(out);
}

void AMediaCodecEncoder::Close() {
  if (codec_) {
    AMediaCodec_stop(codec_);
    AMediaCodec_delete(codec_);
    codec_ = nullptr;
  }
  configured_ = false;
  sawEos_ = false;
  outputsSeen_ = 0;
  codecConfig_.clear();
}

}  // namespace video
}  // namespace sherpa_onnx

#endif
