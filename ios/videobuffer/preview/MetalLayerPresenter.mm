#import "MetalLayerPresenter.h"

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>
#if TARGET_OS_IPHONE
#import <UIKit/UIKit.h>
#endif

#include <atomic>
#include <cmath>

#include "../compose/MetalGpuDevice.h"
#include "preview/PreviewDynamicRange.h"

/** The display link's target: forwards each vsync into the grid. */
@interface SherpaVsyncLinkTarget : NSObject {
 @public
  std::shared_ptr<sherpa_onnx::video::preview::VsyncGrid> grid;
}
- (void)tick:(CADisplayLink *)link;
@end

@implementation SherpaVsyncLinkTarget
- (void)tick:(CADisplayLink *)link {
  if (!grid) return;
  // `timestamp` is the vsync just shown, in CACurrentMediaTime (host time).
  grid->OnVsync(static_cast<int64_t>(link.timestamp * 1e9),
                static_cast<int64_t>(link.duration * 1e9));
}
@end

namespace sherpa_onnx {
namespace video {
namespace preview {

namespace {

/**
 * A `CADisplayLink` on a run loop of its own thread, so the vsync never waits
 * for the main thread and stopping it never needs the main thread (the view
 * closes the preview from there).
 */
class DisplayLinkThread {
 public:
  static constexpr float kVsyncSampleHz = 10;

  explicit DisplayLinkThread(std::shared_ptr<VsyncGrid> grid) {
    target_ = [SherpaVsyncLinkTarget new];
    target_->grid = std::move(grid);
    done_ = dispatch_semaphore_create(0);
    started_ = dispatch_semaphore_create(0);
    SherpaVsyncLinkTarget *target = target_;
    std::atomic<bool> *stop = &stop_;
    __block CFRunLoopRef *loopOut = &loop_;
    dispatch_semaphore_t started = started_;
    dispatch_semaphore_t done = done_;
    thread_ = [[NSThread alloc] initWithBlock:^{
      CADisplayLink *link = [CADisplayLink displayLinkWithTarget:target selector:@selector(tick:)];
      // The grid needs the vsync phase and the refresh period, not every
      // vsync: a few ticks a second keep it (the period is the display's,
      // `duration`), and the thread no longer wakes 60-120 times a second.
      if (@available(iOS 15.0, macOS 14.0, *)) {
        link.preferredFrameRateRange = CAFrameRateRangeMake(kVsyncSampleHz, kVsyncSampleHz, kVsyncSampleHz);
      } else {
        link.preferredFramesPerSecond = static_cast<NSInteger>(kVsyncSampleHz);
      }
      [link addToRunLoop:[NSRunLoop currentRunLoop] forMode:NSRunLoopCommonModes];
      *loopOut = CFRunLoopGetCurrent();
      CFRetain(*loopOut);
      dispatch_semaphore_signal(started);
      while (!stop->load()) {
        @autoreleasepool {
          [[NSRunLoop currentRunLoop] runMode:NSDefaultRunLoopMode
                                   beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.1]];
        }
      }
      [link invalidate];
      dispatch_semaphore_signal(done);
    }];
    thread_.name = @"sherpa.preview.vsync";
    [thread_ start];
    dispatch_semaphore_wait(started_, dispatch_time(DISPATCH_TIME_NOW, 2 * NSEC_PER_SEC));
  }
  ~DisplayLinkThread() {
    stop_.store(true);
    if (loop_ != nullptr) {
      CFRunLoopWakeUp(loop_);
    }
    dispatch_semaphore_wait(done_, dispatch_time(DISPATCH_TIME_NOW, 2 * NSEC_PER_SEC));
    if (loop_ != nullptr) CFRelease(loop_);
  }

 private:
  SherpaVsyncLinkTarget *target_ = nil;
  NSThread *thread_ = nil;
  std::atomic<bool> stop_{false};
  CFRunLoopRef loop_ = nullptr;
  dispatch_semaphore_t started_;
  dispatch_semaphore_t done_;
};

class MetalLayerPresenter final : public PreviewPresenter {
 public:
  MetalLayerPresenter(compose::GpuDevice *device, CAMetalLayer *layer,
                      std::shared_ptr<VsyncGrid> vsync)
      : device_(device), layer_(layer) {
    if (vsync) link_ = std::make_unique<DisplayLinkThread>(std::move(vsync));
#if TARGET_OS_IPHONE
    auto active = active_;
    NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
    resign_ = [nc addObserverForName:UIApplicationWillResignActiveNotification
                              object:nil
                               queue:nil
                          usingBlock:^(NSNotification *) { active->store(false); }];
    become_ = [nc addObserverForName:UIApplicationDidBecomeActiveNotification
                              object:nil
                               queue:nil
                          usingBlock:^(NSNotification *) { active->store(true); }];
#endif
  }
  ~MetalLayerPresenter() override { Close(); }

