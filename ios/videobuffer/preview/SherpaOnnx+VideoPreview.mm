#import <AVFoundation/AVFoundation.h>
#import <UIKit/UIKit.h>

#import "SherpaOnnx.h"
#import "PaAudioSessionCoordinator.h"
#import "videobuffer/SherpaOnnx+VideoModule.h"
#import "../../fileio/FileIOResolver.h"

#include "SampleBufferAudioRenderer.h"
#include "VideoRegistry.h"
#include "codec/CodecTypes.h"
#include "compose/text/TextSpec.h"
#include "preview/PreviewOptions.h"
#include "preview/PreviewPlayer.h"

#include <cmath>
#include <string>

using sherpa_onnx::video::VideoRegistry;
using sherpa_onnx::video::preview::AudioDecision;
using sherpa_onnx::video::preview::PreviewInput;
using sherpa_onnx::video::preview::PreviewInputKind;
using sherpa_onnx::video::preview::ParsePreviewCreateOptions;
using sherpa_onnx::video::preview::PreviewPlayerOptions;
using sherpa_onnx::video::preview::PreviewSeekOutcome;
using sherpa_onnx::video::preview::PreviewRegistry;
using sherpa_onnx::video::preview::SampleBufferAudioRenderer;
using sherpa_onnx::video::preview::SeekDone;
using sherpa_onnx::video::preview::SynchronizerClock;
using sherpa_onnx::video::SeekMode;

