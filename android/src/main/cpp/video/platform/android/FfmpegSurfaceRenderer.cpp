#ifdef __ANDROID__

#include "platform/android/FfmpegSurfaceRenderer.h"

#include "VideoLog.h"
#include "decode/FfmpegVideoDecoder.h"
#include "preview/FrameScheduler.h"

#include "libyuv/convert_argb.h"
#include "libyuv/planar_functions.h"
#include "libyuv/rotate_argb.h"

#include <algorithm>
#include <cstring>

namespace sherpa_onnx {
namespace video {
namespace preview {

namespace {

// NV12 through the NV21 entry point with the VU constants, as ColorConvert
// does: the RGBA byte order WINDOW_FORMAT_RGBA_8888 wants (R, G, B, A).
const libyuv::YuvConstants* VuConstants(ColorMatrix matrix, ColorRange range) {
  switch (matrix) {
    case ColorMatrix::Bt709:
      return range == ColorRange::Full ? &libyuv::kYvuF709Constants
                                       : &libyuv::kYvuH709Constants;
    case ColorMatrix::Bt2020:
      return range == ColorRange::Full ? &libyuv::kYvuV2020Constants
                                       : &libyuv::kYvu2020Constants;
    case ColorMatrix::Bt601:
    default:
      return range == ColorRange::Full ? &libyuv::kYvuJPEGConstants
                                       : &libyuv::kYvuI601Constants;
  }
}

}  // namespace

FfmpegSurfaceRenderer::FfmpegSurfaceRenderer() = default;

FfmpegSurfaceRenderer::~FfmpegSurfaceRenderer() { Close(); }

void FfmpegSurfaceRenderer::SetWindow(ANativeWindow* window) {
  std::lock_guard<std::mutex> lock(mu_);
  window_ = window;
}

void FfmpegSurfaceRenderer::SetRefreshHz(double hz) {
  if (hz <= 1.0) hz = 60.0;
  vsyncNs_.store(static_cast<int64_t>(1e9 / hz));
}

Status FfmpegSurfaceRenderer::Configure(const VideoTrackInfo& track) {
  std::lock_guard<std::mutex> lock(mu_);
#ifdef HAVE_FFMPEG
  if (window_ == nullptr) {
    return Status::Fail(kErrPreviewRenderFailed, "no surface");
  }
  decoder_.reset();
  ready_.clear();
  displayByPts_.clear();
  track_ = track;
  firstShown_ = false;
  eosQueued_ = false;
  eosFired_ = false;
  failedReported_ = false;
  geometryW_ = geometryH_ = 0;
  auto dec = std::make_unique<FfmpegVideoDecoder>();
  auto st = dec->Configure(track);
  if (!st.ok) return st;
  decoder_ = std::move(dec);
  VIDEO_LOGI("video.preview ffmpeg surface %dx%d bitDepth=%d", track.codedWidth,
             track.codedHeight, track.bitDepth);
  return Status::Ok();
#else
  (void)track;
  return Status::Fail(kErrSwDecoderDisabled, "FFmpeg is not built in");
#endif
}

void FfmpegSurfaceRenderer::PullDecoded() {
  if (!decoder_) return;
  DecodedRawFrame f;
  while (decoder_->Receive(&f)) {
    ready_.push_back(std::move(f));
    f = DecodedRawFrame();
  }
}

Status FfmpegSurfaceRenderer::Submit(const EncodedPacket& pkt, bool displayFlag,
                                     uint64_t gen) {
  std::function<void(Status)> failCb;
  Status fail = Status::Ok();
  {
    std::lock_guard<std::mutex> lock(mu_);
    gen_ = gen;
    if (!decoder_) {
      return Status::Fail(kErrDecoderUnavailable, "ffmpeg renderer closed");
    }
    // The packets are in sample format (avcC / hvcC) with the config as
    // extradata, which is what the FFmpeg decoder takes.
    displayByPts_[pkt.ptsUs] = displayFlag;
    auto st = decoder_->Submit(pkt);
    if (!st.ok) {
      if (!failedReported_) {
        failedReported_ = true;
        fail = st;
        failCb = onFailed;
      }
    } else {
      PullDecoded();
    }
  }
  if (failCb) failCb(fail);
  return Status::Ok();
}

bool FfmpegSurfaceRenderer::ReadyForMore() const {
  std::lock_guard<std::mutex> lock(mu_);
  return decoder_ != nullptr && ready_.size() < 3 && !eosQueued_;
}

void FfmpegSurfaceRenderer::SetPrerollUntil(int64_t tUs) {
  std::lock_guard<std::mutex> lock(mu_);
  prerollUntilUs_ = tUs;
}

void FfmpegSurfaceRenderer::Flush(uint64_t gen) {
  std::lock_guard<std::mutex> lock(mu_);
  gen_ = gen;
  firstShown_ = false;
  displayByPts_.clear();
  prerollUntilUs_ = 0;
  eosQueued_ = false;
  eosFired_ = false;
  ready_.clear();
  if (decoder_) decoder_->Flush();
}

void FfmpegSurfaceRenderer::SignalEos(uint64_t gen) {
  std::lock_guard<std::mutex> lock(mu_);
  gen_ = gen;
  if (!decoder_ || eosQueued_) return;
  decoder_->SignalEnd();
  PullDecoded();
  eosQueued_ = true;
}

Status FfmpegSurfaceRenderer::Render(const DecodedRawFrame& frame) {
  const Nv12View& v = frame.view;
  if (window_ == nullptr || v.width <= 0 || v.height <= 0) {
    return Status::Fail(kErrPreviewRenderFailed, "no surface");
  }
  const int w = v.width;
  const int h = v.height;
  rgba_.resize(static_cast<size_t>(w) * h * 4);
  const int stride = w * 4;
  const ColorMatrix matrix = track_.matrix;
  if (libyuv::NV21ToARGBMatrix(v.y.data, v.y.stride, v.uv.data, v.uv.stride,
                               rgba_.data(), stride,
                               VuConstants(matrix, track_.range), w, h) != 0) {
    return Status::Fail(kErrPreviewRenderFailed, "NV12 to RGBA");
  }
  const uint8_t* src = rgba_.data();
  int srcStride = stride;
  int rw = w;
  int rh = h;
  const int rot = ((track_.transform.rotationDegrees % 360) + 360) % 360;
  if (rot != 0) {
    libyuv::RotationMode mode = libyuv::kRotate90;
    if (rot == 180) mode = libyuv::kRotate180;
    if (rot == 270) mode = libyuv::kRotate270;
    if (rot == 90 || rot == 270) std::swap(rw, rh);
    rotated_.resize(static_cast<size_t>(rw) * rh * 4);
    if (libyuv::ARGBRotate(src, srcStride, rotated_.data(), rw * 4, w, h,
                           mode) != 0) {
      return Status::Fail(kErrPreviewRenderFailed, "rotate");
    }
    src = rotated_.data();
    srcStride = rw * 4;
  }
  if (geometryW_ != rw || geometryH_ != rh) {
    if (ANativeWindow_setBuffersGeometry(window_, rw, rh,
                                         WINDOW_FORMAT_RGBA_8888) != 0) {
      return Status::Fail(kErrPreviewRenderFailed, "surface geometry");
    }
    geometryW_ = rw;
    geometryH_ = rh;
  }
  ANativeWindow_Buffer buf;
  if (ANativeWindow_lock(window_, &buf, nullptr) != 0 || buf.bits == nullptr) {
    return Status::Fail(kErrPreviewRenderFailed, "surface lock");
  }
  const int cw = std::min(rw, buf.width);
  const int ch = std::min(rh, buf.height);
  uint8_t* dst = static_cast<uint8_t*>(buf.bits);
  const int dstStride = buf.stride * 4;
  if (track_.transform.mirrorHorizontal) {
    libyuv::ARGBMirror(src, srcStride, dst, dstStride, cw, ch);
  } else {
    libyuv::ARGBCopy(src, srcStride, dst, dstStride, cw, ch);
  }
  ANativeWindow_unlockAndPost(window_);
  return Status::Ok();
}

void FfmpegSurfaceRenderer::Drain(int64_t clockUs, int64_t nowNs,
                                  int64_t vsyncNs) {
  std::function<void(uint64_t, int64_t)> firstCb;
  std::function<void(uint64_t, int64_t)> frameCb;
  std::function<void(uint64_t)> eosCb;
  std::function<void(Status)> failCb;
  Status fail = Status::Ok();
  uint64_t cbGen = 0;
  int64_t cbPts = 0;
  bool fireFirst = false;
  bool fireFrame = false;
  bool fireEos = false;
  bool fireFail = false;
  {
    std::lock_guard<std::mutex> lock(mu_);
    if (!decoder_) return;
    const int64_t vs = vsyncNs > 0 ? vsyncNs : vsyncNs_.load();
    if (ready_.empty()) {
      if (eosQueued_ && !eosFired_) {
        eosFired_ = true;
        fireEos = true;
        cbGen = gen_;
        eosCb = onEos;
      }
    } else {
      const DecodedRawFrame& f = ready_.front();
      FrameScheduleResult d;
      if (!firstShown_) {
        // Seeking freezes the clock; the first frame must not wait for it.
        d.decision = FrameDecision::Release;
        d.releaseAtNs = nowNs;
      } else {
        d = FrameScheduler::Decide(f.ptsUs, clockUs, nowNs, vs, 33333);
      }
      if (d.decision == FrameDecision::Wait) return;
      bool display = true;
      auto it = displayByPts_.find(f.ptsUs);
      if (it != displayByPts_.end()) {
        display = it->second;
        displayByPts_.erase(it);
      } else if (prerollUntilUs_ > 0 && f.ptsUs < prerollUntilUs_) {
        display = false;
      }
      if (d.decision == FrameDecision::Drop || !display) {
        ++stats_.dropped;
      } else {
        auto st = Render(f);
        if (!st.ok) {
          if (!failedReported_) {
            failedReported_ = true;
            fireFail = true;
            fail = st;
            failCb = onFailed;
          }
        } else {
          ++stats_.rendered;
          if (!firstShown_) {
            firstShown_ = true;
            fireFirst = true;
            cbGen = gen_;
            cbPts = f.ptsUs;
            firstCb = onFirstFrameShown;
          }
          fireFrame = true;
          frameCb = onFrameShown;
          stats_.avOffsetMsMean =
              stats_.avOffsetMsMean * 0.9 + (f.ptsUs - clockUs) / 10000.0;
        }
      }
      ready_.pop_front();
    }
  }
  if (fireFail && failCb) failCb(fail);
  if (fireEos && eosCb) eosCb(cbGen);
  if (fireFirst && firstCb) firstCb(cbGen, cbPts);
  if (fireFrame && frameCb) frameCb(cbGen, cbPts);
}

VideoRenderStats FfmpegSurfaceRenderer::stats() const {
  std::lock_guard<std::mutex> lock(mu_);
  return stats_;
}

void FfmpegSurfaceRenderer::Close() {
  std::lock_guard<std::mutex> lock(mu_);
  ready_.clear();
  if (decoder_) {
    decoder_->Close();
    decoder_.reset();
  }
}

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx

#endif
