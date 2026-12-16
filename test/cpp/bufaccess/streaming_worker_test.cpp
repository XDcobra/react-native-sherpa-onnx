#include "../../../ios/livePipeline/SoStreamingWorker.h"

#include <gtest/gtest.h>

#include <chrono>
#include <future>
#include <stdexcept>
#include <thread>
#include <vector>

namespace {
using namespace std::chrono_literals;

bool awaitEnd(const StreamingPipelineWorker &worker) {
  const auto deadline = std::chrono::steady_clock::now() + 5s;
  while (worker.isRunning() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::yield();
  }
  return !worker.isRunning();
}

// Hold a real worker at a command boundary, without timing the engine or the scheduler.
struct TestWorker final : SoStreamingWorker {
  TestWorker() : SoStreamingWorker({"TEST_OOM", "TEST_FAILED", "unknown", "TEST_FAILED"}) {}

  std::promise<void> entered, resume;
  std::future<void> resumed = resume.get_future();
  std::vector<char> calls;
  bool stopInsideFlush = false;
  std::function<void()> onStart;
  int summaries = 0;
  bool finishOnStep = false;
  std::function<void()> listener;
  std::atomic<int> releases{0};

  using SoStreamingWorker::stopRequested;
  int pending() const { return queueDepth(); }
  void listen(std::function<void()> wake) override {
    listener = std::move(wake);
  }
  void completed() override { ++summaries; }
  void started() override {
    if (onStart) onStart();
  }
  Step step() override { return finishOnStep ? Step::Done : Step::Wait; }
  void flushEngine(bool) override {
    calls.push_back('F');
    if (calls.size() == 1) {
      entered.set_value();
      EXPECT_EQ(resumed.wait_for(5s), std::future_status::ready);
      if (stopInsideFlush) stop();
    }
  }
  void resetEngine() override {
    calls.push_back('R');
    throw std::runtime_error("reset");
  }
  void releaseEngine() override { ++releases; }
};

TEST(StreamingWorker, CommandsAreFifoAndExceptionsStayWithTheirCommand) {
  auto worker = std::make_shared<TestWorker>();
  worker->start();
  auto first = worker->flush();
  ASSERT_EQ(worker->entered.get_future().wait_for(5s), std::future_status::ready);
  auto second = worker->reset();
  auto third = worker->flush();
  EXPECT_EQ(worker->pending(), 2);
  EXPECT_TRUE(worker->getStatus().isRunning);
  worker->resume.set_value();
  first.get();
  EXPECT_THROW(second.get(), std::runtime_error);
  third.get();
  worker->stop();
  EXPECT_EQ(worker->calls, (std::vector<char>{'F', 'R', 'F'}));
  EXPECT_FALSE(worker->getStatus().hasError());
  EXPECT_EQ(worker->summaries, 1);
}

TEST(StreamingWorker, StopFromFlushDoesNotWaitForConcurrentJoinOrRunPendingCommands) {
  auto worker = std::make_shared<TestWorker>();
  worker->stopInsideFlush = true;
  worker->start();
  auto first = worker->flush();
  ASSERT_EQ(worker->entered.get_future().wait_for(5s), std::future_status::ready);
  auto pending = worker->reset();
  auto stopping = std::async(std::launch::async, [worker] { worker->stop(); });
  auto releasing = std::async(std::launch::async, [worker] { worker->release(); });
  const auto deadline = std::chrono::steady_clock::now() + 2s;
  while (!worker->stopRequested() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::yield();
  }
  EXPECT_TRUE(worker->stopRequested());
  EXPECT_EQ(worker->flush().wait_for(0ms), std::future_status::ready);
  EXPECT_TRUE(worker->isRunning());  // no completion or replacement while still in the engine
  EXPECT_EQ(stopping.wait_for(0ms), std::future_status::timeout);
  EXPECT_EQ(releasing.wait_for(0ms), std::future_status::timeout);
  worker->resume.set_value();
  first.get();
  stopping.get();
  releasing.get();
  pending.get();
  EXPECT_EQ(worker->pending(), 0);
  EXPECT_EQ(worker->summaries, 0);
  EXPECT_EQ(worker->calls, (std::vector<char>{'F'}));
  EXPECT_EQ(worker->releases.load(), 1);
  EXPECT_FALSE(worker->isRunning());
  worker->reset().get();
  auto copiedListener = worker->listener;
  worker.reset();
  copiedListener();  // buffers copy their callbacks before removing a subscription
}

TEST(StreamingWorker, AQueuedCommandCannotMissTheLastDrain) {
  auto worker = std::make_shared<TestWorker>();
  worker->finishOnStep = true;
  worker->start();
  // Race the last empty read and cleanup, then issue one more after publication.
  auto first = worker->reset();
  EXPECT_TRUE(awaitEnd(*worker));
  auto last = worker->reset();
  EXPECT_EQ(first.wait_for(0ms), std::future_status::ready);
  EXPECT_EQ(last.wait_for(0ms), std::future_status::ready);
  last.get();
  worker->stop();
  EXPECT_EQ(worker->pending(), 0);
  EXPECT_EQ(worker->releases.load(), 1);
}

TEST(StreamingWorker, SecondStartThrowsWhileWorkerIsRunning) {
  auto worker = std::make_shared<TestWorker>();
  worker->start();
  EXPECT_THROW(worker->start(), std::runtime_error);
  EXPECT_TRUE(worker->isRunning());
  worker->stop();
  EXPECT_EQ(worker->releases.load(), 1);
}

TEST(StreamingWorker, StopBeforeStartPreventsLaunch) {
  auto worker = std::make_shared<TestWorker>();
  worker->stop();
  EXPECT_THROW(worker->start(), std::runtime_error);
  EXPECT_FALSE(worker->isRunning());
  EXPECT_FALSE(worker->listener);
}

TEST(StreamingWorker, FailedStartReleasesEngineAndClosesAdmission) {
  auto failed = std::make_shared<TestWorker>();
  std::future<void> duringStart;
  failed->onStart = [&] {
    duringStart = failed->reset();
    throw std::runtime_error("start");
  };
  EXPECT_THROW(failed->start(), std::runtime_error);
  EXPECT_EQ(failed->releases.load(), 1);
  EXPECT_FALSE(failed->isRunning());
  duringStart.get();
  failed->reset().get();
  failed->stop();
  EXPECT_EQ(failed->releases.load(), 1);
}

TEST(StreamingWorker, StopInStartedCallbackPreventsWorkAndLaterEvents) {
  auto worker = std::make_shared<TestWorker>();
  std::future<void> pending;
  worker->onStart = [&] {
    pending = worker->reset();
    worker->stop();
  };
  worker->start();
  EXPECT_TRUE(awaitEnd(*worker));
  worker->stop();
  pending.get();
  EXPECT_TRUE(worker->calls.empty());
  EXPECT_EQ(worker->summaries, 0);
  EXPECT_EQ(worker->releases.load(), 1);
}

TEST(StreamingWorker, LastReferenceMayGoDuringSelfStop) {
  auto worker = std::make_shared<TestWorker>();
  worker->stopInsideFlush = true;
  worker->start();
  auto first = worker->flush();
  ASSERT_EQ(worker->entered.get_future().wait_for(5s), std::future_status::ready);
  std::weak_ptr<TestWorker> weak = worker;
  auto resume = std::move(worker->resume);
  worker.reset();
  resume.set_value();
  first.get();
  const auto deadline = std::chrono::steady_clock::now() + 5s;
  while (!weak.expired() && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
  EXPECT_TRUE(weak.expired());
}

struct AudioWorker final : SoAudioStreamingWorker {
  explicit AudioWorker(const std::shared_ptr<PaLiveEntry> &input)
      : SoAudioStreamingWorker({"TEST_OOM", "TEST_FAILED", "unknown", "TEST_FAILED"}, input, 4) {
    cursorId_ = input->createCursorHandle();
  }
  int tails = 0;
  void processChunk(const std::vector<float> &chunk) override { count(1, chunk.size(), 0); }
  void flushEngine(bool endOfInput) override {
    if (endOfInput) ++tails;
  }
  void resetEngine() override {}
  void releaseEngine() override {}
};

TEST(StreamingWorker, AudioDrainsToEofAndReturnsCursorAndListener) {
  std::string id, code, message;
  ASSERT_TRUE(pa_create_live(16000, 1, 1.0, PaLiveSpoolOptions{}, false, 0,
                             &id, &code, &message));
  auto input = pa_get_live_entry(id);
  ASSERT_NE(input, nullptr);
  {
    auto neverStarted = std::make_shared<AudioWorker>(input);
    EXPECT_EQ(input->activeCursorCount(), 1);
  }
  EXPECT_EQ(input->activeCursorCount(), 0);
  auto worker = std::make_shared<AudioWorker>(input);
  worker->start();
  EXPECT_EQ(input->appendListenerCount(), 1u);
  worker->flush().get();
  const float samples[7] = {};
  EXPECT_TRUE(pa_append_samples_to_live(id, samples, 7, 16000, &code, &message));
  EXPECT_TRUE(pa_finalize_live(id, &code, &message));
  EXPECT_TRUE(awaitEnd(*worker));
  worker->stop();
  EXPECT_EQ(input->activeCursorCount(), 0);
  EXPECT_EQ(input->appendListenerCount(), 0u);
  EXPECT_EQ(worker->tails, 1);
  EXPECT_EQ(worker->getStatus().unitsRead, 7);
  EXPECT_EQ(worker->getStatus().chunksProcessed, 2);
  EXPECT_TRUE(pa_release_buffer(id));
}

TEST(StreamingWorker, AudioReleaseFailsWithTheInputCode) {
  std::string id, code, message;
  ASSERT_TRUE(pa_create_live(16000, 1, 1.0, PaLiveSpoolOptions{}, false, 0,
                             &id, &code, &message));
  auto input = pa_get_live_entry(id);
  ASSERT_NE(input, nullptr);
  auto worker = std::make_shared<AudioWorker>(input);
  worker->start();
  EXPECT_TRUE(pa_release_buffer(id));
  EXPECT_TRUE(awaitEnd(*worker));
  worker->stop();
  EXPECT_EQ(worker->getStatus().errorCode, "AUDIO_BUFFER_INVALIDATED");
  EXPECT_EQ(worker->tails, 0);
  EXPECT_EQ(input->activeCursorCount(), 0);
  EXPECT_EQ(input->appendListenerCount(), 0u);
}
}  // namespace