namespace {

// The create options as the JSON the shared reader takes (the same one Android uses).
std::string OptionsJson(NSDictionary *options) {
  if (![options isKindOfClass:[NSDictionary class]] ||
      ![NSJSONSerialization isValidJSONObject:options]) {
    return "{}";
  }
  NSData *data = [NSJSONSerialization dataWithJSONObject:options options:0 error:nil];
  if (data == nil) return "{}";
  return std::string(static_cast<const char *>(data.bytes), data.length);
}

// µs, as the events, the status and Android.
NSDictionary *SeekOutcomeDict(const PreviewSeekOutcome &o) {
  return @{
    @"status" : @(o.result),
    @"requestedUs" : @(static_cast<double>(o.requestedUs)),
    @"actualUs" : @(static_cast<double>(o.actualUs)),
  };
}

// A seek command's promise settles when the seek ends (its frame is shown, a
// newer seek replaced it, or the player went away), on the thread that ends it.
SeekDone SeekSettler(RCTPromiseResolveBlock resolve, RCTPromiseRejectBlock reject) {
  return [resolve, reject](const PreviewSeekOutcome &o) {
    if (!o.status.ok) {
      reject(@(o.status.errorCode.c_str()), @(o.status.errorMessage.c_str()), nil);
      return;
    }
    resolve(SeekOutcomeDict(o));
  };
}

id JsonToId(NSString *json) {
  if (json.length == 0) return @{};
  NSData *data = [json dataUsingEncoding:NSUTF8StringEncoding];
  id obj = [NSJSONSerialization JSONObjectWithData:data options:0 error:nil];
  return obj ?: @{};
}

SeekMode ParseMode(NSString *mode) {
  if ([mode isEqualToString:@"keyframe"]) return SeekMode::Keyframe;
  if ([mode isEqualToString:@"closestKeyframe"]) return SeekMode::ClosestKeyframe;
  return SeekMode::Accurate;
}

void InstallPreviewSink(SherpaOnnx *mod) {
  PreviewRegistry::Instance().SetEventSink(
      [mod](const std::string &type, const std::string &playerId,
            const std::string &json) {
        NSString *t = [NSString stringWithUTF8String:type.c_str()];
        NSString *pid = [NSString stringWithUTF8String:playerId.c_str()];
        NSString *js = [NSString stringWithUTF8String:json.c_str()];
        id payload = JsonToId(js);
        [mod sendEventWithName:@"SherpaOnnxVideoPreviewEvent"
                          body:@{
                            @"type" : t ?: @"",
                            @"playerId" : pid ?: @"",
                            @"payload" : payload ?: @{},
                          }];
      });
}

// Like Android's onHostPause: the app went to the background, so every playing
// preview that asked for pauseOnBackground pauses (one shared registry path).
// Unlike Android, iOS suspends an app without the `audio` background mode
// there: a sound output started (or a seek's start pending) at that moment did
// not start again after the return (rate 1, timebase stopped, the renderer
// taking no data). So without that mode the other playing previews hold too,
// and when the app is back each held preview plays on from where it was after
// a seek there (its output flushed and fed again, one rate change).
// The observers exist while at least one preview does.
id gBackgroundObserver = nil;
id gForegroundObserver = nil;
// Like Android's audio focus loss: an audio session interruption (a call, an
// alarm, another app's sound) pauses the previews that play sound and emits
// audioInterrupted { reason: 'sessionInterruption' }.
id gInterruptionObserver = nil;

// An interruption that only says the system suspended the app (and its audio
// session) while it was in the background, which iOS before 16 reports when
// the app is back: the return restores the previews, it is no interruption.
bool InterruptionWasSuspension(NSNotification *note) {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
  if ([note.userInfo[AVAudioSessionInterruptionWasSuspendedKey] boolValue]) return true;
  if (@available(iOS 14.5, *)) {
    NSNumber *reason = note.userInfo[AVAudioSessionInterruptionReasonKey];
    return reason != nil &&
           reason.unsignedIntegerValue == AVAudioSessionInterruptionReasonAppWasSuspended;
  }
#pragma clang diagnostic pop
  return false;
}

void InstallBackgroundObserver() {
  @synchronized([UIApplication class]) {
    if (gBackgroundObserver != nil) return;
    gBackgroundObserver = [[NSNotificationCenter defaultCenter]
        addObserverForName:UIApplicationDidEnterBackgroundNotification
                    object:nil
                     queue:[NSOperationQueue mainQueue]
                usingBlock:^(NSNotification *) {
                  PreviewRegistry::Instance().NotifyAppBackground(
                      ![PaAudioSessionCoordinator appPlaysAudioInBackground]);
                }];
    gForegroundObserver = [[NSNotificationCenter defaultCenter]
        addObserverForName:UIApplicationWillEnterForegroundNotification
                    object:nil
                     queue:[NSOperationQueue mainQueue]
                usingBlock:^(NSNotification *) {
                  PreviewRegistry::Instance().NotifyAppForeground();
                }];
    gInterruptionObserver = [[NSNotificationCenter defaultCenter]
        addObserverForName:AVAudioSessionInterruptionNotification
                    object:nil
                     queue:[NSOperationQueue mainQueue]
                usingBlock:^(NSNotification *note) {
                  NSNumber *type = note.userInfo[AVAudioSessionInterruptionTypeKey];
                  if (type != nil &&
                      type.unsignedIntegerValue == AVAudioSessionInterruptionTypeBegan &&
                      !InterruptionWasSuspension(note)) {
                    PreviewRegistry::Instance().NotifyAudioInterrupted("sessionInterruption");
                  }
                }];
  }
}

void RemoveBackgroundObserverIfIdle() {
  @synchronized([UIApplication class]) {
    if (gBackgroundObserver == nil || !PreviewRegistry::Instance().Ids().empty()) return;
    [[NSNotificationCenter defaultCenter] removeObserver:gBackgroundObserver];
    gBackgroundObserver = nil;
    if (gForegroundObserver != nil) {
      [[NSNotificationCenter defaultCenter] removeObserver:gForegroundObserver];
      gForegroundObserver = nil;
    }
    if (gInterruptionObserver != nil) {
      [[NSNotificationCenter defaultCenter] removeObserver:gInterruptionObserver];
      gInterruptionObserver = nil;
    }
  }
}

}  // namespace

@implementation SherpaOnnx (VideoPreview)

