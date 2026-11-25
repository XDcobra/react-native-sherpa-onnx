#ifdef __ANDROID__

#include "platform/android/AMediaCodecEncoder.h"

#include "VideoLog.h"
#include "encode/CodecConfigProfile.h"
#include "encode/HdrExportSupport.h"
#include "encode/EosDrainWait.h"
#include "encode/InputSlotWait.h"

#include "libyuv/planar_functions.h"

#include <android/api-level.h>

#include <algorithm>
#include <array>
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

int64_t NowNs() {
  return static_cast<int64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                  std::chrono::steady_clock::now().time_since_epoch())
                                  .count());
}

/** `MediaCodecInfo.CodecCapabilities.COLOR_FormatSurface`. */
constexpr int32_t kColorFormatSurface = 0x7F000789;
/** `MediaCodecInfo.CodecProfileLevel.HEVCProfileMain10`. */
constexpr int32_t kHevcProfileMain10 = 2;
/** `MediaCodecInfo.CodecProfileLevel.HEVCProfileMain10HDR10`. */
constexpr int32_t kHevcProfileMain10Hdr10 = 0x1000;

/** `MediaFormat.KEY_HDR_STATIC_INFO`: CTA-861.3 Static Metadata Descriptor Type 1, little-endian. */
std::array<uint8_t, 25> HdrStaticInfoType1(const HdrStaticInfo& h) {
  std::array<uint8_t, 25> b{};
  size_t i = 1;  // b[0] = descriptor id 0
  auto put = [&](double v) {
    const uint32_t u = v <= 0 ? 0u : v >= 65535 ? 65535u : static_cast<uint32_t>(v + 0.5);
    b[i++] = static_cast<uint8_t>(u & 0xff);
    b[i++] = static_cast<uint8_t>(u >> 8);
  };
  for (int k = 0; k < 8; ++k) put(h.hasMastering ? h.primaries[k] / 0.00002 : 0);  // R, G, B, W
  put(h.hasMastering ? h.maxLuminance : 0);                                          // cd/m2
  put(h.hasMastering ? h.minLuminance / 0.0001 : 0);                                 // 0.0001 cd/m2
  put(h.hasContentLight ? h.maxCll : 0);
  put(h.hasContentLight ? h.maxFall : 0);
  return b;
}

/** `MediaFormat.COLOR_STANDARD_BT709`, `COLOR_TRANSFER_SDR_VIDEO`, `COLOR_RANGE_LIMITED`. */
constexpr int32_t kStandardBt709 = 1;
constexpr int32_t kTransferSdrVideo = 3;
constexpr int32_t kRangeLimited = 2;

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
  if (mode_ == EncoderInput::Surface) {
    Status st = ConfigureSurface(fmt, track);
    if (!st.ok) {
      AMediaFormat_delete(fmt);
      return st;
    }
  } else {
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
  if (mode_ == EncoderInput::Surface) {
    // Between configure and start (MediaCodec's order).
    ms = AMEDIA_ERROR_UNSUPPORTED;
    if (__builtin_available(android 26, *)) {
      ms = AMediaCodec_createInputSurface(codec_, &inputWindow_);
    }
    if (ms != AMEDIA_OK || inputWindow_ == nullptr) {
      Close();
      return Status::Fail(kErrEncoderUnavailable, "encoder input surface");
    }
  }
  AMediaCodec_start(codec_);
  configured_ = true;
  sawEos_ = false;
  outputsSeen_ = 0;
  {
    std::lock_guard<std::mutex> lock(mu_);
    codecConfig_.clear();
    collected_.clear();
    threadStatus_ = Status::Ok();
    threadEos_ = false;
    stop_ = false;
  }
  if (mode_ == EncoderInput::Surface) {
    drain_ = std::thread([this] { DrainThread(); });
  }
  VIDEO_LOGI("video.encode amc %s fps=%d %dx%d input=%s bits=%d", allowedName_.c_str(), fps_,
             track.codedWidth, track.codedHeight, EncoderInputName(mode_), tenBit_ ? 10 : 8);
  return Status::Ok();
}

bool AMediaCodecEncoder::SetInputMode(EncoderInput mode) {
  if (configured_) {
    return false;
  }
  if (mode == EncoderInput::Surface &&
      android_get_device_api_level() < 26) {  // createInputSurface, signalEndOfInputStream
    return false;
  }
  if (mode == EncoderInput::PixelBufferPool) {
    return false;
  }
  mode_ = mode;
  return true;
}

Status AMediaCodecEncoder::ConfigureSurface(AMediaFormat* fmt, const VideoTrackInfo& track) {
  tenBit_ = track.bitDepth > 8;
  if (tenBit_ && track.codec != VideoCodec::Hevc) {
    return Status::Fail(kErrCodecUnsupported, "10-bit Surface output needs HEVC Main10");
  }
  AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_COLOR_FORMAT, kColorFormatSurface);
  if (tenBit_) {
    // E25: PQ is Main10HDR10 with its static metadata, HLG plain Main10.
    const bool pq = track.color.transfer == 16;
    AMediaFormat_setInt32(fmt, "profile", pq ? kHevcProfileMain10Hdr10 : kHevcProfileMain10);
    if (pq && (track.hdr.hasMastering || track.hdr.hasContentLight)) {
      const std::array<uint8_t, 25> info = HdrStaticInfoType1(track.hdr);
      AMediaFormat_setBuffer(fmt, "hdr-static-info", info.data(), info.size());
    }
  }
  // The colour aspects, always: what the converter is told and what the VUI
  // says. String keys: the AMEDIAFORMAT_KEY_COLOR_* constants are API 28.
  const int standard = MediaCodecColorStandard(track.color);
  const int transfer = MediaCodecColorTransfer(track.color);
  const int range = MediaCodecColorRange(track.color);
  AMediaFormat_setInt32(fmt, "color-standard", standard ? standard : kStandardBt709);
  AMediaFormat_setInt32(fmt, "color-transfer", transfer ? transfer : kTransferSdrVideo);
  AMediaFormat_setInt32(fmt, "color-range", range ? range : kRangeLimited);
  return Status::Ok();
}

void AMediaCodecEncoder::SetConfig(const uint8_t* begin, const uint8_t* end, bool append) {
  std::lock_guard<std::mutex> lock(mu_);
  if (!append) {
    codecConfig_.assign(begin, end);
  } else {
    codecConfig_.insert(codecConfig_.end(), begin, end);
  }
}

std::vector<uint8_t> AMediaCodecEncoder::CodecConfig() const {
  std::lock_guard<std::mutex> lock(mu_);
  return codecConfig_;
}

int64_t AMediaCodecEncoder::outputsSeen() const { return outputsSeen_.load(); }

void AMediaCodecEncoder::DrainThread() {
  for (;;) {
    {
      std::lock_guard<std::mutex> lock(mu_);
      if (stop_ || threadEos_ || !threadStatus_.ok) {
        break;
      }
    }
    std::vector<EncodedPacket> got;
    const EncoderPoll r = PollOutput(&got, 10000);
    std::lock_guard<std::mutex> lock(mu_);
    for (auto& p : got) {
      collected_.push_back(std::move(p));
    }
    if (r == EncoderPoll::Error) {
      threadStatus_ = Status::Fail(kErrEncodeFailed, "encoder output error");
    }
    if (r == EncoderPoll::Eos) {
      threadEos_ = true;
    }
    if (r != EncoderPoll::Idle) {
      cv_.notify_all();
    }
  }
  cv_.notify_all();
}

void AMediaCodecEncoder::StopDrainThread() {
  if (!drain_.joinable()) {
    return;
  }
  {
    std::lock_guard<std::mutex> lock(mu_);
    stop_ = true;
  }
  drain_.join();
}

Status AMediaCodecEncoder::DrainAvailable(std::vector<EncodedPacket>* out) {
  if (mode_ != EncoderInput::Surface) {
    return Status::Ok();  // buffer input drains inside Encode
  }
  if (!configured_ || out == nullptr) {
    return Status::Fail(kErrEncoderUnavailable, "encoder");
  }
  std::lock_guard<std::mutex> lock(mu_);
  for (auto& p : collected_) {
    out->push_back(std::move(p));
  }
  collected_.clear();
  if (!threadStatus_.ok) {
    return threadStatus_;
  }
  if (tenBit_ && !codecConfig_.empty() && !HevcConfigIsTenBit(codecConfig_)) {
    // Only keep-HDR exports ask for 10 bits: the refusal is theirs, and the
    // encoder is left out of getHdrExportSupport and the next selections.
    RecordEightBitTenBitEncoder(allowedName_);
    return Status::Fail(kErrHdrExportUnsupported,
                        allowedName_ + " wrote an 8-bit stream (SPS profile " +
                            std::to_string(HevcProfileIdcFromConfig(codecConfig_)) +
                            ") for a 10-bit Surface output; getHdrExportSupport() leaves it out "
                            "from now on");
  }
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
  if (!CodecConfig().empty() || !codec_) {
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
      SetConfig(b, b + size, true);
    }
  }
  AMediaFormat_delete(fmt);
  const size_t csd = CodecConfig().size();
  if (csd > 0) {
    VIDEO_LOGI("video.encode amc csd from output format bytes=%zu", csd);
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
      SetConfig(begin, end, false);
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
      [&] { return outputsSeen_.load(); },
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
  if (mode_ != EncoderInput::Buffers) {
    return Status::Fail(kErrInvalidState, "Encode needs buffer input");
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
  if (mode_ == EncoderInput::Surface) {
    media_status_t q = AMEDIA_ERROR_UNSUPPORTED;
    if (__builtin_available(android 26, *)) {
      q = AMediaCodec_signalEndOfInputStream(codec_);
    }
    if (q != AMEDIA_OK) {
      return Status::Fail(kErrEncodeFailed, "signalEndOfInputStream");
    }
    // The end-of-stream buffer may take many frame times (a long GOP on a
    // software encoder): wait while the codec makes progress.
    std::unique_lock<std::mutex> lock(mu_);
    int64_t lastSeen = outputsSeen_;
    int64_t lastChange = NowNs();
    while (!threadEos_ && threadStatus_.ok) {
      cv_.wait_for(lock, std::chrono::milliseconds(20));
      if (outputsSeen_ != lastSeen) {
        lastSeen = outputsSeen_;
        lastChange = NowNs();
      } else if (NowNs() - lastChange >= kEncoderInputStallNs) {
        break;
      }
    }
    const bool eos = threadEos_;
    lock.unlock();
    StopDrainThread();
    Status st = DrainAvailable(out);
    sawEos_ = eos;
    if (!st.ok) {
      return st;
    }
    return eos ? Status::Ok() : Status::Fail(kErrEncodeFailed, "enc eos not reached (stalled)");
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
  StopDrainThread();
  if (codec_) {
    AMediaCodec_stop(codec_);
    AMediaCodec_delete(codec_);
    codec_ = nullptr;
  }
  if (inputWindow_ != nullptr) {
    ANativeWindow_release(inputWindow_);
    inputWindow_ = nullptr;
  }
  configured_ = false;
  sawEos_ = false;
  tenBit_ = false;
  outputsSeen_ = 0;
  std::lock_guard<std::mutex> lock(mu_);
  codecConfig_.clear();
  collected_.clear();
}

}  // namespace video
}  // namespace sherpa_onnx

#endif
