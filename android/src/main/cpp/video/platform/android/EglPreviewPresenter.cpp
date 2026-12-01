#ifdef __ANDROID__

#include "platform/android/EglPreviewPresenter.h"

#include <algorithm>

#include <android/api-level.h>
#include <android/choreographer.h>
#include <time.h>

#include "VideoLog.h"
#include "platform/android/GlesGpuDevice.h"

namespace sherpa_onnx {
namespace video {
namespace preview {

namespace {

int64_t MonotonicNs() {
  struct timespec ts {};
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return static_cast<int64_t>(ts.tv_sec) * 1'000'000'000LL + ts.tv_nsec;
}

/**
 * A `long` frame time from `postFrameCallback` (API 24-28): on 32-bit ABIs it
 * holds only the low 32 bits of the nanoseconds. The vsync is at most a few
 * frames old, so the high bits are those of the current time.
 */
int64_t CompleteFrameTime(long frameTimeNanos) {
  if (sizeof(long) >= sizeof(int64_t)) return static_cast<int64_t>(frameTimeNanos);
  const int64_t now = MonotonicNs();
  const int64_t low = static_cast<int64_t>(static_cast<uint32_t>(frameTimeNanos));
  int64_t t = (now & ~int64_t{0xFFFFFFFF}) | low;
  if (t > now) t -= int64_t{1} << 32;
  return t;
}

}  // namespace

ChoreographerVsync::ChoreographerVsync(std::shared_ptr<VsyncGrid> grid) : grid_(std::move(grid)) {
  thread_ = std::thread([this] { Run(); });
}

ChoreographerVsync::~ChoreographerVsync() {
  stop_.store(true);
  if (ALooper* l = looper_.load()) ALooper_wake(l);
  if (thread_.joinable()) thread_.join();
}

void ChoreographerVsync::OnFrame(int64_t frameTimeNs) {
  if (lastNs_ > 0 && grid_) {
    const int64_t d = frameTimeNs - lastNs_;
    const int64_t p = grid_->periodNs();
    // One vsync apart (a missed callback gives a multiple): track the period.
    if (d > 0 && (p <= 0 || (d > p / 2 && d < p * 3 / 2))) {
      grid_->OnVsync(frameTimeNs, p > 0 ? (p * 7 + d) / 8 : d);
    } else {
      grid_->OnVsync(frameTimeNs, 0);
    }
  } else if (grid_) {
    grid_->OnVsync(frameTimeNs, 0);
  }
  lastNs_ = frameTimeNs;
  ++count_;
  posted_ = false;
  if (++burst_ < kBurstFrames) {
    if (!stop_.load()) Post();
    return;
  }
  // Pause the callbacks; Run starts the next burst.
  burst_ = 0;
  nextBurstNs_ = MonotonicNs() + kPauseNs;
}

void ChoreographerVsync::Post() {
  auto* c = static_cast<AChoreographer*>(choreographer_);
  if (c == nullptr) return;
  posted_ = true;
  if (__builtin_available(android 29, *)) {
    AChoreographer_postFrameCallback64(
        c, [](int64_t t, void* self) { static_cast<ChoreographerVsync*>(self)->OnFrame(t); }, this);
  } else {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    AChoreographer_postFrameCallback(
        c,
        [](long t, void* self) {
          static_cast<ChoreographerVsync*>(self)->OnFrame(CompleteFrameTime(t));
        },
        this);
#pragma clang diagnostic pop
  }
}

void ChoreographerVsync::Run() {
  ALooper* looper = ALooper_prepare(0);
  ALooper_acquire(looper);
  looper_.store(looper);
  choreographer_ = AChoreographer_getInstance();
  if (choreographer_ == nullptr) {
    VIDEO_LOGW("video.preview compositor: no Choreographer on the vsync thread");
  }
  Post();
  while (!stop_.load()) {
    int timeoutMs = 100;
    if (!posted_) {
      const int64_t wait = nextBurstNs_ - MonotonicNs();
      if (wait <= 0) {
        Post();
      } else {
        timeoutMs = static_cast<int>(std::min<int64_t>(wait / 1'000'000 + 1, 100));
      }
    }
    ALooper_pollOnce(timeoutMs, nullptr, nullptr, nullptr);
  }
  // A callback still posted never runs: the looper goes with this thread.
  looper_.store(nullptr);
  ALooper_release(looper);
}

Result<std::unique_ptr<PreviewPresenter>> EglPreviewPresenter::Create(
    compose::GpuDevice* device, ANativeWindow* window, std::shared_ptr<VsyncGrid> vsync) {
  Result<std::unique_ptr<PreviewPresenter>> r;
  auto* gles = dynamic_cast<compose::GlesGpuDevice*>(device);
  if (gles == nullptr || window == nullptr) {
    r.status = Status::Fail(kErrPreviewRenderFailed, "compositor preview needs a GLES device and a window");
    return r;
  }
  auto t = gles->CreateWindowTarget(window, compose::TextureFormat::Rgba8);
  if (!t.ok()) {
    r.status = Status::Fail(kErrPreviewRenderFailed, t.status.errorMessage);
    return r;
  }
  std::unique_ptr<EglPreviewPresenter> p(new EglPreviewPresenter());
  p->device_ = device;
  p->window_ = window;
  ANativeWindow_acquire(window);
  p->target_ = t.value;
  if (vsync) p->vsync_ = std::make_unique<ChoreographerVsync>(std::move(vsync));
  r.value = std::move(p);
  return r;
}

EglPreviewPresenter::~EglPreviewPresenter() { Close(); }

Result<compose::TargetTexture> EglPreviewPresenter::BeginFrame(int contentWidth,
                                                               int contentHeight) {
  // The view lays the window out at the picture's aspect itself.
  (void)contentWidth;
  (void)contentHeight;
  Result<compose::TargetTexture> r;
  auto* gles = static_cast<compose::GlesGpuDevice*>(device_);
  if (target_ == 0) {
    r.status = Status::Fail(kErrPreviewRenderFailed, "the window is gone");
    return r;
  }
  // The view can resize (surfaceChanged): the surface's size, every frame.
  Status st = gles->RefreshWindowSize(target_, &width_, &height_);
  if (!st.ok) {
    r.status = st;
    return r;
  }
  compose::TargetTexture tt;
  tt.target = target_;
  tt.width = width_;
  tt.height = height_;
  tt.format = compose::TextureFormat::Rgba8;
  r.value = tt;
  return r;
}

Status EglPreviewPresenter::SubmitAndPresent(int64_t presentAtNs, compose::FenceValue* fence) {
  auto* gles = static_cast<compose::GlesGpuDevice*>(device_);
  auto f = gles->Submit();
  if (!f.ok()) return f.status;
  *fence = f.value;
  // A time in the past (or none) is shown at the next vsync.
  const int64_t now = MonotonicNs();
  Status st = gles->PresentWindow(target_, presentAtNs > now ? presentAtNs : now);
  if (!st.ok) return Status::Fail(kErrPreviewRenderFailed, st.errorMessage);
  return Status::Ok();
}

void EglPreviewPresenter::Close() {
  vsync_.reset();
  if (target_ != 0 && device_ != nullptr) {
    // Destroys the EGL window surface: the GL producer disconnects.
    device_->ReleaseRenderTarget(target_);
  }
  target_ = 0;
  if (window_ != nullptr) {
    ANativeWindow_release(window_);
    window_ = nullptr;
  }
}

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx

#endif  // __ANDROID__