- (void)createVideoPreviewPlayer:(NSString *)bufferId
                         options:(NSDictionary *)options
                         resolve:(RCTPromiseResolveBlock)resolve
                          reject:(RCTPromiseRejectBlock)reject {
  BindVideoModule(self);
  InstallPreviewSink(self);
  auto entry = VideoRegistry::Instance().Get(bufferId ? [bufferId UTF8String] : "");
  if (!entry) {
    reject(@"VIDEO_BUFFER_NOT_FOUND", @"buffer not found", nil);
    return;
  }
  auto info = entry->Info();
  // The options both platforms share (sound, loop, start, live following,
  // progress, decode policy), read by one parser.
  PreviewPlayerOptions popts = ParsePreviewCreateOptions(OptionsJson(options), info);
  if ([options[@"renderer"] isKindOfClass:[NSString class]]) {
    popts.renderer =
        sherpa_onnx::video::preview::ParseRendererMode([options[@"renderer"] UTF8String]);
  }
  if ([options[@"framing"] isKindOfClass:[NSArray class]]) {
    for (id n in (NSArray *)options[@"framing"]) {
      popts.framing.numbers.push_back([n respondsToSelector:@selector(doubleValue)] ? [n doubleValue]
                                                                                    : 0.0);
    }
  }
  if ([options[@"canvasColor"] isKindOfClass:[NSString class]]) {
    popts.framing.canvasColor = [options[@"canvasColor"] UTF8String];
  }
  {
    sherpa_onnx::video::Status fst =
        sherpa_onnx::video::preview::ValidatePreviewFraming(popts.framing);
    if (!fst.ok) {
      reject(@"VIDEO_PREVIEW_INVALID_ARGUMENT",
             [NSString stringWithUTF8String:fst.errorMessage.c_str()], nil);
      return;
    }
  }
  // E25: `dynamicRange: 'keepHdr'` (HDR on an EDR display; SDR by default).
  popts.keepHdr = [options[@"dynamicRange"] isKindOfClass:[NSString class]] &&
                  [options[@"dynamicRange"] isEqualToString:@"keepHdr"];
  if ([options[@"textsJson"] isKindOfClass:[NSString class]] &&
      [options[@"textsJson"] length] > 0) {
    // E26 texts: validated here, drawn by the compositor.
    std::string textsJson = [options[@"textsJson"] UTF8String];
    auto texts = sherpa_onnx::video::compose::text::ParseTexts(textsJson);
    if (!texts.ok()) {
      reject(@"VIDEO_PREVIEW_INVALID_ARGUMENT",
             [NSString stringWithUTF8String:texts.status.errorMessage.c_str()], nil);
      return;
    }
    if (!texts.value.empty()) {
      if (popts.renderer == sherpa_onnx::video::preview::RendererMode::Platform) {
        reject(@"VIDEO_PREVIEW_INVALID_ARGUMENT",
               @"texts are drawn by the compositor renderer, not renderer: 'platform'", nil);
        return;
      }
      popts.textsJson = textsJson;
    }
  }
  if (popts.controller.audioRequired && popts.audioDecision != AudioDecision::Track) {
    reject(@"VIDEO_PREVIEW_AUDIO_UNSUPPORTED", @"audio required but not playable",
           nil);
    return;
  }
  auto player = PreviewRegistry::Instance().Create(entry, popts);
  InstallBackgroundObserver();
  if (popts.audioDecision == AudioDecision::Track) {
    auto ar = std::make_unique<SampleBufferAudioRenderer>();
    int sr = info.audio ? info.audio->sampleRate : 48000;
    int ch = info.audio ? info.audio->channels : 2;
    (void)ar->Open(sr, ch);
    auto* sync = ar->synchronizer();
    player->SetClock(std::make_unique<SynchronizerClock>(sync));
    NSString *owner =
        [NSString stringWithFormat:@"vprev:%s", player->id().c_str()];
    [[PaAudioSessionCoordinator shared]
        acquireIntent:[PaAudioSessionIntent intentWithOwnerId:owner
                                                   needsInput:NO
                                                  needsOutput:YES]];
    player->TakeAudioRenderer(std::move(ar));
  } else {
    // No audio to master the clock (a clip without sound, or a live preview
    // with `audio: { source: 'none' }`): the display layer still needs a
    // timebase driven by the player's clock, or it shows every frame as soon
    // as it is enqueued (picture ahead of the position, then frozen). A live
    // preview holds this clock at the live edge while it buffers.
    player->SetClock(SynchronizerClock::CreateStandalone());
  }
  PreviewInput prep;
  prep.kind = PreviewInputKind::Prepare;
  player->Post(prep, 0);
  PreviewInput prepared;
  prepared.kind = PreviewInputKind::Prepared;
  player->Post(prepared, 0);
  resolve(JsonToId([NSString stringWithUTF8String:player->SnapshotJson().c_str()]));
}

