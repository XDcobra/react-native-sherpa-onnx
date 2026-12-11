/**
 * SherpaOnnx+PcmPlayer.mm — PCM player bridge methods backed by pipeline audio buffers.
 *
 * Supports: create, pause, resume, seek, restart, getPosition, destroy, onEnded events.
 */

#import "../SherpaOnnx.h"
#import <AVFoundation/AVFoundation.h>
#import <React/RCTLog.h>

#include "PaLiveEntry.h"
#include "AudioRegistry.h"
#include "PcmPlayerRegistry.h"
#import "../audio/session/PaAudioSessionCoordinator.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace {

constexpr int kDrainChunkSize = 4096;
constexpr int kDefaultMaxBufferedMs = 300;
constexpr auto kWaitDuration = std::chrono::milliseconds(10);

static int32_t pcm_compute_max_buffered_frames(int sampleRate) {
    return std::max((sampleRate * kDefaultMaxBufferedMs) / 1000, kDrainChunkSize * 2);
}

static int32_t pcm_compute_resume_buffered_frames(int32_t maxBufferedFrames) {
    return std::max(maxBufferedFrames / 2, kDrainChunkSize);
}

class PcmLiveDrainWorker {
 public:
    PcmLiveDrainWorker(
            std::string playerId,
            std::shared_ptr<PcmPlayerSession> session,
            std::shared_ptr<PaLiveEntry> liveEntry,
            int32_t generation,
            int64_t startAbsolutePos = -1)
            : playerId_(std::move(playerId)),
                session_(std::move(session)),
                liveEntry_(std::move(liveEntry)),
                generation_(generation),
                startAbsolutePos_(startAbsolutePos) {}

    ~PcmLiveDrainWorker() {
        stop();
    }

    void start() {
        if (!liveEntry_ || !session_) return;
        running_.store(true);
        cursorId_ = liveEntry_->createCursorHandle();
        if (cursorId_ < 0) {
            running_.store(false);
            throw PaBufferInvalidatedError("AUDIO_BUFFER_INVALIDATED: the live buffer was moved or released");
        }
        if (startAbsolutePos_ >= 0) {
            liveEntry_->seekCursor(cursorId_, startAbsolutePos_);
        }
        appendListenerToken_ = liveEntry_->addAppendListener([this]() { cv_.notify_one(); });
        workerThread_ = std::thread([this]() { runLoop(); });
    }

    void stop() {
        running_.store(false);
        cv_.notify_one();
        // Wake a backpressure wait in enqueueMonoFloat32 (paused engine never drains).
        if (session_) session_->enqueueCv.notify_all();
        if (workerThread_.joinable()) {
            workerThread_.join();
        }
        cleanupHandles();
    }

 private:
    void runLoop() {
        bool reachedSourceEnd = false;
        while (running_.load() && session_->drainGeneration.load() == generation_) {
            // Read the state before draining: a recording that was FINISHED before an empty drain
            // was fully played, even if its id vanishes from the registry right after.
            const bool finishedBefore = liveEntry_->state == PaLiveEntry::FINISHED;
            // The id vanishing from the registry (released or moved into an offline buffer) is the
            // reliable signal: the player itself holds references to the entry, so the entry's own
            // flags may never flip.
            const bool gone = pa_get_live_entry(session_->bufferId) != liveEntry_;
            std::vector<float> chunk;
            try {
                chunk = liveEntry_->drainCursor(cursorId_, kDrainChunkSize);
            } catch (const std::exception &e) {
                // e.g. AUDIO_CURSOR_LAG_EXCEEDED: the cursor fell behind the retained data.
                if (session_->drainGeneration.load() == generation_ && !session_->destroyed) {
                    std::string message = e.what();
                    // "AUDIO_CURSOR_LAG_EXCEEDED: ..." carries its code; any other text is a generic failure.
                    const auto colon = message.find(':');
                    std::string code = colon == std::string::npos ? "" : message.substr(0, colon);
                    if (code.rfind("AUDIO_", 0) != 0 && code.rfind("PCM_", 0) != 0) code = "PCM_PLAYER_FAILED";
                    session_->failPipeline(code, message);
                }
                break;
            }

            // Strict contract: releasing the buffer during playback ends with
            // AUDIO_BUFFER_INVALIDATED, unless the finished recording was already read to its end.
            if (gone && !(finishedBefore && chunk.empty())) {
                if (session_->drainGeneration.load() == generation_ && !session_->destroyed) {
                    session_->failPipeline("AUDIO_BUFFER_INVALIDATED",
                                           "AUDIO_BUFFER_INVALIDATED: the live buffer was moved or released");
                }
                break;
            }

            if (!chunk.empty()) {
                if (!session_->enqueueMonoFloat32(chunk.data(), (int32_t)chunk.size(), generation_, &running_)) {
                    break;
                }
                continue;
            }

            if (finishedBefore) {
                reachedSourceEnd = true;
                break;
            }

            if (liveEntry_->state == PaLiveEntry::FINISHED) {
                reachedSourceEnd = true;
                break;
            }

            std::unique_lock<std::mutex> lock(waitMutex_);
            cv_.wait_for(lock, kWaitDuration);
        }

        running_.store(false);

        // If not interrupted, mark source as exhausted
        if (reachedSourceEnd && session_->drainGeneration.load() == generation_ && !session_->destroyed) {
            session_->markSourceExhausted();
        }
    }

