/**
 * PaAudioSessionCoordinator.h — Centralized AVAudioSession owner for pipeline audio.
 *
 * All mic/PCM feature code registers intents instead of directly manipulating AVAudioSession.
 * The coordinator computes the target profile (inactive/playback/duplex) and applies
 * category/mode/options/activation atomically. Thread-safe via serial dispatch queue.
 */

#pragma once

#import <Foundation/Foundation.h>

NS_ASSUME_NONNULL_BEGIN

typedef NS_ENUM(NSInteger, PaAudioProfile) {
  PaAudioProfileInactive = 0,
  PaAudioProfilePlayback,
  PaAudioProfileDuplex,
};

// ── Intent ──────────────────────────────────────────────────────────────────

@interface PaAudioSessionIntent : NSObject
@property (nonatomic, copy) NSString *ownerId;   // "mic" or "pcm:<playerId>"
@property (nonatomic, assign) BOOL needsInput;
@property (nonatomic, assign) BOOL needsOutput;
+ (instancetype)intentWithOwnerId:(NSString *)ownerId
                       needsInput:(BOOL)needsInput
                      needsOutput:(BOOL)needsOutput;
@end

// ── Policy ──────────────────────────────────────────────────────────────────

@interface PaAudioSessionPolicy : NSObject <NSCopying>
@property (nonatomic, assign) BOOL keepActiveWhenIdle;
@property (nonatomic, assign) BOOL preferBluetoothForDuplex;     // default YES
@property (nonatomic, assign) BOOL defaultToSpeakerWhenDuplex;   // default YES
@property (nonatomic, copy, nullable) NSString *preferredInputDeviceId;
@property (nonatomic, copy, nullable) NSString *preferredOutputDeviceId;
@end

// ── Session events ──────────────────────────────────────────────────────────

typedef NS_ENUM(NSInteger, PaSessionEventKind) {
  // The input route may have changed (device appeared or vanished, preferred input applied).
  // Posted once the route has settled; observers compare the live route against what they know.
  PaSessionEventRouteSettled = 0,
  // The set of available inputs changed (device added or removed).
  PaSessionEventAvailableInputsChanged,
  // The system interrupted the session (call, Siri, alarm, another app took the mic).
  PaSessionEventInterruptionBegan,
  // The interruption is over; info[@"shouldResume"] carries the system hint (NSNumber BOOL).
  PaSessionEventInterruptionEnded,
  // Media services were reset and the session was re-applied; info[@"sessionOk"] says whether
  // the session could be rebuilt. Audio queues created before the reset are invalid.
  PaSessionEventMediaServicesReset,
};

// Called on an arbitrary queue, never while the coordinator holds its serial queue, so the
// handler may call back into the coordinator.
typedef void (^PaSessionEventHandler)(PaSessionEventKind kind, NSDictionary *info);

// ── Coordinator ─────────────────────────────────────────────────────────────

@interface PaAudioSessionCoordinator : NSObject

+ (instancetype)shared;

// Whether the app plays sound in the background (`UIBackgroundModes` has `audio`).
// Without it iOS suspends the app soon after it went to the background.
+ (BOOL)appPlaysAudioInBackground;

// Owner lifecycle
- (void)acquireIntent:(PaAudioSessionIntent *)intent;
- (void)releaseIntent:(NSString *)ownerId;

// Same as acquireIntent:, but reports a failed category/activation step (with the
// underlying NSError, whose code is the OSStatus) instead of only logging it.
- (BOOL)acquireIntent:(PaAudioSessionIntent *)intent error:(NSError *_Nullable *_Nullable)error;

// Deactivates and re-applies the session for the current owners. The documented remedy
// before retrying a capture start that failed with a transient session status.
- (BOOL)reactivateWithError:(NSError *_Nullable *_Nullable)error;

// Observer for interruption / route / media-services events (nil removes it).
- (void)setSessionEventHandler:(nullable PaSessionEventHandler)handler;

// YES between an interruption's begin and end notification. Safe from any thread.
@property (atomic, readonly) BOOL interrupted;

// Policy
- (BOOL)configurePolicy:(PaAudioSessionPolicy *)policy error:(NSError *_Nullable *_Nullable)error;

// Route preference (global)
- (BOOL)setRoutePreferenceInput:(nullable NSString *)inputId
                         output:(nullable NSString *)outputId
                          error:(NSError *_Nullable *_Nullable)error;
- (void)clearRoutePreference;
/// Drops only the preferred input (the output preference stays) and returns the dropped id, or nil
/// when none was set. Used when a preferred input delivered no audio.
- (nullable NSString *)clearPreferredInput;

// Snapshot (JSON-serializable for bridge)
- (NSDictionary *)stateSnapshot;

// Module teardown
- (void)resetAll;

@end

NS_ASSUME_NONNULL_END
