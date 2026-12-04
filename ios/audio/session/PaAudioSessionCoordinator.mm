/**
 * PaAudioSessionCoordinator.mm — Single owner for AVAudioSession in pipeline audio.
 *
 * Feature code (mic, PCM player) registers intents; the coordinator computes
 * the target session profile and applies category/mode/options/activation only on delta.
 */

#import "PaAudioSessionCoordinator.h"
#import <AVFoundation/AVFoundation.h>
#import <React/RCTLog.h>
#import <UIKit/UIKit.h>
#import <stdatomic.h>

static NSString *const kLogTag = @"PaAudioSessionCoordinator";

// ── Intent ──────────────────────────────────────────────────────────────────

@implementation PaAudioSessionIntent

+ (instancetype)intentWithOwnerId:(NSString *)ownerId
                       needsInput:(BOOL)needsInput
                      needsOutput:(BOOL)needsOutput {
  PaAudioSessionIntent *intent = [[PaAudioSessionIntent alloc] init];
  intent.ownerId = ownerId;
  intent.needsInput = needsInput;
  intent.needsOutput = needsOutput;
  return intent;
}

@end

// ── Policy ──────────────────────────────────────────────────────────────────

@implementation PaAudioSessionPolicy

- (instancetype)init {
  self = [super init];
  if (self) {
    _keepActiveWhenIdle = NO;
    _preferBluetoothForDuplex = YES;
    _defaultToSpeakerWhenDuplex = YES;
  }
  return self;
}

- (id)copyWithZone:(NSZone *)zone {
  PaAudioSessionPolicy *copy = [[PaAudioSessionPolicy alloc] init];
  copy.keepActiveWhenIdle = _keepActiveWhenIdle;
  copy.preferBluetoothForDuplex = _preferBluetoothForDuplex;
  copy.defaultToSpeakerWhenDuplex = _defaultToSpeakerWhenDuplex;
  copy.preferredInputDeviceId = _preferredInputDeviceId;
  copy.preferredOutputDeviceId = _preferredOutputDeviceId;
  return copy;
}

@end

// ── Coordinator ─────────────────────────────────────────────────────────────

@interface PaAudioSessionCoordinator ()
@property (nonatomic, strong) dispatch_queue_t serialQueue;
@property (nonatomic, strong) NSMutableDictionary<NSString *, PaAudioSessionIntent *> *owners;
@property (nonatomic, strong) PaAudioSessionPolicy *policy;
@property (nonatomic, assign) PaAudioProfile lastAppliedProfile;
@property (nonatomic, assign) BOOL observersRegistered;
// What the coordinator last applied to AVAudioSession (serial queue only). Reconcile
// compares the desired configuration against this and the live session and only calls
// AVAudioSession where they differ.
@property (nonatomic, assign) BOOL appliedActive;
@property (nonatomic, copy, nullable) NSString *appliedRoutePrefKey;
@property (nonatomic, assign) BOOL routeChangePending;
@property (nonatomic, assign) BOOL routePrefDirty;
@property (nonatomic, assign) CFAbsoluteTime driftWindowStart;
@property (nonatomic, assign) NSInteger driftReapplies;
@property (nonatomic, copy, nullable) PaSessionEventHandler sessionEventHandler;
@property (atomic, assign) BOOL interrupted;
@property (nonatomic, assign) BOOL routeNotifyPending;
@property (nonatomic, strong, nullable) NSError *lastRoutePrefError;
@end

static _Atomic uint32_t gRouteChangeCount = 0;      // notifications received
static _Atomic uint32_t gRouteChangeReconciles = 0; // notifications that led to a reconcile
static _Atomic uint32_t gSessionCalls = 0;          // setCategory/setActive/override/preferred calls

@implementation PaAudioSessionCoordinator

+ (instancetype)shared {
  static PaAudioSessionCoordinator *instance;
  static dispatch_once_t onceToken;
  dispatch_once(&onceToken, ^{
    instance = [[PaAudioSessionCoordinator alloc] initPrivate];
  });
  return instance;
}

