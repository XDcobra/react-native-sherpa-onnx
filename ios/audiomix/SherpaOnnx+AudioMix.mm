// Native audio mixer (E21): the iOS bridge. Plans arrive in the flat wire form
// (numbers + strings); file sources are resolved to paths here, everything
// else happens in the shared C++ mixer (android/src/main/cpp/video/mix).

#import <UIKit/UIKit.h>

#import "SherpaOnnx.h"
#import "PaAudioSessionCoordinator.h"
#import "../fileio/FileIOResolver.h"

#include "../videobuffer/preview/SampleBufferAudioRenderer.h"
#include "mix/MixBridge.h"
#include "mix/MixFileDecode.h"

#include <memory>
#include <string>
#include <vector>

using sherpa_onnx::video::preview::SampleBufferAudioRenderer;
using sherpa_onnx::video::preview::SynchronizerClock;
namespace mixbridge = sherpa_onnx::video::mix::bridge;

namespace {

dispatch_queue_t MixQueue() {
  static dispatch_queue_t q;
  static dispatch_once_t once;
  dispatch_once(&once, ^{
    q = dispatch_queue_create("com.sherpaonnx.audiomix", DISPATCH_QUEUE_SERIAL);
    sherpa_onnx::video::mix::InstallMixFileDecoder();
  });
  return q;
}

id JsonToId(const std::string &json) {
  NSData *data = [NSData dataWithBytes:json.data() length:json.size()];
  id obj = [NSJSONSerialization JSONObjectWithData:data options:0 error:nil];
  return obj ?: @{};
}

// iOS suspends an app without the `audio` background mode in the background: a
// playing live output holds there and, when the app is back, is fed again from
// its position and plays on (see MixPlayer::AppBackground / AppForeground).
// Installed with the first live output, for the app's lifetime.
void InstallMixLifecycleObservers() {
  static dispatch_once_t once;
  dispatch_once(&once, ^{
    NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
    [nc addObserverForName:UIApplicationDidEnterBackgroundNotification
                    object:nil
                     queue:[NSOperationQueue mainQueue]
                usingBlock:^(NSNotification *) {
                  if (![PaAudioSessionCoordinator appPlaysAudioInBackground]) {
                    mixbridge::NotifyAppBackground();
                  }
                }];
    [nc addObserverForName:UIApplicationWillEnterForegroundNotification
                    object:nil
                     queue:[NSOperationQueue mainQueue]
                usingBlock:^(NSNotification *) { mixbridge::NotifyAppForeground(); }];
  });
}

/** Resolves or rejects with the `errorCode` a bridge call returned. */
void Settle(const std::string &json, RCTPromiseResolveBlock resolve,
            RCTPromiseRejectBlock reject) {
  NSDictionary *d = JsonToId(json);
  NSString *code = [d isKindOfClass:[NSDictionary class]] ? d[@"errorCode"] : nil;
  if (code.length > 0) {
    reject(code, d[@"message"] ?: code, nil);
  } else {
    resolve(d);
  }
}

struct WirePlan {
  std::vector<double> numbers;
  std::vector<std::string> strings;
  std::vector<std::string> temps;
};

/** Reads the plan object; file sources become local paths (temp copies for streams). */
bool ReadPlan(NSDictionary *plan, WirePlan *out, NSString **code, NSString **message) {
  NSArray *numbers = [plan[@"numbers"] isKindOfClass:[NSArray class]] ? plan[@"numbers"] : nil;
  NSArray *strings = [plan[@"strings"] isKindOfClass:[NSArray class]] ? plan[@"strings"] : nil;
  if (numbers == nil || strings == nil) {
    *code = @"AUDIO_MIX_INVALID_PLAN";
    *message = @"plan wire arrays missing";
    return false;
  }
  for (id n in numbers) out->numbers.push_back([n doubleValue]);
  for (id s in strings) {
    out->strings.push_back([s isKindOfClass:[NSString class]] ? [s UTF8String] : "");
  }
  NSArray *files = [plan[@"files"] isKindOfClass:[NSArray class]] ? plan[@"files"] : @[];
  NSArray *at = [plan[@"fileStringIndices"] isKindOfClass:[NSArray class]]
                    ? plan[@"fileStringIndices"]
                    : @[];
  for (NSUInteger k = 0; k < files.count && k < at.count; ++k) {
    const NSInteger idx = [at[k] integerValue];
    if (idx < 0 || idx >= (NSInteger)out->strings.size()) continue;
    NSString *errCode = nil;
    NSString *errMsg = nil;
    FileIOReadHandle *h = [FileIOResolver resolveSource:files[k] error:&errCode message:&errMsg];
    if (h == nil) {
      *code = errCode ?: @"AUDIO_MIX_SOURCE_FAILED";
      *message = errMsg ?: @"file source";
      return false;
    }
    NSString *path = nil;
    if (h.isFilePath) {
      path = h.filePath;
    } else {
      path = [NSTemporaryDirectory()
          stringByAppendingPathComponent:[NSString stringWithFormat:@"mix_src_%@",
                                                                    [[NSUUID UUID] UUIDString]]];
      NSOutputStream *os = [NSOutputStream outputStreamToFileAtPath:path append:NO];
      [os open];
      [h.stream open];
      uint8_t buf[65536];
      NSInteger n;
      while ((n = [h.stream read:buf maxLength:sizeof(buf)]) > 0) [os write:buf maxLength:n];
      [os close];
      [h.stream close];
      out->temps.push_back([path UTF8String]);
    }
    [h cleanup];
    // "<identity>\n<path>": the mixer caches on the identity, opens the path.
    out->strings[(size_t)idx] = out->strings[(size_t)idx] + "\n" + [path UTF8String];
  }
  return true;
}

void RemoveTemps(const WirePlan &p) {
  for (const auto &t : p.temps) {
    [[NSFileManager defaultManager] removeItemAtPath:[NSString stringWithUTF8String:t.c_str()]
                                               error:nil];
  }
}

}  // namespace