    void cleanupHandles() {
        if (!liveEntry_) return;
        if (appendListenerToken_ >= 0) {
            liveEntry_->removeAppendListener(appendListenerToken_);
            appendListenerToken_ = -1;
        }
        if (cursorId_ >= 0) {
            liveEntry_->releaseCursor(cursorId_);
            cursorId_ = -1;
        }
    }

    std::string playerId_;
    std::shared_ptr<PcmPlayerSession> session_;
    std::shared_ptr<PaLiveEntry> liveEntry_;
    int32_t generation_;
    int64_t startAbsolutePos_;
    std::atomic<bool> running_{false};
    int cursorId_ = -1;
    int appendListenerToken_ = -1;
    std::thread workerThread_;
    std::mutex waitMutex_;
    std::condition_variable cv_;
};

class PcmOfflineDrainWorker {
 public:
    PcmOfflineDrainWorker(
            std::string playerId,
            std::shared_ptr<PcmPlayerSession> session,
            std::string bufferId,
            int32_t generation,
            int64_t startSampleIndex = 0)
            : playerId_(std::move(playerId)),
                session_(std::move(session)),
                bufferId_(std::move(bufferId)),
                generation_(generation),
                startSampleIndex_(startSampleIndex) {}

    ~PcmOfflineDrainWorker() {
        stop();
    }

    void start() {
        if (!session_) return;
        running_.store(true);
        workerThread_ = std::thread([this]() { runLoop(); });
    }

    void stop() {
        running_.store(false);
        // Wake a backpressure wait in enqueueMonoFloat32 (paused engine never drains),
        // otherwise join() below blocks forever and stalls the module queue.
        if (session_) session_->enqueueCv.notify_all();
        if (workerThread_.joinable()) {
            workerThread_.join();
        }
    }

 private:
    void runLoop() {
        int64_t cursor = std::max<int64_t>(0, startSampleIndex_);
        int64_t chunksRead = 0;
        bool reachedSourceEnd = false;

        
        while (running_.load() && session_->drainGeneration.load() == generation_ && !session_->destroyed) {
            std::vector<float> chunk;
            std::string errorCode;
            std::string errorMessage;
            bool ok = pa_get_offline_samples_slice(
                bufferId_,
                (int)cursor,
                kDrainChunkSize,
                &chunk,
                &errorCode,
                &errorMessage
            );

            if (!ok) {
                // The buffer cannot be read any more (its file changed, or it was released):
                // playback ends with that code instead of stalling without a word.
                if (!errorCode.empty() && session_->drainGeneration.load() == generation_ && !session_->destroyed) {
                    session_->failPipeline(errorCode, errorMessage.empty() ? errorCode : errorMessage);
                }
                break;
            }

            if (chunk.empty()) {
                reachedSourceEnd = true;
                break;
            }

            if (!session_->enqueueMonoFloat32(chunk.data(), (int32_t)chunk.size(), generation_, &running_)) {
                break;
            }

            cursor += (int64_t)chunk.size();
            chunksRead++;
            if (chunksRead % 128 == 0) {
                int64_t bufferedFrames = 0;
                {
                    std::lock_guard<std::mutex> lock(session_->enqueueMutex);
                    bufferedFrames = session_->bufferedFrames;
                }
                int bufferedMs = session_->sampleRate > 0
                    ? (int)((bufferedFrames * 1000LL) / (int64_t)session_->sampleRate)
                    : 0;
                            }
        }

        running_.store(false);
        if (reachedSourceEnd && session_->drainGeneration.load() == generation_ && !session_->destroyed) {
            session_->markSourceExhausted();
        }

        int64_t bufferedFramesEnd = 0;
        {
            std::lock_guard<std::mutex> lock(session_->enqueueMutex);
            bufferedFramesEnd = session_->bufferedFrames;
        }
            }

    std::string playerId_;
    std::shared_ptr<PcmPlayerSession> session_;
    std::string bufferId_;
    int32_t generation_;
    int64_t startSampleIndex_;
    std::atomic<bool> running_{false};
    std::thread workerThread_;
};

static std::unordered_map<std::string, std::shared_ptr<PcmLiveDrainWorker>> g_pcm_live_workers;
static std::mutex g_pcm_live_workers_mutex;
static std::unordered_map<std::string, std::shared_ptr<PcmOfflineDrainWorker>> g_pcm_offline_workers;
static std::mutex g_pcm_offline_workers_mutex;

/** Store a reference to the live entry associated with a player, for seek/restart. */
static std::unordered_map<std::string, std::shared_ptr<PaLiveEntry>> g_pcm_live_entries;
static std::mutex g_pcm_live_entries_mutex;

static std::shared_ptr<PcmLiveDrainWorker> pcm_take_live_worker(const std::string &playerId) {
    std::lock_guard<std::mutex> lock(g_pcm_live_workers_mutex);
    auto it = g_pcm_live_workers.find(playerId);
    if (it == g_pcm_live_workers.end()) {
        return nullptr;
    }
    auto worker = it->second;
    g_pcm_live_workers.erase(it);
    return worker;
}

static std::shared_ptr<PcmOfflineDrainWorker> pcm_take_offline_worker(const std::string &playerId) {
    std::lock_guard<std::mutex> lock(g_pcm_offline_workers_mutex);
    auto it = g_pcm_offline_workers.find(playerId);
    if (it == g_pcm_offline_workers.end()) {
        return nullptr;
    }
    auto worker = it->second;
    g_pcm_offline_workers.erase(it);
    return worker;
}