+ (BOOL)appPlaysAudioInBackground {
  static BOOL plays = NO;
  static dispatch_once_t onceToken;
  dispatch_once(&onceToken, ^{
    id modes = [[NSBundle mainBundle] objectForInfoDictionaryKey:@"UIBackgroundModes"];
    plays = [modes isKindOfClass:[NSArray class]] && [modes containsObject:@"audio"];
  });
  return plays;
}

- (instancetype)initPrivate {
  self = [super init];
  if (self) {
    _serialQueue = dispatch_queue_create("com.sherpaonnx.audio.session.coordinator", DISPATCH_QUEUE_SERIAL);
    _owners = [NSMutableDictionary new];
    _policy = [[PaAudioSessionPolicy alloc] init];
    _lastAppliedProfile = PaAudioProfileInactive;
    _observersRegistered = NO;
    [self registerObservers];
  }
  return self;
}

#pragma mark - Session events

- (void)setSessionEventHandler:(PaSessionEventHandler)handler {
  dispatch_sync(_serialQueue, ^{
    self->_sessionEventHandler = [handler copy];
  });
}

// Delivers an event off the serial queue so the handler can call back into the coordinator.
- (void)postEvent:(PaSessionEventKind)kind info:(NSDictionary *)info {
  PaSessionEventHandler handler = _sessionEventHandler;
  if (!handler) return;
  dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
    handler(kind, info ?: @{});
  });
}

// One RouteSettled event after the route stopped moving, whatever caused the change. It only
// reports; observers never get a reason to touch AVAudioSession from it.
// Serial queue only.
- (void)scheduleRouteSettledNotifyInternal {
  if (_routeNotifyPending || !_sessionEventHandler) return;
  _routeNotifyPending = YES;
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 300 * NSEC_PER_MSEC), _serialQueue, ^{
    self.routeNotifyPending = NO;
    [self postEvent:PaSessionEventRouteSettled info:nil];
  });
}

#pragma mark - Observers

- (void)registerObservers {
  if (_observersRegistered) return;
  _observersRegistered = YES;

  NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
  [nc addObserver:self
         selector:@selector(handleRouteChange:)
             name:AVAudioSessionRouteChangeNotification
           object:nil];
  [nc addObserver:self
         selector:@selector(handleInterruption:)
             name:AVAudioSessionInterruptionNotification
           object:nil];
  [nc addObserver:self
         selector:@selector(handleMediaServicesReset:)
             name:AVAudioSessionMediaServicesWereResetNotification
           object:nil];
  [nc addObserver:self
         selector:@selector(handleAppDidBecomeActive:)
             name:UIApplicationDidBecomeActiveNotification
           object:nil];
}

- (void)unregisterObservers {
  if (!_observersRegistered) return;
  _observersRegistered = NO;
  [[NSNotificationCenter defaultCenter] removeObserver:self];
}

// Route changes the SDK itself causes (setCategory, overrideOutputAudioPort, setPreferredInput,
// setActive) or that only report a configuration update must not trigger another reconcile:
// each reconcile call can post one of these again, which made a feedback loop that kept
// mediaserverd busy and starved the app.
static BOOL PaRouteChangeReasonIsSelfCaused(AVAudioSessionRouteChangeReason reason) {
  switch (reason) {
    case AVAudioSessionRouteChangeReasonCategoryChange:
    case AVAudioSessionRouteChangeReasonOverride:
    case AVAudioSessionRouteChangeReasonRouteConfigurationChange:
      return YES;
    default:
      return NO;
  }
}

static const NSTimeInterval kDriftWindowSeconds = 3.0;
static const NSInteger kDriftMaxReapplies = 3;
static const int64_t kRouteChangeCoalesceNs = 200 * NSEC_PER_MSEC;