@implementation SherpaOnnx (AudioMix)

- (void)createAudioMixer:(NSDictionary *)plan
                 resolve:(RCTPromiseResolveBlock)resolve
                  reject:(RCTPromiseRejectBlock)reject {
  dispatch_async(MixQueue(), ^{
    WirePlan w;
    NSString *code = nil;
    NSString *message = nil;
    if (!ReadPlan(plan, &w, &code, &message)) {
      reject(code, message, nil);
      return;
    }
    const std::string json = mixbridge::Create(w.numbers, w.strings, "");
    RemoveTemps(w);
    Settle(json, resolve, reject);
  });
}

- (void)updateAudioMixer:(NSString *)mixerId
                    plan:(NSDictionary *)plan
                 resolve:(RCTPromiseResolveBlock)resolve
                  reject:(RCTPromiseRejectBlock)reject {
  const std::string mid = mixerId ? [mixerId UTF8String] : "";
  dispatch_async(MixQueue(), ^{
    WirePlan w;
    NSString *code = nil;
    NSString *message = nil;
    if (!ReadPlan(plan, &w, &code, &message)) {
      reject(code, message, nil);
      return;
    }
    const std::string json = mixbridge::Update(mid, w.numbers, w.strings);
    RemoveTemps(w);
    Settle(json, resolve, reject);
  });
}

- (void)renderAudioMixerToBuffer:(NSString *)mixerId
                          fromUs:(double)fromUs
                            toUs:(double)toUs
                         resolve:(RCTPromiseResolveBlock)resolve
                          reject:(RCTPromiseRejectBlock)reject {
  const std::string mid = mixerId ? [mixerId UTF8String] : "";
  dispatch_async(MixQueue(), ^{
    Settle(mixbridge::RenderToBuffer(mid, (int64_t)fromUs, (int64_t)toUs, ""), resolve,
           reject);
  });
}

