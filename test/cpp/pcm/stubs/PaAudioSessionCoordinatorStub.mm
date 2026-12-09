/**
 * Host-test stand-in for PaAudioSessionCoordinator: the real one needs UIKit and the app's audio
 * session. Records nothing; every call the PCM player registry makes is a no-op.
 */
#import "../../../../ios/audio/session/PaAudioSessionCoordinator.h"

@implementation PaAudioSessionCoordinator

+ (instancetype)shared {
  static PaAudioSessionCoordinator *instance;
  static dispatch_once_t once;
  dispatch_once(&once, ^{
    instance = [[PaAudioSessionCoordinator alloc] init];
  });
  return instance;
}

- (void)acquireIntent:(PaAudioSessionIntent *)intent {
}

- (BOOL)acquireIntent:(PaAudioSessionIntent *)intent error:(NSError **)error {
  return YES;
}

- (void)releaseIntent:(NSString *)ownerId {
}

@end
