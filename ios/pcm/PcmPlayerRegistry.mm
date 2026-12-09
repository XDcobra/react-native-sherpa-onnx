/**
 * PcmPlayerRegistry.mm — Implementation of standalone PCM player registry.
 */

#import <AVFoundation/AVFoundation.h>
#import <React/RCTLog.h>

#include "PcmPlayerRegistry.h"
#import "../audio/session/PaAudioSessionCoordinator.h"

#include <algorithm>
#include <chrono>
#include <mutex>
#include <string>

// Implemented in SherpaOnnx+PcmPlayer.mm
extern void pcmPlayerStopAllDrainWorkers(void);

std::unordered_map<std::string, std::shared_ptr<PcmPlayerSession>> g_pcm_players;
std::mutex g_pcm_player_mutex;

void PcmPlayerSession::failPipeline(const std::string &code, const std::string &message) {
    {
        std::lock_guard<std::mutex> lock(terminalMutex);
        if (terminalPipeline.load()) return;
        terminalCode = code;
        terminalMessage = message;
        terminalPipeline.store(true);
    }
    NSLog(@"PCM player terminal error playerId=%s code=%s", playerId.c_str(), code.c_str());
    // Playback is over: the player no longer reports a playing state.
    isPlaying.store(false);
    {
        // Wake a backpressure wait so the drain worker sees the failure and ends.
        std::lock_guard<std::mutex> lock(enqueueMutex);
        enqueueCv.notify_all();
    }
    // Runs on a drain thread. Stopping inline is safe against destroy(): destroy and every
    // seek/restart join the drain workers first (on the module queue), and failPipeline is only
    // called from a worker that is still running, so the node and engine cannot be torn down
    // concurrently. The session stays registered (the app destroys it).
    std::string intent;
    {
        std::lock_guard<std::mutex> lifecycle(lifecycleMutex);
        if (destroyed) return;
        stopPositionReporting();
        if (playerNode != nil) [playerNode stop];
        if (audioEngine != nil) [audioEngine stop];
        intent = audioIntentId;
    }
    // The failed player no longer needs the audio session (destroy() releases again, idempotent).
    if (!intent.empty()) {
        [[PaAudioSessionCoordinator shared] releaseIntent:[NSString stringWithUTF8String:intent.c_str()]];
    }
}

bool PcmPlayerSession::pipelineError(std::string *code, std::string *message) {
    if (!terminalPipeline.load()) return false;
    std::lock_guard<std::mutex> lock(terminalMutex);
    if (code) *code = terminalCode;
    if (message) *message = terminalMessage;
    return true;
}

bool PcmPlayerSession::enqueueMonoFloat32(const float *samples, int32_t numSamples, int32_t expectedGeneration,
                                          const std::atomic<bool> *keepRunning) {
    if (destroyed || playerNode == nil || audioFormat == nil || numSamples <= 0 || terminalOom.load() ||
        terminalPipeline.load()) return false;

    {
        std::unique_lock<std::mutex> lock(enqueueMutex);
          while (!destroyed &&
              !terminalOom.load() &&
                (keepRunning == nullptr || keepRunning->load()) &&
                (expectedGeneration < 0 || drainGeneration.load() == expectedGeneration) &&
                maxBufferedFrames > 0 &&
                (bufferedFrames + numSamples) > maxBufferedFrames) {
            if (!highWaterActive) {
                highWaterActive = true;
            }
            enqueueCv.wait_for(lock, std::chrono::milliseconds(10));
        }

        if (destroyed || terminalOom.load() || terminalPipeline.load() || (expectedGeneration >= 0 && drainGeneration.load() != expectedGeneration) ||
            (keepRunning != nullptr && !keepRunning->load())) {
            return false;
        }
        bufferedFrames += numSamples;
    }

    AVAudioPCMBuffer *buffer = [[AVAudioPCMBuffer alloc] initWithPCMFormat:audioFormat
                                                             frameCapacity:(AVAudioFrameCount)numSamples];
    if (buffer == nil) {
        terminalOom.store(true);
        NSLog(@"PCM_PLAYER_OUT_OF_MEMORY enqueueMonoFloat32 buffer allocation failed for playerId=%s bufferId=%s", playerId.c_str(), bufferId.c_str());
        std::lock_guard<std::mutex> lock(enqueueMutex);
        bufferedFrames = std::max<int64_t>(0, bufferedFrames - numSamples);
        enqueueCv.notify_all();
        return false;
    }
    buffer.frameLength = (AVAudioFrameCount)numSamples;
    memcpy(buffer.floatChannelData[0], samples, numSamples * sizeof(float));

    int32_t gen = drainGeneration.load();
    int32_t chunkFrames = numSamples;
    buffersInFlight.fetch_add(1);

    [playerNode scheduleBuffer:buffer completionCallbackType:AVAudioPlayerNodeCompletionDataConsumed completionHandler:^(__unused AVAudioPlayerNodeCompletionCallbackType callbackType) {
        int32_t remaining = buffersInFlight.fetch_sub(1) - 1;
        {
            std::lock_guard<std::mutex> lock(enqueueMutex);
            bufferedFrames = std::max<int64_t>(0, bufferedFrames - chunkFrames);
            if (highWaterActive && bufferedFrames <= resumeBufferedFrames) {
                highWaterActive = false;
            }
        }
        enqueueCv.notify_all();
        if (remaining == 0 && sourceExhausted.load() && gen == drainGeneration.load()) {
            if (!endedEmitted.exchange(true)) {
                stopPositionReporting();
                isPlaying.store(false);
                if (onEndedCallback) onEndedCallback();
            }
        }
    }];

    return true;
}