- (void)videoPreviewSetComposition:(NSString *)playerId
                      composition:(NSDictionary *)composition
                          resolve:(RCTPromiseResolveBlock)resolve
                           reject:(RCTPromiseRejectBlock)reject {
  auto p = PreviewRegistry::Instance().Get(playerId ? [playerId UTF8String] : "");
  if (!p) {
    reject(@"VIDEO_PREVIEW_NOT_FOUND", @"player not found", nil);
    return;
  }
  auto spec = std::make_shared<sherpa_onnx::video::preview::PreviewCompositionSpec>();
  NSArray *segments = [composition[@"segments"] isKindOfClass:[NSArray class]]
                          ? composition[@"segments"]
                          : nil;
  // [fromUs, toUs, blankUs] per segment; blankUs > 0 is a blank.
  for (NSUInteger i = 0; i + 2 < segments.count; i += 3) {
    sherpa_onnx::video::ExportRange r;
    r.fromUs = [segments[i] longLongValue];
    r.toUs = [segments[i + 1] longLongValue];
    r.blankUs = [segments[i + 2] longLongValue];
    spec->segments.push_back(r);
  }
  // Overlay images are decoded during this call: resolve every FileSource to a path.
  NSMutableArray<FileIOReadHandle *> *handles = [NSMutableArray array];
  NSArray *overlays = [composition[@"overlays"] isKindOfClass:[NSArray class]]
                          ? composition[@"overlays"]
                          : nil;
  for (NSUInteger i = 0; i < overlays.count; ++i) {
    NSDictionary *o = [overlays[i] isKindOfClass:[NSDictionary class]] ? overlays[i] : nil;
    NSDictionary *image = [o[@"image"] isKindOfClass:[NSDictionary class]] ? o[@"image"] : nil;
    NSString *oCode = nil;
    NSString *oMsg = nil;
    FileIOReadHandle *rh =
        image ? [FileIOResolver resolveSource:image error:&oCode message:&oMsg] : nil;
    NSString *imagePath = rh ? [FileIOResolver demuxableFilePathFromHandle:rh
                                                                    source:image
                                                                     error:&oCode
                                                                   message:&oMsg]
                             : nil;
    if (imagePath.length == 0) {
      [rh cleanup];
      for (FileIOReadHandle *h in handles) [h cleanup];
      reject(oCode ?: @"VIDEO_INVALID_ARGUMENT",
             oMsg ?: [NSString stringWithFormat:@"overlay %lu: image is required",
                                                (unsigned long)i],
             nil);
      return;
    }
    [handles addObject:rh];
    auto num = ^double(NSString *key, double def) {
      id v = o[key];
      return [v respondsToSelector:@selector(doubleValue)] ? [v doubleValue] : def;
    };
    sherpa_onnx::video::ExportOverlaySpec ov;
    ov.imagePath = [imagePath UTF8String];
    ov.fromUs = static_cast<int64_t>(num(@"fromUs", 0));
    ov.toUs = static_cast<int64_t>(num(@"toUs", 0));
    ov.x = num(@"x", 0);
    ov.y = num(@"y", 0);
    ov.w = num(@"w", 1);
    ov.h = num(@"h", 1);
    ov.opacity = num(@"opacity", 1);
    spec->overlays.push_back(std::move(ov));
  }
  NSString *audio = [composition[@"audio"] isKindOfClass:[NSString class]] ? composition[@"audio"]
                                                                          : @"track";
  if ([audio isEqualToString:@"none"]) {
    spec->audio = sherpa_onnx::video::preview::CompositionAudio::None;
  } else if ([audio isEqualToString:@"mix"]) {
    spec->audio = sherpa_onnx::video::preview::CompositionAudio::Mix;
  }
  // E23: the canvas and one look per segment, as exportVideo's `framing`.
  NSArray *framing = [composition[@"framing"] isKindOfClass:[NSArray class]] ? composition[@"framing"] : nil;
  for (id v in framing) {
    if ([v respondsToSelector:@selector(doubleValue)]) spec->framing.numbers.push_back([v doubleValue]);
  }
  if ([composition[@"canvasColor"] isKindOfClass:[NSString class]]) {
    spec->framing.canvasColor = [composition[@"canvasColor"] UTF8String];
  }
  {
    // E24: further sources and layers; images decoded during this call.
    NSString *cCode = nil;
    NSString *cMsg = nil;
    NSString *cjson = SherpaVideoCompositionJson(composition[@"composition"], handles, &cCode, &cMsg);
    if (cjson == nil) {
      for (FileIOReadHandle *h in handles) [h cleanup];
      reject(cCode, cMsg, nil);
      return;
    }
    spec->compositionJson = [cjson UTF8String];
  }
  auto st = p->SetComposition(spec);
  for (FileIOReadHandle *h in handles) [h cleanup];
  if (!st.ok) {
    reject(@(st.errorCode.c_str()), @(st.errorMessage.c_str()), nil);
    return;
  }
  int rate = 0;
  int channels = 0;
  if (p->CompositionAudioFormat(&rate, &channels) && p->audioRenderer() == nullptr) {
    // A clip without sound plays a composition's: the audio output (and its
    // synchronizer, the clock) opens now, in the mixer's format.
    auto ar = std::make_unique<SampleBufferAudioRenderer>();
    (void)ar->Open(rate, channels);
    p->SetClock(std::make_unique<SynchronizerClock>(ar->synchronizer()));
    NSString *owner = [NSString stringWithFormat:@"vprev:%s", p->id().c_str()];
    [[PaAudioSessionCoordinator shared]
        acquireIntent:[PaAudioSessionIntent intentWithOwnerId:owner
                                                   needsInput:NO
                                                  needsOutput:YES]];
    p->TakeAudioRenderer(std::move(ar));
  }
  resolve(JsonToId([NSString stringWithUTF8String:p->SnapshotJson().c_str()]));
}

