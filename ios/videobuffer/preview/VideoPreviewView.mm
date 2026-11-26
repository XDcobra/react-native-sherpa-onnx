#import "VideoPreviewView.h"

#import <AVFoundation/AVFoundation.h>

#include "DecodedSampleBufferRenderer.h"
#include "SampleBufferAudioRenderer.h"
#include "SampleBufferVideoRenderer.h"
#include "VideoRegistry.h"
#include "codec/CodecTypes.h"
#include "decode/DecoderBackend.h"
#include "preview/PreviewPlayer.h"

using sherpa_onnx::video::OpenDecoderForProvider;
using sherpa_onnx::video::preview::DecodedSampleBufferRenderer;
using sherpa_onnx::video::preview::PreviewInput;
using sherpa_onnx::video::preview::PreviewInputKind;
using sherpa_onnx::video::preview::PreviewRegistry;
using sherpa_onnx::video::preview::SampleBufferVideoRenderer;

@implementation VideoPreviewView {
  /** Player the renderer was created for (attach once per player). */
  NSString *_attachedPlayerId;
}

+ (Class)layerClass {
  return [AVSampleBufferDisplayLayer class];
}

- (AVSampleBufferDisplayLayer *)displayLayer {
  return (AVSampleBufferDisplayLayer *)self.layer;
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

- (void)setResizeMode:(NSString *)resizeMode {
  _resizeMode = [resizeMode copy];
  NSString *mode = resizeMode.lowercaseString ?: @"contain";
  if ([mode isEqualToString:@"cover"]) {
    self.displayLayer.videoGravity = AVLayerVideoGravityResizeAspectFill;
  } else if ([mode isEqualToString:@"stretch"]) {
    self.displayLayer.videoGravity = AVLayerVideoGravityResize;
  } else {
    self.displayLayer.videoGravity = AVLayerVideoGravityResizeAspect;
  }
}

- (void)didMoveToWindow {
  [super didMoveToWindow];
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

  // The renderer is made for the buffer's track on the decoder the player
  // picks from its display plan (it holds that decoder's slot in the codec
  // arbiter; when every slot is taken the view waits for one).
  AVSampleBufferDisplayLayer *layer = self.displayLayer;
  auto make = [layer](const sherpa_onnx::codec::Provider *provider,
                      const sherpa_onnx::video::VideoTrackInfo &track,
                      sherpa_onnx::video::Status *st)
      -> std::unique_ptr<sherpa_onnx::video::preview::IVideoRenderer> {
    if (provider != nullptr && provider->tier == sherpa_onnx::codec::Tier::Software) {
      auto r = std::make_unique<DecodedSampleBufferRenderer>();
      r->SetLayer((__bridge void *)layer);
      auto dec = OpenDecoderForProvider(provider->name);
      if (dec) {
        r->SetDecoder(std::shared_ptr<sherpa_onnx::video::DecoderBackend>(
            std::move(dec)));
      }
      *st = r->Configure(track);
      if (!st->ok) return nullptr;
      return r;
    }
    // The system decoder (VideoToolbox hardware), also without a catalog row.
    auto r = std::make_unique<SampleBufferVideoRenderer>();
    r->SetLayer((__bridge void *)layer);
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
  if (auto* clock = dynamic_cast<sherpa_onnx::video::preview::SynchronizerClock *>(p->clock())) {
    clock->AttachVideoLayer((__bridge void *)self.displayLayer);
  }
  // A live buffer without its codec config yet: the renderer is made when it
  // arrives (the player keeps `make`); the same when every display decoder is
  // taken (VIDEO_PREVIEW_DECODER_BUSY), until one is released.
  (void)p->AttachVideo(make);
}

@end