- (void)handleRouteChange:(NSNotification *)notification {
  // Runs on the posting thread. Nothing here touches AVAudioSession.
  NSNumber *reasonValue = notification.userInfo[AVAudioSessionRouteChangeReasonKey];
  AVAudioSessionRouteChangeReason reason =
      (AVAudioSessionRouteChangeReason)[reasonValue unsignedIntegerValue];
  uint32_t n = atomic_fetch_add(&gRouteChangeCount, 1) + 1;
  BOOL inputSetChanged = (reason == AVAudioSessionRouteChangeReasonNewDeviceAvailable ||
                          reason == AVAudioSessionRouteChangeReasonOldDeviceUnavailable);
  dispatch_async(_serialQueue, ^{
    [self scheduleRouteSettledNotifyInternal];
    if (inputSetChanged) [self postEvent:PaSessionEventAvailableInputsChanged info:nil];
  });
  if (PaRouteChangeReasonIsSelfCaused(reason)) {
    // Normally our own call. Only when another component changed the category away from
    // what the owners need (the live category differs) is a bounded re-apply worthwhile.
    dispatch_async(_serialQueue, ^{
      if (![self sessionDriftedInternal]) {
        NSLog(@"[%@] route change #%u reason=%lu ignored (matches wanted config)", kLogTag, n, (unsigned long)reason);
        return;
      }
      CFAbsoluteTime now = CFAbsoluteTimeGetCurrent();
      if (now - self.driftWindowStart > kDriftWindowSeconds) {
        self.driftWindowStart = now;
        self.driftReapplies = 0;
      }
      if (self.driftReapplies >= kDriftMaxReapplies) {
        NSLog(@"[%@] route change #%u reason=%lu: category was changed by another component, re-apply budget used up", kLogTag, n, (unsigned long)reason);
        return;
      }
      self.driftReapplies++;
      NSLog(@"[%@] route change #%u reason=%lu: category was changed by another component, re-applying (%ld/%d)", kLogTag, n, (unsigned long)reason, (long)self.driftReapplies, kDriftMaxReapplies);
      [self reconcileInternal];
    });
    return;
  }
  // Devices appeared or vanished: the preferred input/output may now be selectable or lost.
  BOOL deviceSetChanged = (reason == AVAudioSessionRouteChangeReasonNewDeviceAvailable ||
                           reason == AVAudioSessionRouteChangeReasonOldDeviceUnavailable);
  dispatch_async(_serialQueue, ^{
    if (deviceSetChanged) self.routePrefDirty = YES;
    if (self.routeChangePending) {
      NSLog(@"[%@] route change #%u reason=%lu coalesced", kLogTag, n, (unsigned long)reason);
      return;
    }
    self.routeChangePending = YES;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, kRouteChangeCoalesceNs), self.serialQueue, ^{
      self.routeChangePending = NO;
      uint32_t r = atomic_fetch_add(&gRouteChangeReconciles, 1) + 1;
      NSLog(@"[%@] route change #%u reason=%lu reconcile #%u (session calls so far: %u)", kLogTag, n,
            (unsigned long)reason, r, (unsigned)atomic_load(&gSessionCalls));
      [self reconcileInternal];
    });
  });
}

- (void)handleInterruption:(NSNotification *)notification {
  NSNumber *typeValue = notification.userInfo[AVAudioSessionInterruptionTypeKey];
  if (!typeValue) return;

  AVAudioSessionInterruptionType type = (AVAudioSessionInterruptionType)[typeValue unsignedIntegerValue];
  if (type == AVAudioSessionInterruptionTypeBegan) {
    self.interrupted = YES;
    // The system deactivated the session: the next reconcile has to activate it again.
    dispatch_async(_serialQueue, ^{
      self.appliedActive = NO;
      [self postEvent:PaSessionEventInterruptionBegan info:nil];
    });
  } else if (type == AVAudioSessionInterruptionTypeEnded) {
    NSNumber *optionsValue = notification.userInfo[AVAudioSessionInterruptionOptionKey];
    BOOL shouldResume = ([optionsValue unsignedIntegerValue] & AVAudioSessionInterruptionOptionShouldResume) != 0;
    self.interrupted = NO;
    dispatch_async(_serialQueue, ^{
      NSLog(@"[%@] interruption ended (shouldResume=%d), reconciling", kLogTag, shouldResume);
      self.appliedActive = NO;
      [self reconcileInternal];
      [self postEvent:PaSessionEventInterruptionEnded info:@{@"shouldResume": @(shouldResume)}];
    });
  }
}