- (void)videoPreviewPlay:(NSString *)playerId
               requestId:(NSString *)requestId
                 resolve:(RCTPromiseResolveBlock)resolve
                  reject:(RCTPromiseRejectBlock)reject {
  auto p = PreviewRegistry::Instance().Get(playerId ? [playerId UTF8String] : "");
  if (!p) {
    reject(@"VIDEO_PREVIEW_NOT_FOUND", @"player not found", nil);
    return;
  }
  PreviewInput in;
  in.kind = PreviewInputKind::Play;
  auto r = p->Post(in, p->state().positionUs);
  if (!r.status.ok) {
    reject(@(r.status.errorCode.c_str()), @(r.status.errorMessage.c_str()), nil);
    return;
  }
  resolve(JsonToId([NSString stringWithUTF8String:p->SnapshotJson().c_str()]));
}

- (void)videoPreviewPause:(NSString *)playerId
                requestId:(NSString *)requestId
                  resolve:(RCTPromiseResolveBlock)resolve
                   reject:(RCTPromiseRejectBlock)reject {
  auto p = PreviewRegistry::Instance().Get(playerId ? [playerId UTF8String] : "");
  if (!p) {
    reject(@"VIDEO_PREVIEW_NOT_FOUND", @"player not found", nil);
    return;
  }
  PreviewInput in;
  in.kind = PreviewInputKind::Pause;
  auto r = p->Post(in, p->state().positionUs);
  if (!r.status.ok) {
    reject(@(r.status.errorCode.c_str()), @(r.status.errorMessage.c_str()), nil);
    return;
  }
  resolve(JsonToId([NSString stringWithUTF8String:p->SnapshotJson().c_str()]));
}

- (void)videoPreviewSeek:(NSString *)playerId
              positionUs:(double)positionUs
                    mode:(NSString *)mode
                relative:(BOOL)relative
               requestId:(NSString *)requestId
                 resolve:(RCTPromiseResolveBlock)resolve
                  reject:(RCTPromiseRejectBlock)reject {
  auto p = PreviewRegistry::Instance().Get(playerId ? [playerId UTF8String] : "");
  if (!p) {
    reject(@"VIDEO_PREVIEW_NOT_FOUND", @"player not found", nil);
    return;
  }
  // µs from JS (a double on the bridge), rounded once (as on Android).
  const int64_t tUs = std::isfinite(positionUs) ? std::llround(positionUs) : 0;
  SeekDone done = SeekSettler(resolve, reject);
  const PreviewSeekOutcome o = relative
                                   ? p->SeekBy(tUs, ParseMode(mode), std::move(done))
                                   : p->SeekTo(tUs, ParseMode(mode), std::move(done));
  if (!o.status.ok) {
    reject(@(o.status.errorCode.c_str()), @(o.status.errorMessage.c_str()), nil);
  }
}

- (void)videoPreviewSeekToLiveEdge:(NSString *)playerId
                         requestId:(NSString *)requestId
                           resolve:(RCTPromiseResolveBlock)resolve
                            reject:(RCTPromiseRejectBlock)reject {
  auto p = PreviewRegistry::Instance().Get(playerId ? [playerId UTF8String] : "");
  if (!p) {
    reject(@"VIDEO_PREVIEW_NOT_FOUND", @"player not found", nil);
    return;
  }
  const PreviewSeekOutcome o = p->SeekToLiveEdge(SeekSettler(resolve, reject));
  if (!o.status.ok) {
    reject(@(o.status.errorCode.c_str()), @(o.status.errorMessage.c_str()), nil);
  }
}

