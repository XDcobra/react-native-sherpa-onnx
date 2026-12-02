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

// Policy
- (BOOL)configurePolicy:(PaAudioSessionPolicy *)policy error:(NSError *_Nullable *_Nullable)error;

// Route preference (global)
- (BOOL)setRoutePreferenceInput:(nullable NSString *)inputId
                         output:(nullable NSString *)outputId
                          error:(NSError *_Nullable *_Nullable)error;
- (void)clearRoutePreference;

// Snapshot (JSON-serializable for bridge)
- (NSDictionary *)stateSnapshot;

// Module teardown
- (void)resetAll;

@end

NS_ASSUME_NONNULL_END
