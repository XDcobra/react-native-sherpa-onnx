#import <React/RCTBridgeModule.h>
#import <React/RCTBridgeMethod.h>
#import <AVFoundation/AVFoundation.h>
#import <UIKit/UIKit.h>

@interface CpuInfo : NSObject <RCTBridgeModule>
@end

@implementation CpuInfo

RCT_EXPORT_MODULE(CpuInfo)

RCT_EXPORT_METHOD(getCpuCoreCount:(RCTPromiseResolveBlock)resolve
                  reject:(RCTPromiseRejectBlock)reject)
{
  NSInteger count = [[NSProcessInfo processInfo] processorCount];
  resolve(@(count));
}

@end

// S4 readout: tracks of a file as AVPlayer sees them and whether each legible
// (subtitle) option can be selected. Lives in this file so the example project
// file does not change; the SDK has no player of its own.
@interface PlayerProbe : NSObject <RCTBridgeModule>
@end

@implementation PlayerProbe

RCT_EXPORT_MODULE(PlayerProbe)

static NSString *FourCC(FourCharCode code) {
  char c[5] = {(char)(code >> 24), (char)(code >> 16), (char)(code >> 8), (char)code, 0};
  return [NSString stringWithUTF8String:c] ?: @"";
}

RCT_EXPORT_METHOD(describeTracks:(NSString *)path
                  resolve:(RCTPromiseResolveBlock)resolve
                  reject:(RCTPromiseRejectBlock)reject)
{
  NSURL *url = [NSURL fileURLWithPath:path];
  AVURLAsset *asset = [AVURLAsset URLAssetWithURL:url options:nil];
  [asset loadValuesAsynchronouslyForKeys:@[ @"tracks", @"playable",
                                                @"availableMediaCharacteristicsWithMediaSelectionOptions" ] completionHandler:^{
    NSError *error = nil;
    if ([asset statusOfValueForKey:@"tracks" error:&error] != AVKeyValueStatusLoaded) {
      reject(@"PLAYER_PROBE_ERROR", error.localizedDescription ?: @"tracks not loaded", error);
      return;
    }
    NSMutableArray *tracks = [NSMutableArray array];
    for (AVAssetTrack *track in asset.tracks) {
      NSMutableArray *subtypes = [NSMutableArray array];
      for (id desc in track.formatDescriptions) {
        CMFormatDescriptionRef fd = (__bridge CMFormatDescriptionRef)desc;
        [subtypes addObject:FourCC(CMFormatDescriptionGetMediaSubType(fd))];
      }
      [tracks addObject:@{
        @"id" : @(track.trackID),
        @"mediaType" : track.mediaType ?: @"",
        @"subtype" : [subtypes componentsJoinedByString:@","],
        @"language" : track.languageCode ?: @"",
        @"enabled" : @(track.enabled),
      }];
    }

    AVMediaSelectionGroup *legible =
        [asset mediaSelectionGroupForMediaCharacteristic:AVMediaCharacteristicLegible];
    AVPlayerItem *item = [AVPlayerItem playerItemWithAsset:asset];
    NSMutableArray *options = [NSMutableArray array];
    for (AVMediaSelectionOption *option in legible.options) {
      [item selectMediaOption:option inMediaSelectionGroup:legible];
      AVMediaSelectionOption *now =
          [item.currentMediaSelection selectedMediaOptionInMediaSelectionGroup:legible];
      [options addObject:@{
        @"displayName" : option.displayName ?: @"",
        @"language" : option.locale.localeIdentifier ?: @"",
        @"mediaType" : option.mediaType ?: @"",
        @"selectable" : @(now == option),
      }];
    }
    resolve(@{
      @"player" : @"AVPlayerItem",
      @"playable" : @(asset.playable),
      @"tracks" : tracks,
      @"legibleOptions" : options,
    });
  }];
}

@end

// E14 test trigger: posts the same notification the OS posts on a memory
// warning, so the SDK's observer runs its real path. The Simulator's
// "Simulate Memory Warning" does the same from the menu.
@interface MemoryProbe : NSObject <RCTBridgeModule>
@end

@implementation MemoryProbe

RCT_EXPORT_MODULE(MemoryProbe)

RCT_EXPORT_METHOD(postMemoryWarning)
{
  dispatch_async(dispatch_get_main_queue(), ^{
    [[NSNotificationCenter defaultCenter]
        postNotificationName:UIApplicationDidReceiveMemoryWarningNotification
                      object:[UIApplication sharedApplication]];
  });
}

@end
