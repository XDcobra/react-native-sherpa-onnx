#ifdef __ANDROID__

#include "platform/android/MediaCodecSurfaceRenderer.h"

#include "VideoLog.h"
#include "platform/android/AMediaCodecDecoder.h"
#include "platform/android/AsyncMediaCodec.h"

#include <media/NdkMediaCodec.h>
#include <media/NdkMediaFormat.h>

#include <cstring>
#include <memory>

namespace sherpa_onnx {
namespace video {
namespace preview {

namespace {

/**
 * `SurfaceCodecPort` over an AMediaCodec decoder bound to a surface. With a
 * callback queue (API 28+) the codec runs in asynchronous mode: free input
 * slots and decoded buffers come from its callbacks, so a pump round that
 * finds nothing costs no round trip to the codec's thread.
 */
class AMediaCodecPort : public SurfaceCodecPort {
 public:
  AMediaCodecPort(AMediaCodec* codec, std::string name,
                  std::unique_ptr<CodecCallbackQueue> callbacks)
      : codec_(codec), name_(std::move(name)), callbacks_(std::move(callbacks)) {}

  ~AMediaCodecPort() override {
    if (codec_) {
      AMediaCodec_stop(codec_);
      AMediaCodec_delete(codec_);
    }
  }

  const char* name() const override { return name_.c_str(); }

  ssize_t DequeueInput(int64_t timeoutUs) override {
    if (callbacks_) return callbacks_->TakeInput(timeoutUs);
    return AMediaCodec_dequeueInputBuffer(codec_, timeoutUs);
  }

  size_t InputCapacity(ssize_t slot) override {
    size_t cap = 0;
    if (AMediaCodec_getInputBuffer(codec_, static_cast<size_t>(slot), &cap) ==
        nullptr) {
      return 0;
    }
    return cap;
  }

  bool QueueInput(ssize_t slot, const uint8_t* data, size_t size,
                  int64_t ptsUs, uint32_t flags) override {
    size_t cap = 0;
    uint8_t* buf =
        AMediaCodec_getInputBuffer(codec_, static_cast<size_t>(slot), &cap);
    if (buf == nullptr || cap < size) return false;
    if (size > 0) std::memcpy(buf, data, size);
    if (callbacks_) callbacks_->NoteQueued();
    AMediaCodec_queueInputBuffer(codec_, static_cast<size_t>(slot), 0, size,
                                 static_cast<uint64_t>(ptsUs), flags);
    return true;
  }

  uint8_t* InputBuffer(ssize_t slot, size_t* capacity) override {
    size_t cap = 0;
    uint8_t* buf =
        AMediaCodec_getInputBuffer(codec_, static_cast<size_t>(slot), &cap);
    if (capacity != nullptr) *capacity = buf != nullptr ? cap : 0;
    return buf;
  }

  bool QueueInputFilled(ssize_t slot, size_t size, int64_t ptsUs,
                        uint32_t flags) override {
    if (callbacks_) callbacks_->NoteQueued();
    return AMediaCodec_queueInputBuffer(codec_, static_cast<size_t>(slot), 0, size,
                                        static_cast<uint64_t>(ptsUs),
                                        flags) == AMEDIA_OK;
  }

  bool SetInputWake(std::function<void()> fn) override {
    if (!callbacks_) return false;
    callbacks_->SetInputListener(std::move(fn));
    return true;
  }

  void ReturnInput(ssize_t slot) override {
    if (callbacks_) callbacks_->NoteQueued();
    AMediaCodec_queueInputBuffer(codec_, static_cast<size_t>(slot), 0, 0, 0, 0);
  }

  OutKind DequeueOutput(int64_t timeoutUs, Output* out) override {
    if (callbacks_) {
      CodecCallbackQueue::Output o;
      switch (callbacks_->TakeOutput(timeoutUs, &o)) {
        case CodecCallbackQueue::Kind::Buffer:
          out->index = o.index;
          out->ptsUs = o.ptsUs;
          out->flags = o.flags;
          return OutKind::Buffer;
        case CodecCallbackQueue::Kind::FormatChanged:
          return OutKind::FormatChanged;
        default:
          return OutKind::TryAgain;
      }
    }
    AMediaCodecBufferInfo info;
    const ssize_t ix = AMediaCodec_dequeueOutputBuffer(codec_, &info, timeoutUs);
    if (ix == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED ||
        ix == AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) {
      return OutKind::FormatChanged;
    }
    if (ix < 0) return OutKind::TryAgain;
    out->index = ix;
    out->ptsUs = info.presentationTimeUs;
    out->flags = info.flags;
    return OutKind::Buffer;
  }