void PcmPlayerSession::markSourceExhausted() {
    sourceExhausted.store(true);
    // Check if all buffers already consumed
    if (buffersInFlight.load() == 0 && !endedEmitted.exchange(true)) {
        stopPositionReporting();
        isPlaying.store(false);
        if (onEndedCallback) onEndedCallback();
    }
}

void PcmPlayerSession::pause() {
    std::lock_guard<std::mutex> lifecycle(lifecycleMutex);
    if (destroyed || playerNode == nil) return;
    stopPositionReporting();
    // Capture the playhead before the node stops rendering: while paused
    // lastRenderTime is nil and the position would fall back to the seek base.
    if (heldPositionSamples.load() < 0 && isPlaying.load()) {
        heldPositionSamples.store(livePositionSamples());
    }
    isPlaying.store(false);
    [playerNode pause];
}

bool PcmPlayerSession::resume() {
    std::lock_guard<std::mutex> lifecycle(lifecycleMutex);
    if (destroyed || playerNode == nil) return false;
    // A failed pipeline stops the engine for good; playing a node on a stopped engine raises.
    if (terminalPipeline.load() || terminalOom.load() || !ensureEngineRunningLocked()) return false;
    heldPositionSamples.store(-1);
    [playerNode play];
    isPlaying.store(true);
    startPositionReporting();
    return true;
}

bool PcmPlayerSession::ensureEngineRunningLocked() {
    if (audioEngine == nil) return false;
    if (audioEngine.isRunning) return true;
    // An interruption or a configuration change stopped the engine (not a failure of the pipeline).
    NSError *error = nil;
    // AVAudioEngine can raise (not only return NO) when the graph is in an unusable state.
    @try {
        if (![audioEngine startAndReturnError:&error]) {
            NSLog(@"PCM player engine restart failed playerId=%s error=%@", playerId.c_str(), error);
            return false;
        }
    } @catch (NSException *exception) {
        NSLog(@"PCM player engine restart raised playerId=%s reason=%@", playerId.c_str(), exception.reason);
        return false;
    }
    return true;
}

void PcmPlayerSession::startPositionReporting() {
    if (destroyed) return;
    stopPositionReporting();
    if (onPositionCallback == nullptr) return;

    const int32_t interval = std::max(16, std::min(250, positionIntervalMs));
    dispatch_queue_t queue = dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0);
    dispatch_source_t timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, queue);
    if (timer == nil) return;
    {
        std::lock_guard<std::mutex> lock(timerMutex);
        positionTimer = timer;
    }
    dispatch_source_set_timer(
        timer,
        dispatch_time(DISPATCH_TIME_NOW, 0),
        (uint64_t)interval * NSEC_PER_MSEC,
        ((uint64_t)interval * NSEC_PER_MSEC) / 5
    );
    // The handler holds the session weakly: it cannot touch one that destroy() and the last
    // owner already let go of, and it reads the callback under the lock destroy() clears it with.
    std::weak_ptr<PcmPlayerSession> weak = weak_from_this();
    dispatch_source_set_event_handler(timer, ^{
        auto session = weak.lock();
        if (!session) return;
        std::function<void(double)> cb;
        double positionUs = 0.0;
        {
            // Under the lifecycle lock the playhead is read from a live node: destroy() cannot
            // tear it down in between. The callback runs after the lock is released.
            std::lock_guard<std::mutex> lifecycle(session->lifecycleMutex);
            if (session->destroyed || !session->isPlaying.load()) return;
            positionUs = session->getPositionUs();
            std::lock_guard<std::mutex> lock(session->timerMutex);
            cb = session->onPositionCallback;
        }
        if (cb) {
            cb(positionUs);
        }
    });
    dispatch_resume(timer);
}

