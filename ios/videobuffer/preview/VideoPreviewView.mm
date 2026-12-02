#import "VideoPreviewView.h"

#import <AVFoundation/AVFoundation.h>
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>

#include "DecodedSampleBufferRenderer.h"
#include "MetalLayerPresenter.h"
#include "SampleBufferAudioRenderer.h"
#include "SampleBufferVideoRenderer.h"
#include "VideoRegistry.h"
#include "codec/CodecTypes.h"
#include "decode/DecoderBackend.h"
#include "preview/CompositorRenderer.h"
#include "preview/DisplayLayerGeometry.h"
#include "preview/PreviewPlayer.h"

using sherpa_onnx::video::OpenDecoderForProvider;
using sherpa_onnx::video::Status;
using sherpa_onnx::video::VideoCodecName;
using sherpa_onnx::video::preview::CompositorOptions;
using sherpa_onnx::video::preview::CompositorRenderer;
using sherpa_onnx::video::preview::DecodedSampleBufferRenderer;
using sherpa_onnx::video::preview::IVideoRenderer;
using sherpa_onnx::video::preview::PreviewInput;
using sherpa_onnx::video::preview::PreviewInputKind;
using sherpa_onnx::video::preview::PreviewPlayer;
using sherpa_onnx::video::preview::PreviewRegistry;
using sherpa_onnx::video::preview::RendererMode;
using sherpa_onnx::video::preview::SampleBufferVideoRenderer;

namespace {

/**
 * The platform renderer (before G6) on the view's display layer: VideoToolbox
 * into AVSampleBufferDisplayLayer, or a software decoder's frames into it,
 * paced by the player's clock. The renderer is made for the buffer's track on
 * the decoder the player picks from its display plan (it holds that decoder's
 * slot in the codec arbiter; when every slot is taken the view waits for one).
 */
Status AttachPlatform(PreviewPlayer *p, void *displayLayer) {
  auto make = [displayLayer](const sherpa_onnx::codec::Provider *provider,
                             const sherpa_onnx::video::VideoTrackInfo &track,
                             sherpa_onnx::video::Status *st)
      -> std::unique_ptr<sherpa_onnx::video::preview::IVideoRenderer> {
    if (provider != nullptr && provider->tier == sherpa_onnx::codec::Tier::Software) {
      auto r = std::make_unique<DecodedSampleBufferRenderer>();
      r->SetLayer(displayLayer);
      auto dec = OpenDecoderForProvider(provider->name);
      if (dec) {
        r->SetDecoder(std::shared_ptr<sherpa_onnx::video::DecoderBackend>(std::move(dec)));
      }
      *st = r->Configure(track);
      if (!st->ok) return nullptr;
      return r;
    }
    // The system decoder (VideoToolbox hardware), also without a catalog row.
    auto r = std::make_unique<SampleBufferVideoRenderer>();
    r->SetLayer(displayLayer);
    // Without the stream's parameter sets there is no format description:
    // a renderer that cannot configure takes no packet.
    *st = r->Configure(track);
    if (!st->ok) return nullptr;
    return r;
  };
  // Pace the display layer by the player's clock: the synchronizer of the
  // audio renderer, or the standalone one of a preview without sound. The
  // clock holds it, so the layer keeps its timebase when the sound output
  // fails and the audio renderer goes away.
  if (auto *clock = dynamic_cast<sherpa_onnx::video::preview::SynchronizerClock *>(p->clock())) {
    clock->AttachVideoLayer(displayLayer);
  }
  // The layer keeps the screen awake (its default) only while the preview plays
  // sound: a muted preview, or a clip without audio, lets the display dim and lock.
  {
    __weak AVSampleBufferDisplayLayer *weakLayer = (__bridge AVSampleBufferDisplayLayer *)displayLayer;
    p->SetAudibleListener([weakLayer](bool audible) {
      dispatch_async(dispatch_get_main_queue(), ^{
        weakLayer.preventsDisplaySleepDuringVideoPlayback = audible;
      });
    });
  }
  // A live buffer without its codec config yet: the renderer is made when it
  // arrives (the player keeps `make`); the same when every display decoder is
  // taken (VIDEO_PREVIEW_DECODER_BUSY), until one is released.
  return p->AttachVideo(make);
}

}  // namespace