  Result<compose::TargetTexture> BeginFrame(int contentWidth, int contentHeight) override {
    // The render thread has no pool: the drawable's temporaries are drained per
    // frame (`drawable_` keeps the drawable itself).
    @autoreleasepool {
      return BeginFramePooled(contentWidth, contentHeight);
    }
  }

  Result<compose::TargetTexture> BeginFramePooled(int contentWidth, int contentHeight) {
    Result<compose::TargetTexture> r;
    if (layer_ == nil) {
      r.status = Status::Fail(kErrPreviewRenderFailed, "the layer is gone");
      return r;
    }
    if (!active_->load()) {
      // Metal does not run in the background; the frame is dropped.
      r.status = Status::Fail(kErrTryAgain, "app not active");
      return r;
    }
    // The drawable holds the picture at its aspect, no larger than the layer
    // shows it; the layer's contentsGravity fits it into the view. Shown
    // "aspect fill", the picture is as large as the layer's longer side needs
    // (fitting it inside the layer made the drawable smaller than the view
    // shows it, and the layer then scaled a blurred, aliased picture up).
    const CGSize b = layer_.bounds.size;
    const CGFloat scale = layer_.contentsScale > 0 ? layer_.contentsScale : 1;
    double w = contentWidth > 0 ? contentWidth : b.width * scale;
    double h = contentHeight > 0 ? contentHeight : b.height * scale;
    const double maxW = b.width * scale;
    const double maxH = b.height * scale;
    if (maxW >= 1 && maxH >= 1 && w > 0 && h > 0) {
      NSString *gravity = layer_.contentsGravity;
      double fw = std::min(maxW / w, maxH / h);
      double fh = fw;
      if ([gravity isEqualToString:kCAGravityResizeAspectFill]) {
        fw = fh = std::max(maxW / w, maxH / h);
      } else if ([gravity isEqualToString:kCAGravityResize]) {
        fw = maxW / w;
        fh = maxH / h;
      }
      w = std::max(1.0, std::round(w * std::min(1.0, fw)));
      h = std::max(1.0, std::round(h * std::min(1.0, fh)));
    }
    if (w < 1 || h < 1) {
      r.status = Status::Fail(kErrTryAgain, "layer has no size yet");
      return r;
    }
    const CGSize want = CGSizeMake(w, h);
    if (!CGSizeEqualToSize(layer_.drawableSize, want)) {
      layer_.drawableSize = want;
    }
    id<CAMetalDrawable> drawable = [layer_ nextDrawable];
    if (drawable == nil) {
      r.status = Status::Fail(kErrTryAgain, "no drawable");
      return r;
    }
    // The layer's format follows the picture's dynamic range (set on the main
    // thread, so a frame may still get the previous one): the drawable's own.
    const compose::TextureFormat format = drawable.texture.pixelFormat == MTLPixelFormatBGRA8Unorm
                                              ? compose::TextureFormat::Bgra8
                                              : compose::TextureFormat::Rgba16F;
    auto t = compose::MetalImportDrawable(device_, (__bridge void *)drawable.texture, format);
    if (!t.ok()) {
      r.status = Status::Fail(kErrPreviewRenderFailed, t.status.errorMessage);
      return r;
    }
    drawable_ = drawable;
    current_ = t.value;
    compose::TargetTexture tt;
    tt.texture = current_.texture;
    tt.target = current_.target;
    tt.width = current_.width;
    tt.height = current_.height;
    tt.format = format;
    r.value = tt;
    return r;
  }

  Status SubmitAndPresent(int64_t presentAtNs, compose::FenceValue *fence) override {
    @autoreleasepool {
      return SubmitAndPresentPooled(presentAtNs, fence);
    }
  }

  Status SubmitAndPresentPooled(int64_t presentAtNs, compose::FenceValue *fence) {
    if (drawable_ == nil) return Status::Fail(kErrComposeInternal, "no frame begun");
    // Host time: the clock of CACurrentMediaTime and of the player's now.
    const double at = presentAtNs > 0 ? static_cast<double>(presentAtNs) / 1e9 : 0;
    Status st = compose::MetalPresentWithNextSubmit(device_, (__bridge void *)drawable_, at);
    if (!st.ok) return st;
    auto f = device_->Submit();
    // The command buffer keeps the drawable's texture until it ran.
    device_->ReleaseRenderTarget(current_.target);
    device_->ReleaseTexture(current_.texture);
    current_ = compose::MetalDrawableTarget();
    drawable_ = nil;
    if (!f.ok()) return f.status;
    *fence = f.value;
    return Status::Ok();
  }