static NSString *const kPcmOutputSpeakerId = @"ios_builtin_speaker";
static NSString *const kPcmOutputReceiverId = @"ios_builtin_receiver";

static NSString *pa_output_kind_for_port(AVAudioSessionPort portType) {
    if ([portType isEqualToString:AVAudioSessionPortBuiltInSpeaker]) return @"built_in_speaker";
    if ([portType isEqualToString:AVAudioSessionPortBuiltInReceiver]) return @"built_in_receiver";
    if ([portType isEqualToString:AVAudioSessionPortHeadphones]) return @"wired_headphones";
    if ([portType isEqualToString:AVAudioSessionPortHeadsetMic]) return @"wired_headset";
    if ([portType isEqualToString:AVAudioSessionPortBluetoothA2DP] ||
        [portType isEqualToString:AVAudioSessionPortBluetoothHFP] ||
        [portType isEqualToString:AVAudioSessionPortBluetoothLE]) return @"bluetooth";
    if ([portType isEqualToString:AVAudioSessionPortUSBAudio]) return @"usb";
    if ([portType isEqualToString:AVAudioSessionPortHDMI]) return @"hdmi";
    if ([portType isEqualToString:AVAudioSessionPortLineOut] ||
        [portType isEqualToString:AVAudioSessionPortLineIn]) return @"line";
    if ([portType isEqualToString:AVAudioSessionPortAirPlay]) return @"airplay";
    if ([portType isEqualToString:AVAudioSessionPortCarAudio]) return @"car_audio";
    return @"unknown";
}

}  // namespace

void pcmPlayerStopAllDrainWorkers() {
    std::vector<std::shared_ptr<PcmLiveDrainWorker>> liveWorkers;
    {
        std::lock_guard<std::mutex> lock(g_pcm_live_workers_mutex);
        for (auto &pair : g_pcm_live_workers) {
            liveWorkers.push_back(pair.second);
        }
        g_pcm_live_workers.clear();
    }
    for (const auto &worker : liveWorkers) {
        if (worker) worker->stop();
    }

    std::vector<std::shared_ptr<PcmOfflineDrainWorker>> offlineWorkers;
    {
        std::lock_guard<std::mutex> lock(g_pcm_offline_workers_mutex);
        for (auto &pair : g_pcm_offline_workers) {
            offlineWorkers.push_back(pair.second);
        }
        g_pcm_offline_workers.clear();
    }
    for (const auto &worker : offlineWorkers) {
        if (worker) worker->stop();
    }

    {
        std::lock_guard<std::mutex> lock(g_pcm_live_entries_mutex);
        g_pcm_live_entries.clear();
    }
}

@implementation SherpaOnnx (PcmPlayer)

static NSString *const kOfflineOomCode = @"PCM_PLAYER_OUT_OF_MEMORY";
static NSString *const kOfflinePlaybackOomMessage =
    @"Not enough memory for offline playback buffering. Please use a streaming playback path for large audio inputs. "
    @"For large offline feature workloads, consider the segmentation engine (docs/segmentation-engine.md).";

static BOOL so_reject_if_terminal_oom(const std::shared_ptr<PcmPlayerSession> &session, RCTPromiseRejectBlock reject) {
    if (!session) {
        return NO;
    }
    std::string code, message;
    if (session->pipelineError(&code, &message)) {
        reject([NSString stringWithUTF8String:code.c_str()],
               [NSString stringWithUTF8String:message.c_str()], nil);
        return YES;
    }
    if (!session->terminalOom.load()) {
        return NO;
    }
    reject(kOfflineOomCode, kOfflinePlaybackOomMessage, nil);
    return YES;
}

