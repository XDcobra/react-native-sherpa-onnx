#pragma once

#ifdef __ANDROID__

#include <android/looper.h>
#include <android/native_window.h>

#include <atomic>
#include <memory>
#include <thread>

#include "compose/GpuDevice.h"
#include "preview/CompositorRenderer.h"
#include "preview/VsyncGrid.h"

namespace sherpa_onnx {
namespace video {
namespace preview {

/**
 * The display's vsync on Android (G6): a looper thread of its own that posts
 * `AChoreographer` frame callbacks and writes each vsync's timestamp
 * (CLOCK_MONOTONIC, the clock of `eglPresentationTimeANDROID`) and the period
 * into a `VsyncGrid`. `postFrameCallback64` on API 29+, `postFrameCallback`
 * below (its `long` timestamp is completed from the current time where `long`
 * is 32 bits).
 */
class ChoreographerVsync {
 public:
  explicit ChoreographerVsync(std::shared_ptr<VsyncGrid> grid);
  ~ChoreographerVsync();
  ChoreographerVsync(const ChoreographerVsync&) = delete;
  ChoreographerVsync& operator=(const ChoreographerVsync&) = delete;

  /** Vsyncs seen (diagnostics). */
  int64_t count() const { return count_.load(); }

 private:
  void Run();
  void Post();
  void OnFrame(int64_t frameTimeNs);

  /**
   * The grid needs the phase and the period, not every vsync: a few
   * consecutive callbacks (the period is tracked across them), then a pause.
   * The period is stable, so the grid extrapolates across the pause.
   */
  static constexpr int kBurstFrames = 4;
  static constexpr int64_t kPauseNs = 1'000'000'000LL;
  int burst_ = 0;
  int64_t nextBurstNs_ = 0;
  bool posted_ = false;
  std::shared_ptr<VsyncGrid> grid_;
  std::thread thread_;
  std::atomic<bool> stop_{false};
  std::atomic<ALooper*> looper_{nullptr};
  void* choreographer_ = nullptr;
  int64_t lastNs_ = 0;
  std::atomic<int64_t> count_{0};
};

/**
 * The compositor preview's output into the view's window (SurfaceView or
 * TextureView): an EGL window surface on the GLES device's context
 * (`GlesGpuDevice::CreateWindowTarget`), sized from the surface every frame,
 * presented with `eglPresentationTimeANDROID` and `eglSwapBuffers`
 * (`PresentWindow`). `Close` destroys the EGL surface, so the window's GL
 * producer disconnects before another one (a MediaCodec decoder of the platform
 * renderer, the next compositor) connects.
 */
class EglPreviewPresenter final : public PreviewPresenter {
 public:
  /** `device` must be the `GlesGpuDevice` of the export platform (window format RGBA8888). */
  static Result<std::unique_ptr<PreviewPresenter>> Create(compose::GpuDevice* device,
                                                          ANativeWindow* window,
                                                          std::shared_ptr<VsyncGrid> vsync);
  ~EglPreviewPresenter() override;

  Result<compose::TargetTexture> BeginFrame(int contentWidth, int contentHeight) override;
  Status SubmitAndPresent(int64_t presentAtNs, compose::FenceValue* fence) override;
  void Close() override;

 private:
  EglPreviewPresenter() = default;

  compose::GpuDevice* device_ = nullptr;
  ANativeWindow* window_ = nullptr;
  uint32_t target_ = 0;
  int width_ = 0;
  int height_ = 0;
  std::unique_ptr<ChoreographerVsync> vsync_;
};

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx

#endif  // __ANDROID__
