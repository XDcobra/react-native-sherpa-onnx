#ifdef __ANDROID__

#include "platform/android/AMediaCodecDecoder.h"

#include "VideoLog.h"
#include "decode/EosSlotWait.h"
#include "demux/BitstreamUtil.h"

#include "libyuv/convert.h"
#include "libyuv/convert_from.h"
#include "libyuv/planar_functions.h"

#include <media/NdkMediaError.h>

#include <android/hardware_buffer.h>
#include <algorithm>
#include <chrono>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

namespace sherpa_onnx {
namespace video {

void AMediaCodecDecoder::ApplyCsd(AMediaFormat* fmt, VideoCodec codec,
                                  const std::vector<uint8_t>& config) {
  if (fmt == nullptr || config.empty()) return;
  if (codec == VideoCodec::Vp9) {
    AMediaFormat_setBuffer(fmt, "csd-0", config.data(), config.size());
    VIDEO_LOGI("video.decode csd vp9 raw=%zu", config.size());
    return;
  }
  BitstreamUtil::AnnexBCsd csd;
  auto st = BitstreamUtil::MakeAnnexBCsd(codec, config, &csd);
  if (!st.ok || csd.csd0.empty()) {
    AMediaFormat_setBuffer(fmt, "csd-0", config.data(), config.size());
    VIDEO_LOGW("video.decode csd fallback raw=%zu code=%s", config.size(),
               st.errorMessage.c_str());
    return;
  }
  AMediaFormat_setBuffer(fmt, "csd-0", csd.csd0.data(), csd.csd0.size());
  if (!csd.csd1.empty()) {
    AMediaFormat_setBuffer(fmt, "csd-1", csd.csd1.data(), csd.csd1.size());
  }
  VIDEO_LOGI("video.decode csd codec=%d csd0=%zu csd1=%zu",
             static_cast<int>(codec), csd.csd0.size(), csd.csd1.size());
}

AMediaCodecDecoder::AMediaCodecDecoder() = default;

AMediaCodecDecoder::~AMediaCodecDecoder() { Close(); }

Status AMediaCodecDecoder::Configure(const VideoTrackInfo& track) {
  Close();
  if (allowedName_.empty()) {
    return Status::Fail(kErrDecoderUnavailable, "no decoder name");
  }
  track_ = track;
  const char* mime = VideoCodecMime(track.codec);
  AMediaFormat* fmt = AMediaFormat_new();
  AMediaFormat_setString(fmt, AMEDIAFORMAT_KEY_MIME, mime);
  AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_WIDTH, track.codedWidth);
  AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_HEIGHT, track.codedHeight);
  ApplyCsd(fmt, track.codec, track.codecConfig);
  // CPU sink: default AImageReader_new allocates GPU+composer usage. This path
  // only reads via AImage_getPlaneData, so CPU_READ_OFTEN is the consumer flag.
  constexpr int kMaxImages = 8;
  media_status_t ms = AMEDIA_ERROR_UNKNOWN;
  if (__builtin_available(android 26, *)) {
    ms = AImageReader_newWithUsage(
        track.codedWidth, track.codedHeight, AIMAGE_FORMAT_YUV_420_888,
        AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN, kMaxImages, &reader_);
  } else {
    ms = AImageReader_new(track.codedWidth, track.codedHeight,
                          AIMAGE_FORMAT_YUV_420_888, kMaxImages, &reader_);
  }
  if (ms != AMEDIA_OK || reader_ == nullptr) {
    AMediaFormat_delete(fmt);
    return Status::Fail(kErrDecoderUnavailable, "AImageReader");
  }
  // Worker drains after each render in PumpCodec. A listener would call
  // DrainImages on the ImageReader looper and race acquire/PTS assignment.
  AImageReader_getWindow(reader_, &window_);
  codec_ = AMediaCodec_createCodecByName(allowedName_.c_str());
  if (codec_ == nullptr) {
    AMediaFormat_delete(fmt);
    Close();
    return Status::Fail(kErrDecoderUnavailable, allowedName_.c_str());
  }
  ms = AMediaCodec_configure(codec_, fmt, window_, nullptr, 0);
  AMediaFormat_delete(fmt);
  if (ms != AMEDIA_OK) {
    Close();
    return Status::Fail(kErrDecoderUnavailable, "configure");
  }
  AMediaCodec_start(codec_);
  configured_ = true;
  VIDEO_LOGI("video.decode amc %s %dx%d", allowedName_.c_str(),
             track.codedWidth, track.codedHeight);
  return Status::Ok();
}