- (void)so_createPcmPlayer:(NSString *)playerId
                          audioBufferId:(NSString *)audioBufferId
                                      volume:(double)volume
                                   startAtUs:(double)startAtUs
                                    autoplay:(BOOL)autoplay
                    resolve:(RCTPromiseResolveBlock)resolve
                     reject:(RCTPromiseRejectBlock)reject
{
    if (playerId == nil || [playerId length] == 0) {
        reject(@"PCM_PLAYER_INVALID_CONFIG", @"playerId is required", nil);
        return;
    }

    if (audioBufferId == nil || [audioBufferId length] == 0) {
        reject(@"AUDIO_BUFFER_NOT_FOUND", @"audioBufferId is required", nil);
        return;
    }

    const float clampedVolume = std::max(0.0f, std::min(1.0f, (float)volume));

    std::string bufferId = [audioBufferId UTF8String];
    auto liveEntry = pa_get_live_entry(bufferId);
    int sampleRate = 0;
    int offlineNumSamples = 0;
    bool hasOfflineSource = false;

    if (liveEntry) {
        sampleRate = liveEntry->sampleRate;
    } else {
        if (pa_is_live_invalidated(bufferId)) {
            reject(
                @"AUDIO_BUFFER_INVALIDATED",
                [NSString stringWithFormat:@"Audio buffer %@ was moved into an offline buffer and is no longer valid", audioBufferId],
                nil
            );
            return;
        }
        hasOfflineSource = true;
        std::string errorCode;
        std::string errorMessage;
        bool ok = pa_get_offline_metadata(
            bufferId,
            &sampleRate,
            &offlineNumSamples,
            &errorCode,
            &errorMessage
        );
        if (!ok) {
            reject(
                @"AUDIO_BUFFER_NOT_FOUND",
                [NSString stringWithFormat:@"Audio buffer not found: %@", audioBufferId],
                nil
            );
            return;
        }
    }

    if (sampleRate <= 0) {
        reject(@"PCM_PLAYER_INVALID_CONFIG", @"sampleRate must be > 0", nil);
        return;
    }

    // Same contract as Android: the player renders mono only. Interleaved multi-channel
    // slices would otherwise be played as mono at twice the length.
    int channelCount = 1;
    if (liveEntry) {
        channelCount = liveEntry->channelCount;
    } else if (auto offlineEntry = pa_get_offline_entry(bufferId)) {
        channelCount = offlineEntry->channelCount;
    }
    if (channelCount != 1) {
        reject(@"PCM_PLAYER_INVALID_CONFIG", @"PCM playback supports mono only (channels=1)", nil);
        return;
    }

    // Create-time start position. Negative (or NaN) means "not set": offline
    // buffers start at 0, live buffers at the cursor's default position.
    // Offline clamps to [0, numSamples], live to the retained ring window.
    const bool hasStartPosition = startAtUs >= 0.0;
    int64_t startSample = 0;
    if (hasStartPosition) {
        startSample = std::max<int64_t>(0, (int64_t)((startAtUs / 1e6) * (double)sampleRate));
        if (liveEntry) {
            const int64_t oldest = liveEntry->oldestAvailablePos();
            const int64_t newest = std::max<int64_t>(oldest, liveEntry->totalSamplesWritten);
            startSample = std::min(std::max(startSample, oldest), newest);
        } else {
            startSample = std::min<int64_t>(startSample, (int64_t)offlineNumSamples);
        }
    }

    // Unique per session: a reused player id replaces the old session, whose destroy() releases
    // only its own intent.
    static std::atomic<uint64_t> s_intentCounter{0};
    NSString *intentId = [NSString stringWithFormat:@"pcm:%@:%llu", playerId, (unsigned long long)(++s_intentCounter)];
    BOOL createSucceeded = NO;
    // Set once this create replaced the old player under the same id; only then is its cleanup ours.
    BOOL takenOver = NO;
    std::shared_ptr<PcmPlayerSession> session;
    @try {
        // Register PCM player intent with coordinator
        PaAudioSessionIntent *pcmIntent = [PaAudioSessionIntent intentWithOwnerId:intentId
                                                                        needsInput:NO
                                                                       needsOutput:YES];
        [[PaAudioSessionCoordinator shared] acquireIntent:pcmIntent];

        session = std::make_shared<PcmPlayerSession>();
        session->audioIntentId = [intentId UTF8String];
        session->playerId = [playerId UTF8String];
        session->bufferId = bufferId;
        session->sampleRate = sampleRate;
        session->channels = 1;
        session->audioEngine = [[AVAudioEngine alloc] init];
        session->playerNode = [[AVAudioPlayerNode alloc] init];
        session->playerNode.volume = clampedVolume;
        session->audioFormat = [[AVAudioFormat alloc] initStandardFormatWithSampleRate:(double)sampleRate channels:1];
        session->hasOfflineSource = hasOfflineSource;
        session->offlineTotalSamples = hasOfflineSource ? (int64_t)offlineNumSamples : 0;
        session->maxBufferedFrames = pcm_compute_max_buffered_frames(sampleRate);
        session->resumeBufferedFrames = pcm_compute_resume_buffered_frames(session->maxBufferedFrames);

        
        [session->audioEngine attachNode:session->playerNode];
        [session->audioEngine connect:session->playerNode
                                   to:session->audioEngine.mainMixerNode
                               format:session->audioFormat];

        NSError *startError = nil;
        if (![session->audioEngine startAndReturnError:&startError]) {
            reject(@"PCM_PLAYER_INVALID_CONFIG",
                   [NSString stringWithFormat:@"Failed to start audio engine: %@", startError.localizedDescription], startError);
            return;
        }
        // Set the start position before the first position tick and the first
        // scheduled buffer, so nothing from 0 is played or reported.
        session->seekPositionSamples.store(hasStartPosition ? startSample : 0);
        if (autoplay) {
            [session->playerNode play];
            session->isPlaying.store(true);
        } else {
            // Created paused: buffers are scheduled on the stopped node and
            // resume() starts playback from the start position.
            session->isPlaying.store(false);
        }

        std::string playerIdStr = [playerId UTF8String];

        // Set up onEnded callback to emit event to JS
        __weak SherpaOnnx *weakSelf = self;
        NSString *playerIdCopy = [playerId copy];
        NSString *bufferIdCopy = [audioBufferId copy];
        session->onEndedCallback = [weakSelf, playerIdCopy, bufferIdCopy]() {
            dispatch_async(dispatch_get_main_queue(), ^{
                SherpaOnnx *strongSelf = weakSelf;
                if (!strongSelf) return;
                [strongSelf sendEventWithName:@"pcmPlayerEnded"
                                         body:@{
                    @"playerId": playerIdCopy,
                    @"bufferId": bufferIdCopy,
                }];
            });
        };
        session->onPositionCallback = [weakSelf, playerIdCopy, bufferIdCopy](double positionUs) {
            dispatch_async(dispatch_get_main_queue(), ^{
                SherpaOnnx *strongSelf = weakSelf;
                if (!strongSelf) return;
                [strongSelf sendEventWithName:@"pcmPlayerPosition"
                                         body:@{
                    @"playerId": playerIdCopy,
                    @"bufferId": bufferIdCopy,
                    @"positionUs": @(positionUs),
                }];
            });
        };
        if (autoplay) {
            session->startPositionReporting();
        }

        // From here the id's workers, live entry and registry slot belong to this create (the old
        // player's are torn down below); a failure before this point must not touch them.
        takenOver = YES;

        // Clean up old player with same ID
        auto oldLiveWorker = pcm_take_live_worker(playerIdStr);
        if (oldLiveWorker) {
            oldLiveWorker->stop();
        }
        auto oldOfflineWorker = pcm_take_offline_worker(playerIdStr);
        if (oldOfflineWorker) {
            oldOfflineWorker->stop();
        }

        std::shared_ptr<PcmPlayerSession> oldSession;
        {
            std::lock_guard<std::mutex> lock(g_pcm_player_mutex);
            auto it = g_pcm_players.find(playerIdStr);
            if (it != g_pcm_players.end()) {
                oldSession = it->second;
                g_pcm_players.erase(it);
            }
            g_pcm_players[playerIdStr] = session;
        }
        if (oldSession) {
            oldSession->destroy();
        }

        if (liveEntry) {
            // Store live entry reference for seek/restart
            {
                std::lock_guard<std::mutex> lock(g_pcm_live_entries_mutex);
                g_pcm_live_entries.erase(playerIdStr);
                g_pcm_live_entries[playerIdStr] = liveEntry;
            }
            int32_t gen = session->drainGeneration.load();
            auto worker = std::make_shared<PcmLiveDrainWorker>(
                playerIdStr, session, liveEntry, gen, hasStartPosition ? startSample : -1);
            try {
                worker->start();
            } catch (const PaBufferInvalidatedError &e) {
                // Moved or released since the lookup; the cleanup below runs for this return.
                reject(@"AUDIO_BUFFER_INVALIDATED",
                       [NSString stringWithUTF8String:e.what()] ?: @"Live buffer is invalidated", nil);
                return;
            }
            std::lock_guard<std::mutex> lock(g_pcm_live_workers_mutex);
            g_pcm_live_workers[playerIdStr] = worker;
        } else if (session->hasOfflineSource) {
            {
                std::lock_guard<std::mutex> lock(g_pcm_live_entries_mutex);
                g_pcm_live_entries.erase(playerIdStr);
            }
            int32_t gen = session->drainGeneration.load();
            auto worker = std::make_shared<PcmOfflineDrainWorker>(
                playerIdStr, session, bufferId, gen, hasStartPosition ? startSample : 0);
            worker->start();
            std::lock_guard<std::mutex> lock(g_pcm_offline_workers_mutex);
            g_pcm_offline_workers[playerIdStr] = worker;
        }

        if (session->terminalOom.load()) {
            reject(kOfflineOomCode, kOfflinePlaybackOomMessage, nil);
            return;
        }

        createSucceeded = YES;
        resolve(nil);
    } @catch (NSException *exception) {
        NSString *reason = exception.reason ?: @"";
        NSString *reasonLower = [reason lowercaseString];
        if ([reasonLower containsString:@"memory"] || [reasonLower containsString:@"alloc"]) {
            reject(kOfflineOomCode, kOfflinePlaybackOomMessage, nil);
            return;
        }
        reject(@"PCM_PLAYER_INVALID_CONFIG",
               [NSString stringWithFormat:@"Failed to create PCM player: %@", exception.reason], nil);
    } @finally {
        if (!createSucceeded && takenOver) {
            std::string playerIdStr = [playerId UTF8String];

            {
                std::lock_guard<std::mutex> lock(g_pcm_player_mutex);
                auto it = g_pcm_players.find(playerIdStr);
                if (it != g_pcm_players.end() && it->second == session) {
                    g_pcm_players.erase(it);
                }
            }
            {
                std::lock_guard<std::mutex> lock(g_pcm_live_entries_mutex);
                g_pcm_live_entries.erase(playerIdStr);
            }

            auto liveWorker = pcm_take_live_worker(playerIdStr);
            if (liveWorker) {
                liveWorker->stop();
            }
            auto offlineWorker = pcm_take_offline_worker(playerIdStr);
            if (offlineWorker) {
                offlineWorker->stop();
            }
        }
        if (!createSucceeded && session) {
            // Also releases the session's audio-session intent.
            session->destroy();
        }
    }
}

