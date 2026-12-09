/**
 * PcmPlayerRegistry.h — Standalone PCM player registry (decoupled from TtsInstanceState).
 */

#pragma once

#import <AVFoundation/AVFoundation.h>

#include <atomic>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

struct PcmPlayerSession : std::enable_shared_from_this<PcmPlayerSession> {
    std::string playerId;
    std::string bufferId;
    int32_t sampleRate = 0;
    int32_t channels = 1;
    __strong AVAudioEngine *audioEngine = nil;
    __strong AVAudioPlayerNode *playerNode = nil;
    __strong AVAudioFormat *audioFormat = nil;
    /** Set once by destroy(); read from the timer queue and the completion queue too. */
    std::atomic<bool> destroyed{false};
    /** Audio-session intent owned by this session (unique per session, so a reused player id cannot drop another player's intent). Empty until acquired. */
    std::string audioIntentId;
    /** Serializes the timer/node/engine start and stop of failPipeline, pause, resume, resetForSeek and destroy (none of them re-enters another). */
    std::mutex lifecycleMutex;
    /** Guards `positionTimer` and `onPositionCallback` (also taken from the audio completion queue, never held across node calls). */
    std::mutex timerMutex;

    // ---- onEnded support ----
    std::function<void()> onEndedCallback;
    /** Native playhead push while playing; invoked on the timer queue. Read and cleared under `timerMutex`. */
    std::function<void(double positionUs)> onPositionCallback;
    std::atomic<int32_t> buffersInFlight{0};
    std::atomic<bool> sourceExhausted{false};
    std::atomic<bool> endedEmitted{false};
    std::atomic<int32_t> drainGeneration{0};
    std::atomic<bool> isPlaying{false};

    // ---- Position tracking ----
    std::atomic<int64_t> seekPositionSamples{0};
    /** Absolute sample index captured by pause(); -1 while not held. The node reports no render time while paused. */
    std::atomic<int64_t> heldPositionSamples{-1};
    __strong dispatch_source_t positionTimer = nil;
    int32_t positionIntervalMs = 50;

    // ---- Source metadata ----
    bool hasOfflineSource = false;
    int64_t offlineTotalSamples = 0;

    // ---- Bounded buffering/backpressure ----
    int32_t maxBufferedFrames = 0;
    int32_t resumeBufferedFrames = 0;
    int64_t bufferedFrames = 0;
    bool highWaterActive = false;
    std::atomic<bool> terminalOom{false};
    /**
     * The first failure of the playing buffer (`AUDIO_BUFFER_SOURCE_MODIFIED`, `AUDIO_BUFFER_NOT_FOUND`, ...).
     * Playback stops, the session stays registered and every later call rejects with this code until
     * the app destroys the player (same as Android).
     */
    std::atomic<bool> terminalPipeline{false};
    std::mutex terminalMutex;
    std::string terminalCode;
    std::string terminalMessage;
    void failPipeline(const std::string &code, const std::string &message);
    bool pipelineError(std::string *code, std::string *message);
    std::mutex enqueueMutex;
    std::condition_variable enqueueCv;

    /**
     * Enqueue audio for playback. Returns false if session is destroyed or generation changed.
     * expectedGeneration < 0 disables generation guard for this enqueue operation.
     * keepRunning (optional): the calling drain worker's run flag. When it turns false the
     * backpressure wait exits and the call returns false, so stopping a worker can never
     * block on a paused engine that no longer consumes buffers.
     */
    bool enqueueMonoFloat32(const float *samples, int32_t numSamples, int32_t expectedGeneration = -1,
                            const std::atomic<bool> *keepRunning = nullptr);
    void markSourceExhausted();
    void pause();
    /**
     * Starts playback. Returns false without playing when the session failed (terminal), was
     * destroyed, or its engine is not running and cannot be started again (an interruption or a
     * configuration change stops it).
     */
    bool resume();
    void destroy();
    double getPositionUs();
    /** Absolute playback sample index from the node's render clock (seek base + frames rendered). */
    int64_t livePositionSamples();
    /** Starts the engine again when an interruption or configuration change stopped it. Caller holds `lifecycleMutex`. */
    bool ensureEngineRunningLocked();
    void startPositionReporting();
    void stopPositionReporting();

    /**
     * Reset playback state for seek. Stops playerNode, clears scheduled buffers,
     * resets counters. Caller must re-enqueue data after this.
     * Preserves prior play/pause intent when `resumePlayback` is false.
     * Returns false when playback was requested but the stopped engine cannot be started again:
     * the player then stays paused at the new position.
     */
    bool resetForSeek(int64_t newSeekPositionSamples, bool resumePlayback = true);
};

// Global player registry (thread-safe via g_pcm_player_mutex).
extern std::unordered_map<std::string, std::shared_ptr<PcmPlayerSession>> g_pcm_players;
extern std::mutex g_pcm_player_mutex;

// Lookup helper (returns nullptr if not found or destroyed).
std::shared_ptr<PcmPlayerSession> pcmPlayerGet(const std::string &playerId);

// Stop and clear all active drain workers (live + offline).
void pcmPlayerStopAllDrainWorkers();

// Destroy and remove all players (for module teardown).
void pcmPlayerDestroyAll();
