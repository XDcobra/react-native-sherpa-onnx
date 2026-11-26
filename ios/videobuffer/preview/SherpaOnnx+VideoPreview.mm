#import <AVFoundation/AVFoundation.h>
#import <UIKit/UIKit.h>

#import "SherpaOnnx.h"
#import "PaAudioSessionCoordinator.h"
#import "videobuffer/SherpaOnnx+VideoModule.h"

#include "SampleBufferAudioRenderer.h"
#include "VideoRegistry.h"
#include "codec/CodecTypes.h"
#include "preview/PreviewOptions.h"
#include "preview/PreviewPlayer.h"
#include "preview/PreviewTime.h"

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
using sherpa_onnx::video::preview::MsValue;
using sherpa_onnx::video::preview::UsFromMs;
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

// Milliseconds with the microseconds kept, as the events, the snapshot and Android.
NSDictionary *SeekOutcomeDict(const PreviewSeekOutcome &o) {
  return @{
    @"status" : @(o.result),
    @"requestedMs" : @(MsValue(o.requestedUs)),
    @"actualMs" : @(MsValue(o.actualUs)),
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
// The observer exists while at least one preview does.
id gBackgroundObserver = nil;
// Like Android's audio focus loss: an audio session interruption (a call, an
// alarm, another app's sound) pauses the previews that play sound and emits
// audioInterrupted { reason: 'sessionInterruption' }.
id gInterruptionObserver = nil;

void InstallBackgroundObserver() {
  @synchronized([UIApplication class]) {
    if (gBackgroundObserver != nil) return;
    gBackgroundObserver = [[NSNotificationCenter defaultCenter]
        addObserverForName:UIApplicationDidEnterBackgroundNotification
                    object:nil
                     queue:[NSOperationQueue mainQueue]
                usingBlock:^(NSNotification *) {
                  PreviewRegistry::Instance().NotifyAppBackground();
                }];
    gInterruptionObserver = [[NSNotificationCenter defaultCenter]
        addObserverForName:AVAudioSessionInterruptionNotification
                    object:nil
                     queue:[NSOperationQueue mainQueue]
                usingBlock:^(NSNotification *note) {
                  NSNumber *type = note.userInfo[AVAudioSessionInterruptionTypeKey];
                  if (type != nil &&
                      type.unsignedIntegerValue == AVAudioSessionInterruptionTypeBegan) {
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
  PreviewPlayerOptions popts = ParsePreviewCreateOptions(OptionsJson(options), info);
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
              positionMs:(double)positionMs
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
  // Fractional milliseconds rounded once to µs (as on Android).
  const int64_t tUs = UsFromMs(positionMs);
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

- (void)videoPreviewSnapshot:(NSString *)playerId
                     resolve:(RCTPromiseResolveBlock)resolve
                      reject:(RCTPromiseRejectBlock)reject {
  auto p = PreviewRegistry::Instance().Get(playerId ? [playerId UTF8String] : "");
  if (!p) {
    reject(@"VIDEO_PREVIEW_NOT_FOUND", @"player not found", nil);
    return;
  }
  resolve(JsonToId([NSString stringWithUTF8String:p->SnapshotJson().c_str()]));
}

// Fault injection for the example app's device checks (not exported by the package).
- (void)videoPreviewTestFailAudioOutput:(NSString *)playerId
                                afterMs:(double)afterMs
                                resolve:(RCTPromiseResolveBlock)resolve
                                 reject:(RCTPromiseRejectBlock)reject {
  auto p = PreviewRegistry::Instance().Get(playerId ? [playerId UTF8String] : "");
  if (!p) {
    reject(@"VIDEO_PREVIEW_NOT_FOUND", @"player not found", nil);
    return;
  }
  p->FailAudioOutputAfter(static_cast<int64_t>(afterMs));
  resolve(nil);
}

- (void)releaseVideoPreviewPlayer:(NSString *)playerId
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