- (void)handleMediaServicesReset:(NSNotification *)notification {
  dispatch_async(_serialQueue, ^{
    NSLog(@"[%@] media services were reset, re-applying session", kLogTag);
    self.appliedActive = NO;
    self.appliedRoutePrefKey = nil;
    self.lastAppliedProfile = PaAudioProfileInactive;
    self.interrupted = NO;
    NSError *error = nil;
    BOOL ok = [self reconcileInternalWithError:&error];
    [self postEvent:PaSessionEventMediaServicesReset info:@{@"sessionOk": @(ok)}];
  });
}

- (void)handleAppDidBecomeActive:(NSNotification *)notification {
  dispatch_async(_serialQueue, ^{
    // The system may have deactivated the session while in the background (one activation per
    // foreground transition, not per route change).
    self.appliedActive = NO;
    [self reconcileInternal];
  });
}

#pragma mark - Owner Lifecycle

- (void)acquireIntent:(PaAudioSessionIntent *)intent {
  dispatch_sync(_serialQueue, ^{
    self.owners[intent.ownerId] = intent;
    [self reconcileInternal];
  });
}

- (BOOL)acquireIntent:(PaAudioSessionIntent *)intent error:(NSError *__autoreleasing *)error {
  __block BOOL ok = YES;
  __block NSError *failure = nil;
  dispatch_sync(_serialQueue, ^{
    self.owners[intent.ownerId] = intent;
    ok = [self reconcileInternalWithError:&failure];
  });
  if (!ok && error) *error = failure;
  return ok;
}

- (BOOL)reactivateWithError:(NSError *__autoreleasing *)error {
  __block BOOL ok = YES;
  __block NSError *failure = nil;
  dispatch_sync(_serialQueue, ^{
    NSError *offError = nil;
    // Failure here is tolerated: the session may already be inactive.
    [[AVAudioSession sharedInstance] setActive:NO
                                   withOptions:AVAudioSessionSetActiveOptionNotifyOthersOnDeactivation
                                         error:&offError];
    if (offError) {
      RCTLogInfo(@"%@: reactivate setActive NO: %@ (%ld)", kLogTag, offError.localizedDescription, (long)offError.code);
    }
    atomic_fetch_add(&gSessionCalls, 1);
    self.appliedActive = NO;
    self.appliedRoutePrefKey = nil;
    ok = [self reconcileInternalWithError:&failure];
  });
  if (!ok && error) *error = failure;
  return ok;
}

- (void)releaseIntent:(NSString *)ownerId {
  dispatch_sync(_serialQueue, ^{
    [self.owners removeObjectForKey:ownerId];
    [self reconcileInternal];
  });
}

#pragma mark - Policy

- (BOOL)configurePolicy:(PaAudioSessionPolicy *)policy error:(NSError *__autoreleasing *)error {
  __block BOOL ok = YES;
  dispatch_sync(_serialQueue, ^{
    self.policy = [policy copy];
    ok = [self reconcileInternal];
  });
  return ok;
}

#pragma mark - Route Preference

- (BOOL)setRoutePreferenceInput:(NSString *)inputId
                         output:(NSString *)outputId
                          error:(NSError *__autoreleasing *)error {
  __block BOOL ok = YES;
  __block NSError *prefError = nil;
  dispatch_sync(_serialQueue, ^{
    self.policy.preferredInputDeviceId = inputId;
    self.policy.preferredOutputDeviceId = outputId;
    self.lastRoutePrefError = nil;
    ok = [self reconcileInternal];
    prefError = self.lastRoutePrefError;
    [self scheduleRouteSettledNotifyInternal];
  });
  if (prefError) {
    if (error) *error = prefError;
    return NO;
  }
  return ok;
}

- (void)clearRoutePreference {
  dispatch_sync(_serialQueue, ^{
    self.policy.preferredInputDeviceId = nil;
    self.policy.preferredOutputDeviceId = nil;
    [self reconcileInternal];
    [self scheduleRouteSettledNotifyInternal];
  });
}