- (void)measureAudioMixer:(NSString *)mixerId
                   ranges:(NSArray *)ranges
                  resolve:(RCTPromiseResolveBlock)resolve
                   reject:(RCTPromiseRejectBlock)reject {
  const std::string mid = mixerId ? [mixerId UTF8String] : "";
  std::vector<int64_t> r;
  for (id v in ranges) r.push_back((int64_t)[v doubleValue]);
  dispatch_async(MixQueue(), ^{
    Settle(mixbridge::Measure(mid, r), resolve, reject);
  });
}

- (void)audioMixerCommand:(NSString *)mixerId
                  command:(NSString *)command
                      arg:(double)arg
                  resolve:(RCTPromiseResolveBlock)resolve
                   reject:(RCTPromiseRejectBlock)reject {
  const std::string mid = mixerId ? [mixerId UTF8String] : "";
  const std::string cmd = command ? [command UTF8String] : "";
  if (!mixbridge::HasPlayer(mid) && cmd == "play") {
    NSDictionary *st = JsonToId(mixbridge::StatusJson(mid));
    if ([st[@"errorCode"] length] > 0) {
      reject(st[@"errorCode"], st[@"message"], nil);
      return;
    }
    auto out = std::make_unique<SampleBufferAudioRenderer>();
    // Open() creates the synchronizer the clock follows.
    const int rate = [st[@"sampleRate"] intValue];
    const int channels = [st[@"channels"] intValue];
    (void)out->Open(rate, channels);
    auto clock = std::make_unique<SynchronizerClock>(out->synchronizer());
    NSString *owner = [NSString stringWithFormat:@"mix:%s", mid.c_str()];
    [[PaAudioSessionCoordinator shared]
        acquireIntent:[PaAudioSessionIntent intentWithOwnerId:owner
                                                   needsInput:NO
                                                  needsOutput:YES]];
    NSDictionary *opened = JsonToId(mixbridge::OpenPlayer(mid, std::move(out), std::move(clock)));
    if ([opened[@"errorCode"] length] > 0) {
      [[PaAudioSessionCoordinator shared] releaseIntent:owner];
      reject(opened[@"errorCode"], opened[@"message"], nil);
      return;
    }
    InstallMixLifecycleObservers();
  }
  Settle(mixbridge::Command(mid, cmd, arg), resolve, reject);
}

- (void)getAudioMixerStatus:(NSString *)mixerId
                    resolve:(RCTPromiseResolveBlock)resolve
                     reject:(RCTPromiseRejectBlock)reject {
  Settle(mixbridge::StatusJson(mixerId ? [mixerId UTF8String] : ""), resolve, reject);
}

- (void)attachAudioMixerToPreview:(NSString *)mixerId
                         playerId:(NSString *)playerId
                          resolve:(RCTPromiseResolveBlock)resolve
                           reject:(RCTPromiseRejectBlock)reject {
  const std::string mid = mixerId ? [mixerId UTF8String] : "";
  const std::string pid = playerId ? [playerId UTF8String] : "";
  NSString *owner = [NSString stringWithFormat:@"mix:%s", mid.c_str()];
  [[PaAudioSessionCoordinator shared] releaseIntent:owner];
  Settle(mixbridge::AttachPreview(mid, pid), resolve, reject);
}

- (void)destroyAudioMixer:(NSString *)mixerId
                  resolve:(RCTPromiseResolveBlock)resolve
                   reject:(RCTPromiseRejectBlock)reject {
  const std::string mid = mixerId ? [mixerId UTF8String] : "";
  dispatch_async(MixQueue(), ^{
    (void)mixbridge::Release(mid);
    NSString *owner = [NSString stringWithFormat:@"mix:%s", mid.c_str()];
    [[PaAudioSessionCoordinator shared] releaseIntent:owner];
    resolve(nil);
  });
}

@end