- (void)videoPreviewStepFrame:(NSString *)playerId
                    direction:(double)direction
                    requestId:(NSString *)requestId
                      resolve:(RCTPromiseResolveBlock)resolve
                       reject:(RCTPromiseRejectBlock)reject {
  auto p = PreviewRegistry::Instance().Get(playerId ? [playerId UTF8String] : "");
  if (!p) {
    reject(@"VIDEO_PREVIEW_NOT_FOUND", @"player not found", nil);
    return;
  }
  const PreviewSeekOutcome o =
      p->StepFrame(direction < 0 ? -1 : 1, SeekSettler(resolve, reject));
  if (!o.status.ok) {
    reject(@(o.status.errorCode.c_str()), @(o.status.errorMessage.c_str()), nil);
  }
}

- (void)videoPreviewSetVolume:(NSString *)playerId
                       volume:(double)volume
                      resolve:(RCTPromiseResolveBlock)resolve
                       reject:(RCTPromiseRejectBlock)reject {
  auto p = PreviewRegistry::Instance().Get(playerId ? [playerId UTF8String] : "");
  if (!p) {
    reject(@"VIDEO_PREVIEW_NOT_FOUND", @"player not found", nil);
    return;
  }
  p->SetVolume((float)volume);
  resolve(nil);
}

- (void)videoPreviewSetMuted:(NSString *)playerId
                       muted:(BOOL)muted
                     resolve:(RCTPromiseResolveBlock)resolve
                      reject:(RCTPromiseRejectBlock)reject {
  auto p = PreviewRegistry::Instance().Get(playerId ? [playerId UTF8String] : "");
  if (!p) {
    reject(@"VIDEO_PREVIEW_NOT_FOUND", @"player not found", nil);
    return;
  }
  p->SetMuted(muted);
  resolve(nil);
}

- (void)videoPreviewSetLoop:(NSString *)playerId
                       loop:(BOOL)loop
                    resolve:(RCTPromiseResolveBlock)resolve
                     reject:(RCTPromiseRejectBlock)reject {
  auto p = PreviewRegistry::Instance().Get(playerId ? [playerId UTF8String] : "");
  if (!p) {
    reject(@"VIDEO_PREVIEW_NOT_FOUND", @"player not found", nil);
    return;
  }
  p->SetLoop(loop);
  resolve(nil);
}

- (void)getVideoPreviewPlayerStatus:(NSString *)playerId
                     resolve:(RCTPromiseResolveBlock)resolve
                      reject:(RCTPromiseRejectBlock)reject {
  auto p = PreviewRegistry::Instance().Get(playerId ? [playerId UTF8String] : "");
  if (!p) {
    reject(@"VIDEO_PREVIEW_NOT_FOUND", @"player not found", nil);
    return;
  }
  resolve(JsonToId([NSString stringWithUTF8String:p->SnapshotJson().c_str()]));
}

// G6: the compositor's last presented canvas into a new image buffer.
- (void)videoPreviewCaptureFrame:(NSString *)playerId
                         options:(NSDictionary *)options
                         resolve:(RCTPromiseResolveBlock)resolve
                          reject:(RCTPromiseRejectBlock)reject {
  auto p = PreviewRegistry::Instance().Get(playerId ? [playerId UTF8String] : "");
  if (!p) {
    reject(@"VIDEO_PREVIEW_NOT_FOUND", @"player not found", nil);
    return;
  }
  NSString *compareTo =
      [options[@"compareTo"] isKindOfClass:[NSString class]] ? options[@"compareTo"] : @"";
  // The capture waits for the render thread; off the module's queue.
  dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
    const std::string json = p->CaptureFrameJson([compareTo UTF8String]);
    resolve(JsonToId([NSString stringWithUTF8String:json.c_str()]));
  });
}

- (void)destroyVideoPreviewPlayer:(NSString *)playerId
                          resolve:(RCTPromiseResolveBlock)resolve
                           reject:(RCTPromiseRejectBlock)reject {
  if (playerId.length > 0) {
    NSString *owner = [NSString stringWithFormat:@"vprev:%@", playerId];
    [[PaAudioSessionCoordinator shared] releaseIntent:owner];
    PreviewRegistry::Instance().Release([playerId UTF8String]);
    RemoveBackgroundObserverIfIdle();
  }
  resolve(nil);
}

@end