- (NSString *)clearPreferredInput {
  __block NSString *dropped = nil;
  dispatch_sync(_serialQueue, ^{
    dropped = self.policy.preferredInputDeviceId;
    if (dropped == nil) return;
    self.policy.preferredInputDeviceId = nil;
    [self reconcileInternal];
    [self scheduleRouteSettledNotifyInternal];
  });
  return dropped;
}

#pragma mark - Snapshot

- (NSDictionary *)stateSnapshot {
  __block NSDictionary *snapshot;
  dispatch_sync(_serialQueue, ^{
    snapshot = [self buildSnapshotInternal];
  });
  return snapshot;
}

- (NSDictionary *)buildSnapshotInternal {
  NSUInteger micOwners = 0;
  NSUInteger pcmOwners = 0;
  for (PaAudioSessionIntent *intent in self.owners.allValues) {
    if (intent.needsInput) micOwners++;
    if (intent.needsOutput) pcmOwners++;
  }

  PaAudioProfile profile = [self computeProfileInternal];
  BOOL active = (profile != PaAudioProfileInactive) || self.policy.keepActiveWhenIdle;

  AVAudioSession *session = [AVAudioSession sharedInstance];
  AVAudioSessionRouteDescription *route = session.currentRoute;

  NSString * _Nullable currentInputId = route.inputs.firstObject.UID;
  NSString *currentOutputId = nil;
  AVAudioSessionPortDescription *outputPort = route.outputs.firstObject;
  if ([outputPort.portType isEqualToString:AVAudioSessionPortBuiltInSpeaker]) {
    currentOutputId = @"ios_builtin_speaker";
  } else if ([outputPort.portType isEqualToString:AVAudioSessionPortBuiltInReceiver]) {
    currentOutputId = @"ios_builtin_receiver";
  } else {
    currentOutputId = outputPort.UID;
  }

  NSString *profileStr;
  switch (profile) {
    case PaAudioProfilePlayback: profileStr = @"playback"; break;
    case PaAudioProfileDuplex:   profileStr = @"duplex"; break;
    default:                     profileStr = @"inactive"; break;
  }

  return @{
    @"active": @(active),
    @"profile": profileStr,
    @"activeMicOwners": @(micOwners),
    @"activePcmOwners": @(pcmOwners),
    @"preferredInputDeviceId": self.policy.preferredInputDeviceId ?: [NSNull null],
    @"preferredOutputDeviceId": self.policy.preferredOutputDeviceId ?: [NSNull null],
    @"currentInputDeviceId": currentInputId ?: [NSNull null],
    @"currentOutputDeviceId": currentOutputId ?: [NSNull null],
  };
}

#pragma mark - Reset

- (void)resetAll {
  dispatch_sync(_serialQueue, ^{
    [self.owners removeAllObjects];
    self.policy = [[PaAudioSessionPolicy alloc] init];
    self.lastAppliedProfile = PaAudioProfileInactive;
    self.appliedActive = NO;
    self.appliedRoutePrefKey = nil;

    NSError *error = nil;
    [[AVAudioSession sharedInstance] setActive:NO
                                   withOptions:AVAudioSessionSetActiveOptionNotifyOthersOnDeactivation
                                         error:&error];
    if (error) {
      RCTLogWarn(@"%@: resetAll setActive:NO failed: %@", kLogTag, error.localizedDescription);
    }
  });
}

#pragma mark - Internal: Reconcile

- (PaAudioProfile)computeProfileInternal {
  for (PaAudioSessionIntent *intent in self.owners.allValues) {
    if (intent.needsInput) return PaAudioProfileDuplex;
  }
  for (PaAudioSessionIntent *intent in self.owners.allValues) {
    if (intent.needsOutput) return PaAudioProfilePlayback;
  }
  return PaAudioProfileInactive;
}