@implementation VideoPreviewView {
  /** Player the renderer was created for (attach once per player). */
  NSString *_attachedPlayerId;
  /** G6: the compositor's drawables (a sublayer over the display layer). */
  CAMetalLayer *_metalLayer;
  /**
   * The platform renderers' layer. A sublayer of its own (not the view's
   * backing layer) so that the clip's display rotation and mirror, which a
   * sample buffer layer ignores, can be applied to it (E23).
   */
  AVSampleBufferDisplayLayer *_displayLayer;
  int _rotationDegrees;
  BOOL _mirror;
}

/**
 * The platform renderers' layer, made when a platform renderer first needs it: a
 * compositor preview never creates one (an idle display layer still keeps a
 * video queue and its timebase sync running in the media server). Any thread
 * (the compositor's fallback hands over from the pump thread); the layer joins
 * the tree on the main thread, below the compositor's layer.
 */
- (AVSampleBufferDisplayLayer *)displayLayer {
  @synchronized(self) {
    if (_displayLayer == nil) {
      AVSampleBufferDisplayLayer *layer = [AVSampleBufferDisplayLayer layer];
      layer.videoGravity = [self gravity];
      layer.preventsDisplaySleepDuringVideoPlayback = NO;
      _displayLayer = layer;
      dispatch_block_t install = ^{
        [self.layer insertSublayer:layer atIndex:0];
        [self layoutDisplayLayer];
      };
      if ([NSThread isMainThread]) {
        install();
      } else {
        dispatch_async(dispatch_get_main_queue(), install);
      }
    }
    return _displayLayer;
  }
}

/**
 * The display layer covers the view, turned the way the clip is displayed: a
 * quarter turn swaps its bounds so that, once rotated, it fills the view (the
 * layer's gravity then fits the coded picture inside the swapped bounds).
 */
- (void)layoutDisplayLayer {
  const CGRect b = self.bounds;
  // The placement is `PlaceDisplayLayer` (checked by `DisplayLayerGeometry` in the host tests).
  const auto place = sherpa_onnx::video::preview::PlaceDisplayLayer(
      b.size.width, b.size.height, _rotationDegrees, _mirror);
  [CATransaction begin];
  [CATransaction setDisableActions:YES];
  _displayLayer.transform = CATransform3DIdentity;
  _displayLayer.bounds = CGRectMake(0, 0, place.boundsWidth, place.boundsHeight);
  _displayLayer.position = CGPointMake(CGRectGetMidX(b), CGRectGetMidY(b));
  // Clockwise display rotation, then the horizontal mirror (the SDK's order).
  CGAffineTransform t = CGAffineTransformMakeRotation(place.angleRadians);
  if (place.mirrorHorizontal) t = CGAffineTransformConcat(t, CGAffineTransformMakeScale(-1, 1));
  _displayLayer.affineTransform = t;
  [CATransaction commit];
}

- (void)dealloc {
  [self detachFromPlayer];
}

// The player's renderer draws into this view's layer without owning it: drop
// the renderer before the layer can go away (the pump thread otherwise calls
// into a freed AVSampleBufferDisplayLayer).
- (void)detachFromPlayer {
  if (_attachedPlayerId.length > 0) {
    auto p = PreviewRegistry::Instance().Get([_attachedPlayerId UTF8String]);
    if (p) p->DetachVideoRenderer();
  }
  _attachedPlayerId = nil;
}