  // `presentDrawable:atTime:` shows the drawable at its time.
  bool PresentsAtTime() const override { return true; }

  void Close() override {
    link_.reset();
#if TARGET_OS_IPHONE
    if (resign_ != nil) [[NSNotificationCenter defaultCenter] removeObserver:resign_];
    if (become_ != nil) [[NSNotificationCenter defaultCenter] removeObserver:become_];
    resign_ = nil;
    become_ = nil;
#endif
    if (current_.target != 0) {
      device_->ReleaseRenderTarget(current_.target);
      device_->ReleaseTexture(current_.texture);
      current_ = compose::MetalDrawableTarget();
    }
    drawable_ = nil;
    layer_ = nil;
  }

 private:
  compose::GpuDevice *device_ = nullptr;
  CAMetalLayer *layer_ = nil;
  id<CAMetalDrawable> drawable_ = nil;
  compose::MetalDrawableTarget current_;
  std::unique_ptr<DisplayLinkThread> link_;
  std::shared_ptr<std::atomic<bool>> active_ = std::make_shared<std::atomic<bool>>(true);
  id resign_ = nil;
  id become_ = nil;
};

}  // namespace

namespace {
std::atomic<double> gEdrHeadroom{1.0};
}  // namespace

void RecordPreviewEdrHeadroom(double headroom) { gEdrHeadroom.store(headroom); }

void RegisterApplePreviewHdrCaps() {
  SetPreviewHdrCapsProvider([] {
    PreviewHdrCaps c;
    const double headroom = gEdrHeadroom.load();
    if (@available(iOS 16.0, macOS 10.15, *)) {
      c.displayHdr = headroom > 1.0;
      c.hlgSurface = c.pqSurface = true;
      if (!c.displayHdr) c.why = "the screen has no EDR headroom (potentialEDRHeadroom 1)";
    } else {
      c.why = "an EDR preview needs iOS 16";
    }
    return c;
  });
}

void ConfigureMetalLayerDynamicRange(void *layer, int surfaceTransfer) {
  CAMetalLayer *ml = (__bridge CAMetalLayer *)layer;
  if (ml == nil) return;
  const bool hdr = surfaceTransfer == 18 || surfaceTransfer == 16;
  dispatch_block_t apply = ^{
    // An SDR picture is 8-bit from the canvas on: an 8-bit layer shows it
    // exactly and costs the compositor half the bytes of a half-float one.
    ml.pixelFormat = hdr ? MTLPixelFormatRGBA16Float : MTLPixelFormatBGRA8Unorm;
    if (@available(iOS 16.0, macOS 10.15, *)) {
      ml.wantsExtendedDynamicRangeContent = hdr ? YES : NO;
    }
    CGColorSpaceRef cs = nullptr;
    if (hdr) {
      cs = CGColorSpaceCreateWithName(surfaceTransfer == 18 ? kCGColorSpaceITUR_2100_HLG
                                                            : kCGColorSpaceITUR_2100_PQ);
    }
    ml.colorspace = cs;  // null: the layer's default (SDR)
    if (cs != nullptr) CGColorSpaceRelease(cs);
  };
  if ([NSThread isMainThread]) {
    apply();
  } else {
    dispatch_async(dispatch_get_main_queue(), apply);
  }
}

Result<std::unique_ptr<PreviewPresenter>> CreateMetalLayerPresenter(
    compose::GpuDevice *device, void *layer, std::shared_ptr<VsyncGrid> vsync,
    int surfaceTransfer) {
  Result<std::unique_ptr<PreviewPresenter>> r;
  CAMetalLayer *ml = (__bridge CAMetalLayer *)layer;
  if (device == nullptr || ml == nil) {
    r.status = Status::Fail(kErrPreviewRenderFailed, "compositor preview needs a Metal layer");
    return r;
  }
  if (ml.pixelFormat != MTLPixelFormatRGBA16Float && ml.pixelFormat != MTLPixelFormatBGRA8Unorm) {
    r.status = Status::Fail(kErrPreviewRenderFailed,
                            "the preview layer must be RGBA16Float or BGRA8Unorm");
    return r;
  }
  ConfigureMetalLayerDynamicRange(layer, surfaceTransfer);
  r.value = std::make_unique<MetalLayerPresenter>(device, ml, std::move(vsync));
  return r;
}

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx
