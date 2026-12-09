// The iOS PCM player session on the host: what a seek or a restart does to the play state once the
// end was played. The bridge's restart() resets with `resumePlayback = true`; a plain seek keeps
// the intent (the end clears `isPlaying`, so a seek after the end stays paused).
#include <gtest/gtest.h>

#import <AVFoundation/AVFoundation.h>

#include <atomic>
#include <chrono>
#include <memory>
#include <thread>
#include <vector>

#include "PcmPlayerRegistry.h"

// Defined in SherpaOnnx+PcmPlayer.mm in the app; nothing here owns drain workers.
void pcmPlayerStopAllDrainWorkers(void) {}

namespace {

constexpr int kRate = 16000;

template <typename Pred>
bool WaitFor(Pred pred, int maxMs) {
    for (int t = 0; t < maxMs && !pred(); t += 10) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return pred();
}

struct Fixture {
    std::shared_ptr<PcmPlayerSession> session = std::make_shared<PcmPlayerSession>();
    std::atomic<int> ended{0};
    bool ok = false;

    Fixture() {
        session->playerId = "p1";
        session->bufferId = "b1";
        session->sampleRate = kRate;
        session->audioEngine = [[AVAudioEngine alloc] init];
        session->playerNode = [[AVAudioPlayerNode alloc] init];
        session->playerNode.volume = 0.0f;
        session->audioFormat = [[AVAudioFormat alloc] initStandardFormatWithSampleRate:kRate channels:1];
        session->maxBufferedFrames = kRate * 4;
        session->resumeBufferedFrames = kRate;
        [session->audioEngine attachNode:session->playerNode];
        [session->audioEngine connect:session->playerNode
                                   to:session->audioEngine.mainMixerNode
                               format:session->audioFormat];
        NSError *err = nil;
        ok = [session->audioEngine startAndReturnError:&err];
        session->onEndedCallback = [this]() { ended.fetch_add(1); };
    }
    ~Fixture() { session->destroy(); }

    /** The whole source: `ms` of silence, then the end. */
    void Feed(int ms) {
        std::vector<float> chunk(kRate * ms / 1000, 0.0f);
        session->enqueueMonoFloat32(chunk.data(), (int32_t)chunk.size(), session->drainGeneration.load());
        session->markSourceExhausted();
    }
    void PlayToTheEnd(int ms) {
        [session->playerNode play];
        session->isPlaying.store(true);
        Feed(ms);
    }
};

}  // namespace

TEST(PcmPlayerSession, TheEndLeavesThePlayerNotPlaying) {
    Fixture f;
    if (!f.ok) GTEST_SKIP() << "no audio engine on this host";
    f.PlayToTheEnd(200);
    ASSERT_TRUE(WaitFor([&] { return f.ended.load() == 1; }, 3000));
    EXPECT_TRUE(f.session->endedEmitted.load());
    EXPECT_FALSE(f.session->isPlaying.load());
}

TEST(PcmPlayerSession, ASeekAfterTheEndKeepsThePauseAndRestartPlays) {
    Fixture f;
    if (!f.ok) GTEST_SKIP() << "no audio engine on this host";
    f.PlayToTheEnd(200);
    ASSERT_TRUE(WaitFor([&] { return f.ended.load() == 1; }, 3000));

    // A seek keeps the play intent: after the end that is "not playing".
    f.session->resetForSeek(0, f.session->isPlaying.load());
    EXPECT_FALSE(f.session->isPlaying.load());
    EXPECT_FALSE(f.session->endedEmitted.load());

    // restart() resets with resumePlayback = true: it plays from 0 and ends again.
    f.session->resetForSeek(0, true);
    EXPECT_TRUE(f.session->isPlaying.load());
    EXPECT_FALSE(f.session->endedEmitted.load());
    EXPECT_NEAR(f.session->getPositionUs(), 0.0, 50000.0);
    f.Feed(200);
    ASSERT_TRUE(WaitFor([&] { return f.ended.load() == 2; }, 3000));
    EXPECT_TRUE(f.session->endedEmitted.load());
}

TEST(PcmPlayerSession, RestartWhilePausedPlaysFromTheStart) {
    Fixture f;
    if (!f.ok) GTEST_SKIP() << "no audio engine on this host";
    f.PlayToTheEnd(3000);
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    f.session->pause();
    ASSERT_FALSE(f.session->isPlaying.load());
    EXPECT_GT(f.session->getPositionUs(), 200000.0);
    f.session->resetForSeek(0, true);
    EXPECT_TRUE(f.session->isPlaying.load());
    EXPECT_LT(f.session->getPositionUs(), 100000.0);
}

TEST(PcmPlayerSession, ResumeStartsAnEngineAnInterruptionStopped) {
    Fixture f;
    if (!f.ok) GTEST_SKIP() << "no audio engine on this host";
    [f.session->audioEngine stop];
    ASSERT_FALSE(f.session->audioEngine.isRunning);
    EXPECT_TRUE(f.session->resume());
    EXPECT_TRUE(f.session->audioEngine.isRunning);
    EXPECT_TRUE(f.session->isPlaying.load());
}

TEST(PcmPlayerSession, ASeekWithPlayStartsAnEngineAnInterruptionStopped) {
    Fixture f;
    if (!f.ok) GTEST_SKIP() << "no audio engine on this host";
    [f.session->audioEngine stop];
    EXPECT_TRUE(f.session->resetForSeek(0, true));
    EXPECT_TRUE(f.session->audioEngine.isRunning);
    EXPECT_TRUE(f.session->isPlaying.load());
}

TEST(PcmPlayerSession, AFailedPipelineStaysStopped) {
    Fixture f;
    if (!f.ok) GTEST_SKIP() << "no audio engine on this host";
    f.session->failPipeline("AUDIO_BUFFER_INVALIDATED", "released");
    EXPECT_FALSE(f.session->resume());
    EXPECT_FALSE(f.session->audioEngine.isRunning);
    // A seek with play does not bring a failed player back; it stays paused.
    EXPECT_TRUE(f.session->resetForSeek(0, true));
    EXPECT_FALSE(f.session->isPlaying.load());
}

TEST(PcmPlayerSession, ResumeOfADestroyedSessionReturnsFalse) {
    Fixture f;
    f.session->destroy();
    EXPECT_FALSE(f.session->resume());
}

TEST(PcmPlayerSession, ThePositionTimerSurvivesADestroy) {
    Fixture f;
    if (!f.ok) GTEST_SKIP() << "no audio engine on this host";
    std::atomic<int> ticks{0};
    f.session->onPositionCallback = [&](double) { ticks.fetch_add(1); };
    f.PlayToTheEnd(3000);
    f.session->startPositionReporting();
    ASSERT_TRUE(WaitFor([&] { return ticks.load() > 0; }, 2000));
    f.session->destroy();
    const int after = ticks.load();
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    EXPECT_LE(ticks.load(), after + 1);
}

TEST(PcmPlayerSession, ThePositionCallbackRunsOutsideTheLifecycleLock) {
    Fixture f;
    if (!f.ok) GTEST_SKIP() << "no audio engine on this host";
    std::atomic<int> ticks{0};
    // pause() takes the lifecycle lock: a callback invoked under it would deadlock here.
    f.session->onPositionCallback = [&](double) {
        f.session->pause();
        ticks.fetch_add(1);
    };
    f.PlayToTheEnd(3000);
    f.session->startPositionReporting();
    EXPECT_TRUE(WaitFor([&] { return ticks.load() > 0; }, 2000));
}