- (void)getDesiredCategory:(AVAudioSessionCategory *)outCategory
                  options:(AVAudioSessionCategoryOptions *)outOptions
               forProfile:(PaAudioProfile)profile {
  AVAudioSessionCategoryOptions options = 0;
  if (profile == PaAudioProfileDuplex) {
    *outCategory = AVAudioSessionCategoryPlayAndRecord;
    if (self.policy.defaultToSpeakerWhenDuplex) {
      options |= AVAudioSessionCategoryOptionDefaultToSpeaker;
    }
    if (self.policy.preferBluetoothForDuplex) {
      options |= AVAudioSessionCategoryOptionAllowBluetooth;
      options |= AVAudioSessionCategoryOptionAllowBluetoothA2DP;
    }
  } else {
    *outCategory = AVAudioSessionCategoryPlayback;
  }
  *outOptions = options;
}

// YES when an owner needs the session but the live category/options are not the wanted ones.
- (BOOL)sessionDriftedInternal {
  PaAudioProfile profile = [self computeProfileInternal];
  if (profile == PaAudioProfileInactive || !self.appliedActive) return NO;
  AVAudioSessionCategory category = nil;
  AVAudioSessionCategoryOptions options = 0;
  [self getDesiredCategory:&category options:&options forProfile:profile];
  AVAudioSession *session = [AVAudioSession sharedInstance];
  return !([session.category isEqualToString:category] && session.categoryOptions == options);
}

- (BOOL)reconcileInternal {
  return [self reconcileInternalWithError:nil];
}

- (BOOL)reconcileInternalWithError:(NSError *__autoreleasing *)outError {
  PaAudioProfile profile = [self computeProfileInternal];

  AVAudioSession *session = [AVAudioSession sharedInstance];
  NSError *error = nil;

  switch (profile) {
    case PaAudioProfileDuplex:
    case PaAudioProfilePlayback: {
      AVAudioSessionCategory category = nil;
      AVAudioSessionCategoryOptions options = 0;
      [self getDesiredCategory:&category options:&options forProfile:profile];

      // Only touch the category when the live session differs from what is wanted.
      BOOL categoryMatches = [session.category isEqualToString:category] &&
                             [session.mode isEqualToString:AVAudioSessionModeDefault] &&
                             session.categoryOptions == options;
      if (!categoryMatches) {
        atomic_fetch_add(&gSessionCalls, 1);
        if (![session setCategory:category mode:AVAudioSessionModeDefault options:options error:&error]) {
          RCTLogWarn(@"%@: setCategory %@ failed: %@ (%ld)", kLogTag, category, error.localizedDescription, (long)error.code);
          if (outError) *outError = error;
          return NO;
        }
        self.appliedRoutePrefKey = nil;  // a category change resets overrides
      }
      // Never re-activate a session this coordinator already activated.
      if (!self.appliedActive || self.lastAppliedProfile == PaAudioProfileInactive) {
        atomic_fetch_add(&gSessionCalls, 1);
        if (![session setActive:YES withOptions:0 error:&error]) {
          RCTLogWarn(@"%@: setActive YES failed: %@ (%ld)", kLogTag, error.localizedDescription, (long)error.code);
          if (outError) *outError = error;
          return NO;
        }
        self.appliedActive = YES;
      }
      NSString *prefKey = [NSString stringWithFormat:@"%ld|%@|%@", (long)profile,
                           self.policy.preferredOutputDeviceId ?: @"", self.policy.preferredInputDeviceId ?: @""];
      if (self.routePrefDirty || ![prefKey isEqualToString:self.appliedRoutePrefKey]) {
        self.routePrefDirty = NO;
        [self applyRoutePreferenceInternal];
        self.appliedRoutePrefKey = prefKey;
      }
      break;
    }

    case PaAudioProfileInactive: {
      if (!self.policy.keepActiveWhenIdle && (self.appliedActive || self.lastAppliedProfile != PaAudioProfileInactive)) {
        atomic_fetch_add(&gSessionCalls, 1);
        if (![session setActive:NO
                    withOptions:AVAudioSessionSetActiveOptionNotifyOthersOnDeactivation
                          error:&error]) {
          // setActive:NO can fail if another audio session is active; this is expected.
          RCTLogInfo(@"%@: setActive NO failed (expected if other audio active): %@", kLogTag, error.localizedDescription);
        }
        self.appliedActive = NO;
        self.appliedRoutePrefKey = nil;
      }
      break;
    }
  }

  self.lastAppliedProfile = profile;
  return YES;
}