- (void)so_listAvailableOutputDevicesResolve:(RCTPromiseResolveBlock)resolve
                                      reject:(RCTPromiseRejectBlock)reject
{
    @try {
        AVAudioSession *session = [AVAudioSession sharedInstance];
        AVAudioSessionRouteDescription *route = session.currentRoute;

        NSMutableSet<NSString *> *selectedIds = [NSMutableSet set];
        for (AVAudioSessionPortDescription *output in route.outputs) {
            if ([output.portType isEqualToString:AVAudioSessionPortBuiltInSpeaker]) {
                [selectedIds addObject:kPcmOutputSpeakerId];
            } else if ([output.portType isEqualToString:AVAudioSessionPortBuiltInReceiver]) {
                [selectedIds addObject:kPcmOutputReceiverId];
            } else if (output.UID.length > 0) {
                [selectedIds addObject:output.UID];
            }
        }

        NSMutableDictionary<NSString *, NSMutableDictionary *> *byId = [NSMutableDictionary dictionary];

        void (^addOrMerge)(NSString *, NSString *, NSString *, BOOL, BOOL, BOOL) = ^(
            NSString *deviceId,
            NSString *name,
            NSString *kind,
            BOOL selected,
            BOOL isDefault,
            BOOL canSelect
        ) {
            if (deviceId.length == 0) return;

            NSMutableDictionary *existing = byId[deviceId];
            if (existing == nil) {
                byId[deviceId] = [@{
                    @"id": deviceId,
                    @"name": name ?: @"Output",
                    @"kind": kind ?: @"unknown",
                    @"selected": @(selected),
                    @"default": @(isDefault),
                    @"canSelect": @(canSelect),
                } mutableCopy];
                return;
            }

            if (name.length > 0) existing[@"name"] = name;
            if (kind.length > 0) existing[@"kind"] = kind;
            existing[@"selected"] = @([existing[@"selected"] boolValue] || selected);
            existing[@"default"] = @([existing[@"default"] boolValue] || isDefault);
            existing[@"canSelect"] = @([existing[@"canSelect"] boolValue] || canSelect);
        };

        addOrMerge(kPcmOutputSpeakerId, @"Built-in Speaker", @"built_in_speaker", [selectedIds containsObject:kPcmOutputSpeakerId], YES, YES);
        addOrMerge(kPcmOutputReceiverId, @"Built-in Receiver", @"built_in_receiver", [selectedIds containsObject:kPcmOutputReceiverId], NO, YES);

        NSArray<AVAudioSessionPortDescription *> *availableInputs = session.availableInputs ?: @[];
        for (AVAudioSessionPortDescription *input in availableInputs) {
            NSString *kind = pa_output_kind_for_port(input.portType);
            addOrMerge(
                input.UID ?: @"",
                input.portName ?: @"Output",
                kind,
                [selectedIds containsObject:(input.UID ?: @"")],
                NO,
                YES
            );
        }

        for (AVAudioSessionPortDescription *output in route.outputs) {
            NSString *deviceId = @"";
            if ([output.portType isEqualToString:AVAudioSessionPortBuiltInSpeaker]) {
                deviceId = kPcmOutputSpeakerId;
            } else if ([output.portType isEqualToString:AVAudioSessionPortBuiltInReceiver]) {
                deviceId = kPcmOutputReceiverId;
            } else {
                deviceId = output.UID ?: @"";
            }

            addOrMerge(
                deviceId,
                output.portName ?: @"Output",
                pa_output_kind_for_port(output.portType),
                [selectedIds containsObject:deviceId],
                [deviceId isEqualToString:kPcmOutputSpeakerId],
                [deviceId isEqualToString:kPcmOutputSpeakerId] || [deviceId isEqualToString:kPcmOutputReceiverId]
            );
        }

        NSMutableArray<NSMutableDictionary *> *result = [NSMutableArray arrayWithArray:byId.allValues];
        if (result.count > 0) {
            BOOL hasSelected = NO;
            for (NSDictionary *entry in result) {
                if ([entry[@"selected"] boolValue]) {
                    hasSelected = YES;
                    break;
                }
            }
            if (!hasSelected) {
                NSUInteger fallbackIndex = NSNotFound;
                for (NSUInteger i = 0; i < result.count; i++) {
                    if ([result[i][@"default"] boolValue]) {
                        fallbackIndex = i;
                        break;
                    }
                }
                if (fallbackIndex == NSNotFound) fallbackIndex = 0;
                result[fallbackIndex][@"selected"] = @YES;
            }
        }

        resolve(result);
    } @catch (NSException *exception) {
        reject(@"PCM_PLAYER_FAILED", exception.reason, nil);
    }
}