/** Blank the view: drop the display layer's image and the compositor's last drawable. */
- (void)clearPicture {
  [CATransaction begin];
  [CATransaction setDisableActions:YES];
  AVSampleBufferDisplayLayer *display = nil;
  @synchronized(self) {
    display = _displayLayer;
  }
  if (display != nil) {
    if (@available(iOS 17.0, *)) {
      [display.sampleBufferRenderer flushWithRemovalOfDisplayedImage:YES completionHandler:nil];
    } else {
      [display flushAndRemoveImage];
    }
  }
  if (_metalLayer != nil) {
    // A CAMetalLayer keeps its last presented drawable: the next attach makes a fresh one.
    [_metalLayer removeFromSuperlayer];
    _metalLayer = nil;
  }
  [CATransaction commit];
}

- (void)setPlayerId:(NSString *)playerId {
  if ([_playerId isEqualToString:playerId]) return;
  [self detachFromPlayer];
  // The old player's clock still holds the display layer (also after a window
  // detach): free it for the next player.
  if (_playerId.length > 0) {
    auto old = PreviewRegistry::Instance().Get([_playerId UTF8String]);
    if (old) {
      if (auto *clock = dynamic_cast<sherpa_onnx::video::preview::SynchronizerClock *>(old->clock())) {
        clock->DetachVideoLayer();
      }
    }
  }
  // Both layers keep the last picture they showed. It belongs to the old
  // player's clip: a new player that never shows one (a decoder unavailable
  // under decodePolicy 'hardware', an empty buffer) must not inherit it. Only a
  // player change clears: leaving the window and coming back keeps the picture.
  [self clearPicture];
  _playerId = [playerId copy];
  [self attachIfPossible];
}

- (NSString *)gravity {
  NSString *mode = self.resizeMode.lowercaseString ?: @"contain";
  if ([mode isEqualToString:@"cover"]) return AVLayerVideoGravityResizeAspectFill;
  if ([mode isEqualToString:@"stretch"]) return AVLayerVideoGravityResize;
  return AVLayerVideoGravityResizeAspect;
}

- (void)setResizeMode:(NSString *)resizeMode {
  _resizeMode = [resizeMode copy];
  _displayLayer.videoGravity = [self gravity];
  [self applyMetalGravity];
}

- (void)applyMetalGravity {
  if (_metalLayer == nil) return;
  NSString *mode = self.resizeMode.lowercaseString ?: @"contain";
  if ([mode isEqualToString:@"cover"]) {
    _metalLayer.contentsGravity = kCAGravityResizeAspectFill;
  } else if ([mode isEqualToString:@"stretch"]) {
    _metalLayer.contentsGravity = kCAGravityResize;
  } else {
    _metalLayer.contentsGravity = kCAGravityResizeAspect;
  }
}

/**
 * The compositor's layer, fitted into the view by its gravity: 8-bit drawables
 * until the preview's dynamic range asks for half-float ones (HDR).
 */
- (CAMetalLayer *)ensureMetalLayer {
  if (_metalLayer == nil) {
    _metalLayer = [CAMetalLayer layer];
    _metalLayer.device = MTLCreateSystemDefaultDevice();
    _metalLayer.pixelFormat = MTLPixelFormatBGRA8Unorm;
    _metalLayer.framebufferOnly = YES;
    _metalLayer.opaque = YES;
    _metalLayer.backgroundColor = UIColor.blackColor.CGColor;
    _metalLayer.contentsScale = self.window.screen.scale > 0 ? self.window.screen.scale
                                                             : UIScreen.mainScreen.scale;
    _metalLayer.frame = self.bounds;
    [self applyMetalGravity];
    [self.layer addSublayer:_metalLayer];
  }
  _metalLayer.hidden = NO;
  return _metalLayer;
}

- (void)layoutSubviews {
  [super layoutSubviews];
  [self layoutDisplayLayer];
  if (_metalLayer != nil) {
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    _metalLayer.frame = self.bounds;
    [CATransaction commit];
  }
}