Status AMediaCodecDecoder::Submit(const EncodedPacket& packet) {
  if (!configured_ || codec_ == nullptr) {
    return Status::Fail(kErrDecoderUnavailable, "not configured");
  }
  std::vector<uint8_t> annexb;
  const uint8_t* data = packet.payload.data();
  size_t size = packet.payload.size();
  // MP4/MKV samples carry NAL units behind a length prefix whose width is in
  // the avcC / hvcC record (usually 4, not always); MediaCodec wants Annex-B.
  // VP9 is raw (vpcC) and is never rewritten.
  bool converted = false;
  auto conv = BitstreamUtil::SampleToAnnexB(track_.codec, track_.codecConfig,
                                            data, size, &annexb, &converted);
  if (!conv.ok) {
    return conv;
  }
  if (converted) {
    data = annexb.data();
    size = annexb.size();
  }
  // Release rendered ImageReader slots first. MediaCodec will not give a new
  // input while its output port is full (see MediaCodec Executing/Running).
  PumpCodec(0);
  DrainImages();
  // Never block here: a decoder that reorders emits only after more input, so
  // the caller decides whether to feed more or to wait for output.
  const ssize_t ix = AMediaCodec_dequeueInputBuffer(codec_, 0);
  if (ix == AMEDIACODEC_INFO_TRY_AGAIN_LATER) {
    return Status::Fail(kErrTryAgain, "input buffer");
  }
  if (ix < 0) {
    VIDEO_LOGW("video.decode amc input-starved ix=%zd",
               static_cast<ssize_t>(ix));
    return Status::Fail(kErrDecodeFailed, "input buffer");
  }
  size_t bufSize = 0;
  uint8_t* buf = AMediaCodec_getInputBuffer(codec_, static_cast<size_t>(ix),
                                            &bufSize);
  if (buf == nullptr || bufSize < size) {
    // The slot was dequeued: queue it back empty, or the decoder loses an
    // input slot for every oversized packet.
    AMediaCodec_queueInputBuffer(codec_, static_cast<size_t>(ix), 0, 0, 0, 0);
    return Status::Fail(kErrDecodeFailed, "input size");
  }
  std::memcpy(buf, data, size);
  uint32_t flags = 0;
  if (packet.flags & kSampleKey) {
    flags |= AMEDIACODEC_BUFFER_FLAG_KEY_FRAME;
  }
  AMediaCodec_queueInputBuffer(codec_, static_cast<size_t>(ix), 0, size,
                               static_cast<uint64_t>(packet.ptsUs), flags);
  queuedSinceStart_ = true;
  ++submitCount_;
  return Status::Ok();
}

Status AMediaCodecDecoder::SignalEnd() {
  if (!configured_ || codec_ == nullptr || sawEos_) {
    return Status::Ok();
  }
  // The input queue can be full of the packets fed ahead: emptying it takes
  // output to be collected. Keep collecting while the decoder makes progress;
  // only a decoder that stops producing fails the end of the stream.
  const ssize_t ix = WaitForEosSlot(
      [this] {
        PumpCodec(0);
        DrainImages();
      },
      [this] { return AMediaCodec_dequeueInputBuffer(codec_, 10000); },
      [this] { return outputsSeen_.load(); },
      [] {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(
                   std::chrono::steady_clock::now().time_since_epoch())
            .count();
      },
      kEosSlotStallNs);
  if (ix < 0) {
    return Status::Fail(kErrDecodeFailed, "eos input");
  }
  const media_status_t q = AMediaCodec_queueInputBuffer(
      codec_, static_cast<size_t>(ix), 0, 0, 0,
      AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM);
  if (q != AMEDIA_OK) {
    return Status::Fail(kErrDecodeFailed, "eos queue");
  }
  sawEos_ = true;
  VIDEO_LOGI("video.decode amc signal-end");
  PumpCodec(0);
  DrainImages();
  return Status::Ok();
}

Status AMediaCodecDecoder::Flush() {
  imageGen_.fetch_add(1);
  DiscardImages();
  // MediaCodec: after EOS the codec is in End-of-Stream and rejects input
  // until flush() returns it to Flushed (or stop/start). We use flush.
  if (codec_ && (queuedSinceStart_ || sawEos_)) {
    AMediaCodec_flush(codec_);
    queuedSinceStart_ = false;
    sawEos_ = false;
  }
  {
    std::lock_guard<std::mutex> lock(outMu_);
    pendingPtsUs_.clear();
    out_.clear();
  }
  ++flushCount_;
  return Status::Ok();
}

void AMediaCodecDecoder::ReadOutputColorRange() {
  AMediaFormat* out = AMediaCodec_getOutputFormat(codec_);
  if (out == nullptr) {
    return;
  }
  int32_t range = 0;
  if (!AMediaFormat_getInt32(out, "color-range", &range)) {
    range = 0;
  }
  outputRange_.store(range);
  VIDEO_LOGI("video.decode amc output range=%d format=%s", range,
             AMediaFormat_toString(out));
  AMediaFormat_delete(out);
}

ColorRange AMediaCodecDecoder::OutputRange(const VideoTrackInfo& track) const {
  // The emulator's decoder (c2.goldfish.*) decodes on the host, which hands
  // over video-range pixels whatever the stream says (a full-range stream
  // with Y 0 / 32 / 224 / 255 arrives as 16 / 43 / 208 / 235), while its
  // output format still reports the stream's range. Believing the format
  // would read those pixels as full range.
  if (allowedName_.find("goldfish") != std::string::npos) {
    return ColorRange::Limited;
  }
  // Every other decoder: the `color-range` of its output format, else the
  // stream's range (pass-through).
  switch (outputRange_.load()) {
    case 1:
      return ColorRange::Full;
    case 2:
      return ColorRange::Limited;
    default:
      return track.range;
  }
}

void AMediaCodecDecoder::PumpCodec(int64_t timeoutUs) {
  if (!configured_ || codec_ == nullptr) {
    return;
  }
  int64_t waitUs = timeoutUs < 0 ? 0 : timeoutUs;
  for (int spin = 0; spin < 8; ++spin) {
    AMediaCodecBufferInfo info;
    const ssize_t ix =
        AMediaCodec_dequeueOutputBuffer(codec_, &info, waitUs);
    if (ix == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED ||
        ix == AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) {
      if (ix == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
        ReadOutputColorRange();
      }
      waitUs = 0;
      continue;
    }
    if (ix == -1101 || ix == -1100) {
      reclaimed_ = true;
      VIDEO_LOGW("video.decode amc reclaim ix=%zd", static_cast<ssize_t>(ix));
      return;
    }
    if (ix < 0) {
      return;
    }
    outputsSeen_.fetch_add(1);
    {
      std::lock_guard<std::mutex> lock(outMu_);
      pendingPtsUs_.push_back(static_cast<int64_t>(info.presentationTimeUs));
    }
    // Surface/ImageReader mode: render=true delivers the buffer to AImageReader.
    AMediaCodec_releaseOutputBuffer(codec_, static_cast<size_t>(ix), true);
    DrainImages();
    // Keep the ImageReader from filling up: wait for the rendered buffers to
    // arrive as images. Only this thread acquires images, so poll instead of
    // sleeping on a condition nobody else signals.
    for (int i = 0; i < 50; ++i) {
      {
        std::lock_guard<std::mutex> lock(outMu_);
        if (pendingPtsUs_.size() <= 2) break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
      DrainImages();
    }
    return;
  }
}

void AMediaCodecDecoder::DrainImages() {
  if (reader_ == nullptr) {
    return;
  }
  const uint64_t gen = imageGen_.load();
  for (;;) {
    AImage* image = nullptr;
    const media_status_t acq = AImageReader_acquireNextImage(reader_, &image);
    if (acq != AMEDIA_OK || image == nullptr) {
      if (acq != AMEDIA_IMGREADER_NO_BUFFER_AVAILABLE) {
        VIDEO_LOGW("video.decode amc acquire acq=%d", static_cast<int>(acq));
      }
      return;
    }
    if (gen != imageGen_.load()) {
      AImage_delete(image);
      continue;
    }
    int64_t ptsUs = 0;
    {
      std::lock_guard<std::mutex> lock(outMu_);
      if (!pendingPtsUs_.empty()) {
        ptsUs = pendingPtsUs_.front();
        pendingPtsUs_.pop_front();
      } else {
        int64_t tsNs = 0;
        AImage_getTimestamp(image, &tsNs);
        ptsUs = tsNs / 1000;
      }
    }
    DecodedRawFrame fr;
    auto st = CopyImageToFrame(image, &fr, ptsUs);
    AImage_delete(image);
    if (!st.ok || fr.view.y.data == nullptr) {
      VIDEO_LOGW("video.decode amc copy failed ptsUs=%lld",
                 static_cast<long long>(ptsUs));
      continue;
    }
    {
      std::lock_guard<std::mutex> lock(outMu_);
      out_.push_back(std::move(fr));
    }
    outCv_.notify_one();
  }
}

bool AMediaCodecDecoder::PopDecoded(DecodedRawFrame* out) {
  if (out == nullptr) {
    return false;
  }
  std::lock_guard<std::mutex> lock(outMu_);
  if (out_.empty()) {
    return false;
  }
  *out = std::move(out_.front());
  out_.pop_front();
  return out->view.y.data != nullptr;
}

bool AMediaCodecDecoder::Receive(DecodedRawFrame* out) {
  PumpCodec(0);
  DrainImages();
  return PopDecoded(out);
}

bool AMediaCodecDecoder::ReceiveWait(DecodedRawFrame* out, int64_t timeoutUs) {
  if (out == nullptr) {
    return false;
  }
  if (timeoutUs < 0) {
    timeoutUs = 0;
  }
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::microseconds(timeoutUs);
  for (;;) {
    PumpCodec(0);
    DrainImages();
    if (PopDecoded(out)) {
      return true;
    }
    auto now = std::chrono::steady_clock::now();
    if (now >= deadline) {
      PumpCodec(0);
      DrainImages();
      if (PopDecoded(out)) {
        return true;
      }
      VIDEO_LOGW("video.decode amc wait-empty codec=%s", allowedName_.c_str());
      return false;
    }
    const auto remainUs = std::chrono::duration_cast<std::chrono::microseconds>(
                              deadline - now)
                              .count();
    const int64_t codecWait =
        remainUs > 20000 ? 20000 : static_cast<int64_t>(remainUs);
    PumpCodec(codecWait);
    DrainImages();
    if (PopDecoded(out)) {
      return true;
    }
    now = std::chrono::steady_clock::now();
    if (now >= deadline) {
      return false;
    }
    const auto waitLeft = std::chrono::duration_cast<std::chrono::microseconds>(
        deadline - now);
    std::unique_lock<std::mutex> lock(outMu_);
    if (!out_.empty()) {
      *out = std::move(out_.front());
      out_.pop_front();
      return out->view.y.data != nullptr;
    }
    outCv_.wait_for(lock, waitLeft);
    if (!out_.empty()) {
      *out = std::move(out_.front());
      out_.pop_front();
      return out->view.y.data != nullptr;
    }
  }
}

Status AMediaCodecDecoder::CopyImageToFrame(AImage* image, DecodedRawFrame* out,
                                            int64_t ptsUs) {
  int32_t w = 0, h = 0, yStride = 0, uStride = 0, vStride = 0;
  int32_t yPix = 1, uPix = 1, vPix = 1;
  uint8_t *y = nullptr, *u = nullptr, *v = nullptr;
  int yLen = 0, uLen = 0, vLen = 0;
  AImage_getWidth(image, &w);
  AImage_getHeight(image, &h);
  AImage_getPlaneRowStride(image, 0, &yStride);
  AImage_getPlaneRowStride(image, 1, &uStride);
  AImage_getPlaneRowStride(image, 2, &vStride);
  AImage_getPlanePixelStride(image, 0, &yPix);
  AImage_getPlanePixelStride(image, 1, &uPix);
  AImage_getPlanePixelStride(image, 2, &vPix);
  AImage_getPlaneData(image, 0, &y, &yLen);
  AImage_getPlaneData(image, 1, &u, &uLen);
  AImage_getPlaneData(image, 2, &v, &vLen);
  if (y == nullptr || u == nullptr || w <= 0 || h <= 0 || yStride < w ||
      uStride <= 0) {
    return Status::Fail(kErrDecodeFailed, "amc image planes");
  }
  const int uvH = (h + 1) / 2;
  const int uvW = (w + 1) / 2;
  const int yPixSafe = yPix > 0 ? yPix : 1;
  const int uPixSafe = uPix > 0 ? uPix : 1;
  const int vPixSafe = vPix > 0 ? vPix : 1;
  // Image.Plane / AImage guarantee last-sample inclusive:
  // rowStride*(planeH-1) + pixelStride*(planeW-1) + 1
  // MTK NV12 reports exactly that for U (uLen = 18431 @ 256x144, uPix=2).
  // The old exclusive-end check used pixelStride*planeW and rejected HW
  // frames on every codec, not just VP9.
  auto planeMin = [](int stride, int pix, int planeW, int planeH) -> int64_t {
    if (stride <= 0 || pix <= 0 || planeW <= 0 || planeH <= 0) {
      return 0;
    }
    return static_cast<int64_t>(stride) * (planeH - 1) +
           static_cast<int64_t>(pix) * (planeW - 1) + 1;
  };
  const int64_t yNeed = planeMin(yStride, yPixSafe, w, h);
  const int64_t uNeed = planeMin(uStride, uPixSafe, uvW, uvH);
  const int64_t vNeed =
      (v != nullptr && vStride > 0) ? planeMin(vStride, vPixSafe, uvW, uvH)
                                    : 0;
  if (yLen < yNeed || uLen < uNeed || (vNeed > 0 && vLen < vNeed)) {
    VIDEO_LOGW(
        "video.decode amc plane short w=%d h=%d yLen=%d yNeed=%lld uLen=%d "
        "uNeed=%lld vLen=%d vNeed=%lld yStride=%d uStride=%d yPix=%d uPix=%d "
        "vPix=%d",
        w, h, yLen, static_cast<long long>(yNeed), uLen,
        static_cast<long long>(uNeed), vLen, static_cast<long long>(vNeed),
        yStride, uStride, yPixSafe, uPixSafe, vPixSafe);
    return Status::Fail(kErrDecodeFailed, "amc plane size");
  }
  if (!loggedUvMinlen_ && uPixSafe >= 2 &&
      uLen < static_cast<int64_t>(uStride) * std::max(0, uvH - 1) +
                 static_cast<int64_t>(uvW) * uPixSafe) {
    loggedUvMinlen_ = true;
    VIDEO_LOGI(
        "video.decode amc uv-minlen w=%d h=%d uLen=%d uNeed=%lld uPix=%d "
        "vLen=%d vPix=%d",
        w, h, uLen, static_cast<long long>(uNeed), uPixSafe, vLen, vPixSafe);
  }
  const int dstYStride = AlignUp(w);
  const int dstUvStride = AlignUp(w);
  const size_t nvBytes =
      static_cast<size_t>(dstYStride) * h +
      static_cast<size_t>(dstUvStride) * ((h + 1) / 2);
  auto st = out->storage.Allocate(nvBytes);
  if (!st.ok) {
    return st;
  }
  uint8_t* dstY = out->storage.data();
  uint8_t* dstUv = dstY + static_cast<size_t>(dstYStride) * h;
  const bool nv12 = uPixSafe == 2 && v != nullptr && v == u + 1 &&
                    uStride == vStride;
  const bool nv21 = uPixSafe == 2 && v != nullptr && v == u - 1 &&
                    uStride == vStride;
  const bool i420 = uPixSafe == 1 && v != nullptr && vStride > 0;
  const char* path = "android420";
  if (nv12) {
    path = "nv12";
    libyuv::NV12Copy(y, yStride, u, uStride, dstY, dstYStride, dstUv,
                     dstUvStride, w, h);
  } else if (nv21) {
    path = "nv21";
    libyuv::NV21ToNV12(y, yStride, v, vStride, dstY, dstYStride, dstUv,
                       dstUvStride, w, h);
  } else if (i420) {
    path = "i420";
    libyuv::I420ToNV12(y, yStride, u, uStride, v, vStride, dstY, dstYStride,
                       dstUv, dstUvStride, w, h);
  } else {
    const int i420Y = AlignUp(w);
    const int i420U = AlignUp((w + 1) / 2);
    const size_t i420Bytes =
        static_cast<size_t>(i420Y) * h +
        static_cast<size_t>(i420U) * ((h + 1) / 2) * 2;
    std::vector<uint8_t> i420Buf(i420Bytes);
    uint8_t* iy = i420Buf.data();
    uint8_t* iu = iy + static_cast<size_t>(i420Y) * h;
    uint8_t* iv = iu + static_cast<size_t>(i420U) * ((h + 1) / 2);
    libyuv::Android420ToI420(y, yStride, u, uStride, v, vStride, uPix, iy,
                             i420Y, iu, i420U, iv, i420U, w, h);
    libyuv::I420ToNV12(iy, i420Y, iu, i420U, iv, i420U, dstY, dstYStride,
                       dstUv, dstUvStride, w, h);
  }
  if (!loggedCopyPath_) {
    loggedCopyPath_ = true;
    VIDEO_LOGI("video.decode amc copy-path=%s w=%d h=%d uPix=%d", path, w, h,
               uPixSafe);
  }
  out->view.y.data = dstY;
  out->view.y.stride = dstYStride;
  out->view.uv.data = dstUv;
  out->view.uv.stride = dstUvStride;
  out->view.width = w;
  out->view.height = h;
  out->ptsUs = ptsUs;
  return Status::Ok();
}

void AMediaCodecDecoder::DiscardImages() {
  if (reader_ == nullptr) {
    return;
  }
  for (;;) {
    AImage* image = nullptr;
    const media_status_t acq = AImageReader_acquireNextImage(reader_, &image);
    if (acq != AMEDIA_OK || image == nullptr) {
      break;
    }
    AImage_delete(image);
  }
}

void AMediaCodecDecoder::Close() {
  imageGen_.fetch_add(1);
  if (reader_) {
    DiscardImages();
  }
  if (codec_) {
    AMediaCodec_stop(codec_);
    AMediaCodec_delete(codec_);
    codec_ = nullptr;
  }
  DiscardImages();
  if (reader_) {
    AImageReader_delete(reader_);
    reader_ = nullptr;
    window_ = nullptr;
  }
  {
    std::lock_guard<std::mutex> lock(outMu_);
    pendingPtsUs_.clear();
    out_.clear();
  }
  queuedSinceStart_ = false;
  sawEos_ = false;
  configured_ = false;
  loggedUvMinlen_ = false;
  loggedCopyPath_ = false;
}

}  // namespace video
}  // namespace sherpa_onnx

#endif