  void ReleaseOutput(ssize_t index, bool render, int64_t atNs) override {
    if (render) {
      AMediaCodec_releaseOutputBufferAtTime(codec_, static_cast<size_t>(index),
                                            atNs);
    } else {
      AMediaCodec_releaseOutputBuffer(codec_, static_cast<size_t>(index),
                                      false);
    }
  }

  void Flush() override {
    AMediaCodec_flush(codec_);
    if (callbacks_) {
      // Asynchronous mode: the indices announced before are invalid, and the
      // codec stays flushed until it is started again.
      callbacks_->Clear();
      AMediaCodec_start(codec_);
    }
  }

 private:
  AMediaCodec* codec_;
  std::string name_;
  // Declared after codec_ and destroyed after the destructor body deleted the
  // codec: no callback reaches it once it is gone.
  std::unique_ptr<CodecCallbackQueue> callbacks_;
};

}  // namespace

MediaCodecSurfaceRenderer::MediaCodecSurfaceRenderer() {
  // Runs with mu_ held (Configure / Submit / Flush), so it reads window_ and
  // allowedName_ directly.
  SetPortFactory([this](const VideoTrackInfo& track, Status* status)
                     -> std::unique_ptr<SurfaceCodecPort> {
    if (window_ == nullptr) {
      *status = Status::Fail(kErrPreviewRenderFailed, "no surface");
      return nullptr;
    }
    if (allowedName_.empty()) {
      *status = Status::Fail(kErrDecoderUnavailable, "no decoder can show this stream for the decode policy");
      return nullptr;
    }
    AMediaFormat* fmt = AMediaFormat_new();
    AMediaFormat_setString(fmt, AMEDIAFORMAT_KEY_MIME,
                           VideoCodecMime(track.codec));
    AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_WIDTH, track.codedWidth);
    AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_HEIGHT, track.codedHeight);
    if (track.transform.rotationDegrees != 0) {
      AMediaFormat_setInt32(fmt, "rotation-degrees",
                            track.transform.rotationDegrees);
    }
    AMediaCodecDecoder::ApplyCsd(fmt, track.codec, track.codecConfig);
    AMediaCodec* codec = AMediaCodec_createCodecByName(allowedName_.c_str());
    if (codec == nullptr) {
      AMediaFormat_delete(fmt);
      *status = Status::Fail(kErrDecoderUnavailable, allowedName_.c_str());
      return nullptr;
    }
    // Callback mode where the platform has it (API 28+), as before configure.
    auto callbacks = std::make_unique<CodecCallbackQueue>();
    if (!InstallCodecCallbacks(codec, callbacks.get())) callbacks.reset();
    const media_status_t ms =
        AMediaCodec_configure(codec, fmt, window_, nullptr, 0);
    AMediaFormat_delete(fmt);
    if (ms != AMEDIA_OK) {
      AMediaCodec_delete(codec);
      *status = Status::Fail(kErrDecoderUnavailable, "configure surface");
      return nullptr;
    }
    AMediaCodec_start(codec);
    VIDEO_LOGI("video.preview amc surface %s %dx%d%s", allowedName_.c_str(),
               track.codedWidth, track.codedHeight, callbacks ? " async" : "");
    return std::make_unique<AMediaCodecPort>(codec, allowedName_, std::move(callbacks));
  });
}

MediaCodecSurfaceRenderer::~MediaCodecSurfaceRenderer() { Close(); }

void MediaCodecSurfaceRenderer::SetWindow(ANativeWindow* window) {
  std::lock_guard<std::mutex> lock(mu_);
  window_ = window;
}

void MediaCodecSurfaceRenderer::SetRefreshHz(double hz) {
  if (hz <= 1.0) hz = 60.0;
  vsyncNs_.store(static_cast<int64_t>(1e9 / hz));
}

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx

#endif