- (void)so_pausePcmPlayer:(NSString *)playerId
                  resolve:(RCTPromiseResolveBlock)resolve
                   reject:(RCTPromiseRejectBlock)reject
{
    if (playerId == nil || [playerId length] == 0) {
        reject(@"PCM_PLAYER_NOT_FOUND", @"playerId is required", nil);
        return;
    }
    auto session = pcmPlayerGet([playerId UTF8String]);
    if (!session) {
        reject(@"PCM_PLAYER_NOT_FOUND",
               [NSString stringWithFormat:@"PCM player not found: %@", playerId], nil);
        return;
    }
    if (so_reject_if_terminal_oom(session, reject)) {
        return;
    }
    @try {
        session->pause();
        resolve(nil);
    } @catch (NSException *exception) {
        reject(@"PCM_PLAYER_FAILED",
               [NSString stringWithFormat:@"Failed to pause PCM player: %@", exception.reason], nil);
    }
}

- (void)so_resumePcmPlayer:(NSString *)playerId
                   resolve:(RCTPromiseResolveBlock)resolve
                    reject:(RCTPromiseRejectBlock)reject
{
    if (playerId == nil || [playerId length] == 0) {
        reject(@"PCM_PLAYER_NOT_FOUND", @"playerId is required", nil);
        return;
    }
    auto session = pcmPlayerGet([playerId UTF8String]);
    if (!session) {
        reject(@"PCM_PLAYER_NOT_FOUND",
               [NSString stringWithFormat:@"PCM player not found: %@", playerId], nil);
        return;
    }
    if (so_reject_if_terminal_oom(session, reject)) {
        return;
    }
    @try {
        if (!session->resume()) {
            // The pipeline failed meanwhile: report its code, not a generic failure.
            if (session->destroyed) {
                reject(@"PCM_PLAYER_NOT_FOUND",
                       [NSString stringWithFormat:@"PCM player not found: %@", playerId], nil);
            } else if (!so_reject_if_terminal_oom(session, reject)) {
                reject(@"PCM_PLAYER_FAILED", @"Failed to resume PCM player: the audio engine could not be started", nil);
            }
            return;
        }
        resolve(nil);
    } @catch (NSException *exception) {
        reject(@"PCM_PLAYER_FAILED",
               [NSString stringWithFormat:@"Failed to resume PCM player: %@", exception.reason], nil);
    }
}