- (void)applyRoutePreferenceInternal {
  AVAudioSession *session = [AVAudioSession sharedInstance];
  NSError *error = nil;
  BOOL outputUsesPreferredInput = NO;

  // Output route preference
  NSString *outputPref = self.policy.preferredOutputDeviceId;
  if ([outputPref isEqualToString:@"ios_builtin_speaker"]) {
    atomic_fetch_add(&gSessionCalls, 1);
    [session overrideOutputAudioPort:AVAudioSessionPortOverrideSpeaker error:&error];
    if (error) {
      RCTLogWarn(@"%@: overrideOutputAudioPort speaker failed: %@", kLogTag, error.localizedDescription);
    }
  } else if ([outputPref isEqualToString:@"ios_builtin_receiver"]) {
    atomic_fetch_add(&gSessionCalls, 1);
    [session overrideOutputAudioPort:AVAudioSessionPortOverrideNone error:&error];
    if (error) {
      RCTLogWarn(@"%@: overrideOutputAudioPort none failed: %@", kLogTag, error.localizedDescription);
    }
  } else if (outputPref.length > 0) {
    // For non-built-in outputs (e.g. Bluetooth), we set preferred input which
    // triggers the audio route to switch (iOS routes output through the same
    // physical device as the preferred input for Bluetooth HFP).
    NSArray<AVAudioSessionPortDescription *> *inputs = session.availableInputs ?: @[];
    for (AVAudioSessionPortDescription *input in inputs) {
      if ([input.UID isEqualToString:outputPref]) {
        outputUsesPreferredInput = YES;
        atomic_fetch_add(&gSessionCalls, 1);
        [session setPreferredInput:input error:&error];
        if (error) {
          RCTLogWarn(@"%@: setPreferredInput for output %@ failed: %@", kLogTag, outputPref, error.localizedDescription);
        }
        atomic_fetch_add(&gSessionCalls, 1);
        [session overrideOutputAudioPort:AVAudioSessionPortOverrideNone error:nil];
        break;
      }
    }
  } else {
    atomic_fetch_add(&gSessionCalls, 1);
    [session overrideOutputAudioPort:AVAudioSessionPortOverrideNone error:&error];
    if (error) {
      RCTLogWarn(@"%@: clear output override failed: %@", kLogTag, error.localizedDescription);
    }
  }

  // Input route preference
  NSString *inputPref = self.policy.preferredInputDeviceId;
  if (inputPref.length > 0) {
    NSArray<AVAudioSessionPortDescription *> *inputs = session.availableInputs ?: @[];
    BOOL found = NO;
    for (AVAudioSessionPortDescription *input in inputs) {
      if ([input.UID isEqualToString:inputPref]) {
        found = YES;
        error = nil;
        atomic_fetch_add(&gSessionCalls, 1);
        if (![session setPreferredInput:input error:&error]) {
          RCTLogWarn(@"%@: setPreferredInput %@ failed: %@", kLogTag, inputPref, error.localizedDescription);
          self.lastRoutePrefError = error;
        }
        break;
      }
    }
    if (!found) {
      RCTLogWarn(@"%@: preferred input %@ is not available", kLogTag, inputPref);
      self.lastRoutePrefError = [NSError errorWithDomain:@"PaAudioSessionCoordinator"
                                                    code:1
                                                userInfo:@{NSLocalizedDescriptionKey:
                                                             [NSString stringWithFormat:@"Input device %@ is not available", inputPref]}];
    }
  } else if (!outputUsesPreferredInput) {
    error = nil;
    atomic_fetch_add(&gSessionCalls, 1);
    [session setPreferredInput:nil error:&error];
    if (error) {
      RCTLogWarn(@"%@: clear preferred input failed: %@", kLogTag, error.localizedDescription);
    }
  }
}

@end