void PcmPlayerSession::stopPositionReporting() {
    dispatch_source_t timer = nil;
    {
        std::lock_guard<std::mutex> lock(timerMutex);
        timer = positionTimer;
        positionTimer = nil;
    }
    if (timer != nil) {
        dispatch_source_cancel(timer);
    }
}

bool PcmPlayerSession::resetForSeek(int64_t newSeekPositionSamples, bool resumePlayback) {
    std::lock_guard<std::mutex> lifecycle(lifecycleMutex);
    if (destroyed) return false;
    // Increment generation to invalidate in-flight completion handlers
    drainGeneration.fetch_add(1);
    stopPositionReporting();

    // Stop and clear scheduled buffers
    if (playerNode != nil) {
        [playerNode stop];
    }

    // Reset counters
    buffersInFlight.store(0);
    sourceExhausted.store(false);
    endedEmitted.store(false);
    seekPositionSamples.store(newSeekPositionSamples);
    heldPositionSamples.store(-1);
    {
        std::lock_guard<std::mutex> lock(enqueueMutex);
        bufferedFrames = 0;
        highWaterActive = false;
    }
    enqueueCv.notify_all();

    // Preserve prior play/pause intent — seek must not auto-resume.
    // A failed pipeline stops the engine (playing a node on a stopped engine raises): stay stopped.
    if (resumePlayback && playerNode != nil && !terminalPipeline.load() && !terminalOom.load()) {
        if (!ensureEngineRunningLocked()) {
            isPlaying.store(false);
            return false;
        }
        [playerNode play];
        isPlaying.store(true);
        startPositionReporting();
    } else {
        isPlaying.store(false);
    }
    return true;
}

int64_t PcmPlayerSession::livePositionSamples() {
    const int64_t base = seekPositionSamples.load();
    if (destroyed || playerNode == nil) return base;
    AVAudioTime *nodeTime = [playerNode lastRenderTime];
    if (nodeTime == nil || !nodeTime.isSampleTimeValid) return base;
    AVAudioTime *playerTime = [playerNode playerTimeForNodeTime:nodeTime];
    if (playerTime == nil || !playerTime.isSampleTimeValid) return base;
    int64_t samplePos = (int64_t)playerTime.sampleTime;
    if (samplePos < 0) samplePos = 0;
    return base + samplePos;
}

double PcmPlayerSession::getPositionUs() {
    if (destroyed || playerNode == nil || sampleRate <= 0) return 0.0;
    const int64_t held = heldPositionSamples.load();
    const int64_t samples = held >= 0 ? held : livePositionSamples();
    return (double)samples / (double)sampleRate * 1e6;
}

void PcmPlayerSession::destroy() {
    std::string intent;
    {
        std::lock_guard<std::mutex> lifecycle(lifecycleMutex);
        if (destroyed) return;
        destroyed = true;
        isPlaying.store(false);
        stopPositionReporting();
        drainGeneration.fetch_add(1);
        {
            std::lock_guard<std::mutex> lock(enqueueMutex);
            bufferedFrames = 0;
            highWaterActive = false;
        }
        enqueueCv.notify_all();
        if (playerNode != nil) [playerNode stop];
        if (audioEngine != nil) {
            [audioEngine stop];
            [audioEngine reset];
        }
        playerNode = nil;
        audioEngine = nil;
        audioFormat = nil;
        onEndedCallback = nullptr;
        {
            std::lock_guard<std::mutex> lock(timerMutex);
            onPositionCallback = nullptr;
        }
        intent = audioIntentId;
    }
    // Idempotent: failPipeline may have released it already.
    if (!intent.empty()) {
        [[PaAudioSessionCoordinator shared] releaseIntent:[NSString stringWithUTF8String:intent.c_str()]];
    }
}

std::shared_ptr<PcmPlayerSession> pcmPlayerGet(const std::string &playerId) {
    std::lock_guard<std::mutex> lock(g_pcm_player_mutex);
    auto it = g_pcm_players.find(playerId);
    if (it == g_pcm_players.end() || it->second->destroyed) return nullptr;
    return it->second;
}

void pcmPlayerDestroyAll() {
    pcmPlayerStopAllDrainWorkers();
    std::lock_guard<std::mutex> lock(g_pcm_player_mutex);
    for (auto &pair : g_pcm_players) {
        pair.second->destroy();
    }
    g_pcm_players.clear();
}