- (void)so_seekPcmPlayer:(NSString *)playerId
              positionUs:(double)positionUs
                 resolve:(RCTPromiseResolveBlock)resolve
                      reject:(RCTPromiseRejectBlock)reject
{
    [self so_seekPcmPlayer:playerId positionUs:positionUs forcePlay:NO resolve:resolve reject:reject];
}

/** Seek; `forcePlay` starts playing from the target even if the player was paused or ended. */
- (void)so_seekPcmPlayer:(NSString *)playerId
              positionUs:(double)positionUs
               forcePlay:(BOOL)forcePlay
                 resolve:(RCTPromiseResolveBlock)resolve
                  reject:(RCTPromiseRejectBlock)reject
{
    if (playerId == nil || [playerId length] == 0) {
        reject(@"PCM_PLAYER_NOT_FOUND", @"playerId is required", nil);
        return;
    }
    std::string playerIdStr = [playerId UTF8String];

    auto session = pcmPlayerGet(playerIdStr);
    if (!session) {
        reject(@"PCM_PLAYER_NOT_FOUND",
               [NSString stringWithFormat:@"PCM player not found: %@", playerId], nil);
        return;
    }
    if (so_reject_if_terminal_oom(session, reject)) {
        return;
    }

    int64_t sampleIndex = (int64_t)((positionUs / 1e6) * session->sampleRate);
    if (sampleIndex < 0) sampleIndex = 0;

    // Check for live entry
    std::shared_ptr<PaLiveEntry> liveEntry;
    {
        std::lock_guard<std::mutex> lock(g_pcm_live_entries_mutex);
        auto it = g_pcm_live_entries.find(playerIdStr);
        if (it != g_pcm_live_entries.end()) liveEntry = it->second;
    }

    const bool resumePlayback = forcePlay || session->isPlaying.load();
    // False when playback was requested but the stopped engine (interruption, configuration
    // change) cannot be started again: the seek still moves the player, then rejects.
    bool engineRestarted = true;

    if (liveEntry) {
        // Validate seek range for live buffers
        int64_t oldest = liveEntry->oldestAvailablePos();
        int64_t newest = liveEntry->totalSamplesWritten;
        if (sampleIndex < oldest || sampleIndex > newest) {
            reject(@"PCM_PLAYER_SEEK_OUT_OF_RANGE",
                   [NSString stringWithFormat:@"Seek position %.0f us (sample %lld) is outside available range [%lld, %lld]",
                    positionUs, (long long)sampleIndex, (long long)oldest, (long long)newest], nil);
            return;
        }

        // Stop any current drain workers for this player.
        auto oldLiveWorker = pcm_take_live_worker(playerIdStr);
        if (oldLiveWorker) oldLiveWorker->stop();
        auto oldOfflineWorker = pcm_take_offline_worker(playerIdStr);
        if (oldOfflineWorker) oldOfflineWorker->stop();

        // A worker may have failed the pipeline while it was being joined.
        if (so_reject_if_terminal_oom(session, reject)) {
            return;
        }

        // Reset session for seek (preserve pause)
        @try {
            engineRestarted = session->resetForSeek(sampleIndex, resumePlayback);
        } @catch (NSException *e) {
            NSLog(@"Failed to seek PCM player: %@", e.reason);
            // The old workers are stopped and no new one starts, so the player is stalled.
            session->isPlaying.store(false);
            reject(@"PCM_PLAYER_FAILED",
                   [NSString stringWithFormat:@"Failed to seek PCM player: %@", e.reason], nil);
            return;
        }
        // The player was destroyed while the seek reset ran: start no new drain worker.
        if (session->destroyed) {
            reject(@"PCM_PLAYER_NOT_FOUND",
                   [NSString stringWithFormat:@"PCM player not found: %@", playerId], nil);
            return;
        }

        // Start new drain from seek position
        int32_t gen = session->drainGeneration.load();
        auto worker = std::make_shared<PcmLiveDrainWorker>(playerIdStr, session, liveEntry, gen, sampleIndex);
        try {
            worker->start();
        } catch (const PaBufferInvalidatedError &e) {
            reject(@"AUDIO_BUFFER_INVALIDATED",
                   [NSString stringWithUTF8String:e.what()] ?: @"Live buffer is invalidated", nil);
            return;
        }
        {
            std::lock_guard<std::mutex> lock(g_pcm_live_workers_mutex);
            g_pcm_live_workers[playerIdStr] = worker;
        }
    } else if (session->hasOfflineSource) {
        // Stop any current drain workers for this player.
        auto oldLiveWorker = pcm_take_live_worker(playerIdStr);
        if (oldLiveWorker) oldLiveWorker->stop();
        auto oldOfflineWorker = pcm_take_offline_worker(playerIdStr);
        if (oldOfflineWorker) oldOfflineWorker->stop();

        // A worker may have failed the pipeline while it was being joined.
        if (so_reject_if_terminal_oom(session, reject)) {
            return;
        }

        // Clamp to end for offline
        int64_t maxSamples = session->offlineTotalSamples;
        if (sampleIndex > maxSamples) sampleIndex = maxSamples;

        // Reset session for seek (preserve pause)
        @try {
            engineRestarted = session->resetForSeek(sampleIndex, resumePlayback);
        } @catch (NSException *e) {
            NSLog(@"Failed to seek PCM player: %@", e.reason);
            // The old workers are stopped and no new one starts, so the player is stalled.
            session->isPlaying.store(false);
            reject(@"PCM_PLAYER_FAILED",
                   [NSString stringWithFormat:@"Failed to seek PCM player: %@", e.reason], nil);
            return;
        }
        // The player was destroyed while the seek reset ran: start no new drain worker.
        if (session->destroyed) {
            reject(@"PCM_PLAYER_NOT_FOUND",
                   [NSString stringWithFormat:@"PCM player not found: %@", playerId], nil);
            return;
        }

        // Restart bounded offline drain from seek position.
        int32_t gen = session->drainGeneration.load();
        auto worker = std::make_shared<PcmOfflineDrainWorker>(
            playerIdStr,
            session,
            session->bufferId,
            gen,
            sampleIndex
        );
        worker->start();
        {
            std::lock_guard<std::mutex> lock(g_pcm_offline_workers_mutex);
            g_pcm_offline_workers[playerIdStr] = worker;
        }
    } else {
        reject(@"PCM_PLAYER_FAILED", @"No audio source available for seek", nil);
        return;
    }

    if (!engineRestarted) {
        if (session->destroyed) {
            reject(@"PCM_PLAYER_NOT_FOUND",
                   [NSString stringWithFormat:@"PCM player not found: %@", playerId], nil);
        } else if (!so_reject_if_terminal_oom(session, reject)) {
            reject(@"PCM_PLAYER_FAILED", @"Failed to play PCM player after the seek: the audio engine could not be started", nil);
        }
        return;
    }
    resolve(nil);
}

