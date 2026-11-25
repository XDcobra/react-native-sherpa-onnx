#import "VideoPreviewView.h"

#import <AVFoundation/AVFoundation.h>
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>

#include "DecodedSampleBufferRenderer.h"
#include "MetalLayerPresenter.h"
#include "SampleBufferAudioRenderer.h"
#include "SampleBufferVideoRenderer.h"
#include "VideoRegistry.h"
#include "codec/CodecCatalog.h"
#include "codec/CodecPolicy.h"
#include "codec/CodecRuntime.h"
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
using sherpa_onnx::video::preview::SampleBufferAudioRenderer;

namespace {

/**
 * The legacy renderer (before G6) on the view's display layer: VideoToolbox
 * into AVSampleBufferDisplayLayer, or a software decoder's frames into it,
 * paced by the synchronizer. Installs it and posts SurfaceAttached.
 */
Status AttachLegacy(PreviewPlayer *p, void *displayLayer) {
  bool software = false;
  std::string providerName;
  if (p->entry() && p->entry()->packets()) {
    const auto &track = p->entry()->packets()->track();
    sherpa_onnx::codec::Request req;
    req.media = sherpa_onnx::codec::Media::Video;
    req.dir = sherpa_onnx::codec::Direction::Decode;
    req.use = sherpa_onnx::codec::Use::Display;
    req.stream.codec = VideoCodecName(track.codec);
    req.stream.width = track.codedWidth;
    req.stream.height = track.codedHeight;
    req.policy = sherpa_onnx::codec::CodecRuntime::Instance().ResolveVideo(
        sherpa_onnx::codec::Use::Display, p->options().decodePolicy,
        p->entry()->decodePolicy());
    req.ownerKey = p->id();
    const auto plan =
        sherpa_onnx::codec::MakePlan(req, sherpa_onnx::codec::CodecCatalog::Instance());
    for (const auto &step : plan.steps) {
      if (!step.provider) continue;
      providerName = step.provider->name;
      software = step.provider->tier == sherpa_onnx::codec::Tier::Software;
      break;
    }
  }

  if (software) {
    auto r = std::make_unique<DecodedSampleBufferRenderer>();
    r->SetLayer(displayLayer);
    auto dec = OpenDecoderForProvider(providerName.empty() ? "vt.sw" : providerName);
    if (dec) {
      r->SetDecoder(std::shared_ptr<sherpa_onnx::video::DecoderBackend>(std::move(dec)));
    }
    if (p->entry() && p->entry()->packets()) {
      (void)r->Configure(p->entry()->packets()->track());
    }
    p->TakeVideoRenderer(std::move(r), providerName.empty() ? "vt.sw" : providerName);
  } else {
    auto r = std::make_unique<SampleBufferVideoRenderer>();
    r->SetLayer(displayLayer);
    if (p->entry() && p->entry()->packets()) {
      (void)r->Configure(p->entry()->packets()->track());
    }
    p->TakeVideoRenderer(std::move(r), providerName);
  }
  // Pace the display layer by the player's clock: the audio clock, or the
  // standalone clock of a clip without audio.
  if (auto *audio = dynamic_cast<SampleBufferAudioRenderer *>(p->audioRenderer())) {
    audio->AttachVideoLayer(displayLayer);
  } else if (auto *clock =
                 dynamic_cast<sherpa_onnx::video::preview::SynchronizerClock *>(p->clock())) {
    clock->AttachVideoLayer(displayLayer);
  }
  PreviewInput in;
  in.kind = PreviewInputKind::SurfaceAttached;
  p->Post(in, p->state().positionUs);
  return Status::Ok();
}

}  // namespace

@implementation VideoPreviewView {
  /** Player the renderer was created for (attach once per player). */
  NSString *_attachedPlayerId;
  /** G6: the compositor's drawables (a sublayer over the display layer). */
  CAMetalLayer *_metalLayer;
  /**
   * The legacy renderers' layer. A sublayer of its own (not the view's
   * backing layer) so that the clip's display rotation and mirror, which a
   * sample buffer layer ignores, can be applied to it (E23).
   */
  AVSampleBufferDisplayLayer *_displayLayer;
  int _rotationDegrees;
  BOOL _mirror;
}

- (instancetype)initWithFrame:(CGRect)frame {
  if ((self = [super initWithFrame:frame])) {
    [self installDisplayLayer];
  }
  return self;
}

- (instancetype)initWithCoder:(NSCoder *)coder {
  if ((self = [super initWithCoder:coder])) {
    [self installDisplayLayer];
  }
  return self;
}

- (void)installDisplayLayer {
  _displayLayer = [AVSampleBufferDisplayLayer layer];
  _displayLayer.videoGravity = AVLayerVideoGravityResizeAspect;
  [self.layer addSublayer:_displayLayer];
}

- (AVSampleBufferDisplayLayer *)displayLayer {
  return _displayLayer;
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

- (void)setPlayerId:(NSString *)playerId {
  if ([_playerId isEqualToString:playerId]) return;
  [self detachFromPlayer];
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
  self.displayLayer.videoGravity = [self gravity];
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

/** The compositor's layer: RGBA16Float drawables, fitted into the view by its gravity. */
- (CAMetalLayer *)ensureMetalLayer {
  if (_metalLayer == nil) {
    _metalLayer = [CAMetalLayer layer];
    _metalLayer.device = MTLCreateSystemDefaultDevice();
    _metalLayer.pixelFormat = MTLPixelFormatRGBA16Float;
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

  void *displayLayer = (__bridge void *)self.displayLayer;
  PreviewPlayer *raw = p.get();
  if (p->entry() && p->entry()->packets()) {
    // The legacy layer shows the coded picture: turn it like the clip is displayed.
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
      o.zeroCopyOnly = base.zeroCopyOnly;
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
    Status st = p->AttachCompositor(factory, [raw, displayLayer, weakMetal]() {
      // Auto: the GPU path cannot run here; the display layer shows the clip.
      CAMetalLayer *ml = weakMetal;
      if (ml != nil) {
        dispatch_async(dispatch_get_main_queue(), ^{
          ml.hidden = YES;
        });
      }
      return AttachLegacy(raw, displayLayer);
    });
    // An explicit `renderer: 'compositor'` reports its failure (as an error event).
    if (st.ok || p->options().renderer == RendererMode::Compositor) return;
  }
  if (_metalLayer != nil) _metalLayer.hidden = YES;
  (void)AttachLegacy(raw, displayLayer);
}

@end