- (void)didMoveToWindow {
  [super didMoveToWindow];
  // E25: what an HDR preview can show here (read by the preview's caps provider).
  static dispatch_once_t once;
  dispatch_once(&once, ^{
    sherpa_onnx::video::preview::RegisterApplePreviewHdrCaps();
  });
  if (@available(iOS 16.0, *)) {
    UIScreen *screen = self.window.screen ?: UIScreen.mainScreen;
    sherpa_onnx::video::preview::RecordPreviewEdrHeadroom(screen.potentialEDRHeadroom);
  }
  if (self.window == nil) {
    // Unmounted, recycled or off screen; reattached when it comes back.
    [self detachFromPlayer];
    return;
  }
  [self attachIfPossible];
}

- (void)attachIfPossible {
  if (self.playerId.length == 0) return;
  // setPlayerId and didMoveToWindow both land here; attach once, and only on
  // screen. Re-attaching built a second renderer and decoder for nothing.
  if (self.window == nil) return;
  if ([_attachedPlayerId isEqualToString:self.playerId]) return;
  auto p = PreviewRegistry::Instance().Get([self.playerId UTF8String]);
  if (!p) return;
  _attachedPlayerId = [self.playerId copy];

  PreviewPlayer *raw = p.get();
  if (p->entry() && p->entry()->packets()) {
    // The platform layer shows the coded picture: turn it like the clip is displayed.
    const auto &transform = p->entry()->packets()->track().transform;
    _rotationDegrees = ((transform.rotationDegrees % 360) + 360) % 360;
    _mirror = transform.mirrorHorizontal;
    [self layoutDisplayLayer];
  }
  if (p->ResolvedRenderer() == RendererMode::Compositor && p->entry() &&
      p->entry()->timeline() != nullptr) {
    // G6: the compositor presents into a CAMetalLayer at the synchronizer's time.
    void *metalLayer = (__bridge void *)[self ensureMetalLayer];
    const PreviewPlayer::CompositorBase base = p->compositorBase();
    auto factory = [metalLayer, base](bool softwareOnly) -> std::unique_ptr<IVideoRenderer> {
      CompositorOptions o;
      o.ownerKey = base.ownerKey;
      o.policy = base.policy;
      o.softwareOnly = softwareOnly;
      o.timeline = base.timeline;
      o.vsync = base.vsync;
      o.framing = base.framing;
      if (base.composition) {
        o.composition = base.composition();
        o.entry = base.entry;
      }
      o.textsJson = base.textsJson;
      o.outputRequest = base.outputRequest;
      o.dynamicRangeReason = base.dynamicRangeReason;
      auto vs = base.vsync;
      const int transfer = base.surfaceTransfer;
      o.makePresenter = [metalLayer, vs, transfer](sherpa_onnx::video::compose::GpuDevice *d) {
        return sherpa_onnx::video::preview::CreateMetalLayerPresenter(d, metalLayer, vs, transfer);
      };
      return std::make_unique<CompositorRenderer>(std::move(o));
    };
    __weak CAMetalLayer *weakMetal = _metalLayer;
    __weak VideoPreviewView *weakSelf = self;
    Status st = p->AttachCompositor(factory, [raw, weakSelf, weakMetal]() {
      // Auto: the GPU path cannot run here; the display layer shows the clip.
      CAMetalLayer *ml = weakMetal;
      if (ml != nil) {
        dispatch_async(dispatch_get_main_queue(), ^{
          ml.hidden = YES;
        });
      }
      VideoPreviewView *view = weakSelf;
      if (view == nil) return Status::Fail(sherpa_onnx::video::kErrPreviewRenderFailed, "the view is gone");
      return AttachPlatform(raw, (__bridge void *)view.displayLayer);
    });
    // An explicit `renderer: 'compositor'` reports its failure (as an error event).
    if (st.ok || p->options().renderer == RendererMode::Compositor) return;
  }
  if (_metalLayer != nil) _metalLayer.hidden = YES;
  (void)AttachPlatform(raw, (__bridge void *)self.displayLayer);
}

@end