- (void)so_restartPcmPlayer:(NSString *)playerId
                     resolve:(RCTPromiseResolveBlock)resolve
                      reject:(RCTPromiseRejectBlock)reject
{
    if (playerId == nil || [playerId length] == 0) {
        reject(@"PCM_PLAYER_NOT_FOUND", @"playerId is required", nil);
        return;
    }
    std::string playerIdStr = [playerId UTF8String];

    // Find the live entry to determine start position
    std::shared_ptr<PaLiveEntry> liveEntry;
    {
        std::lock_guard<std::mutex> lock(g_pcm_live_entries_mutex);
        auto it = g_pcm_live_entries.find(playerIdStr);
        if (it != g_pcm_live_entries.end()) liveEntry = it->second;
    }

    double startUs = 0.0;
    if (liveEntry) {
        int64_t oldest = liveEntry->oldestAvailablePos();
        startUs = (double)oldest / (double)liveEntry->sampleRate * 1e6;
    }

    // restart() plays from the start whatever the state was: playing, paused or ended
    // (the end clears `isPlaying`, so a plain seek would stay paused at the start).
    [self so_seekPcmPlayer:playerId positionUs:startUs forcePlay:YES resolve:resolve reject:reject];
}

- (void)so_getPcmPlayerStatus:(NSString *)playerId
                      resolve:(RCTPromiseResolveBlock)resolve
                       reject:(RCTPromiseRejectBlock)reject
{
    if (playerId == nil || [playerId length] == 0) {
        reject(@"PCM_PLAYER_NOT_FOUND", @"playerId is required", nil);
        return;
    }
    auto session = pcmPlayerGet([playerId UTF8String]);
    if (!session) {
        reject(@"PCM_PLAYER_NOT_FOUND",
               [NSString stringWithFormat:@"PCM player not found: %@", playerId], nil);
        return;
    }
    if (so_reject_if_terminal_oom(session, reject)) {
        return;
    }
    // `ended` once the end of the buffer was played; `paused` also before the first play.
    NSString *state = session->endedEmitted.load()
                          ? @"ended"
                          : (session->isPlaying.load() ? @"playing" : @"paused");
    resolve(@{
        @"playerId" : [NSString stringWithUTF8String:session->playerId.c_str()],
        @"bufferId" : [NSString stringWithUTF8String:session->bufferId.c_str()],
        @"state" : state,
        @"positionUs" : @(session->getPositionUs()),
    });
}

- (void)so_destroyPcmPlayer:(NSString *)playerId
                     resolve:(RCTPromiseResolveBlock)resolve
                      reject:(RCTPromiseRejectBlock)reject
{
    if (playerId == nil || [playerId length] == 0) {
        resolve(nil); // idempotent
        return;
    }

    std::string playerIdStr = [playerId UTF8String];
    auto liveWorker = pcm_take_live_worker(playerIdStr);
    if (liveWorker) {
        liveWorker->stop();
    }
    auto offlineWorker = pcm_take_offline_worker(playerIdStr);
    if (offlineWorker) {
        offlineWorker->stop();
    }

    // Clean up live entry reference
    {
        std::lock_guard<std::mutex> lock(g_pcm_live_entries_mutex);
        g_pcm_live_entries.erase(playerIdStr);
    }

    std::shared_ptr<PcmPlayerSession> session;
    {
        std::lock_guard<std::mutex> lock(g_pcm_player_mutex);
        auto it = g_pcm_players.find(playerIdStr);
        if (it != g_pcm_players.end()) {
            session = it->second;
            g_pcm_players.erase(it);
        }
    }
    if (session) {
        // Also releases the session's own audio-session intent.
        session->destroy();
    }

    resolve(nil);
}

@end
