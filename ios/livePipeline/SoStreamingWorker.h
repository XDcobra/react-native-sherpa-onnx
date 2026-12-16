#pragma once

#include "SoOutputState.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <exception>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

/**
 * One run per shared worker. The bridge registers it and calls start once. A repeated
 * start or a start after stop throws. listen and started run on the calling thread.
 * If launch fails, that thread releases the input and engine before propagating the
 * exception. The worker thread owns prepare, each engine step, commands and normal
 * cleanup. No worker lock spans an engine call, buffer access, event or join.
 *
 * Control, lifecycle and watcher threads may call flush/reset (enqueue), status and
 * stop/release concurrently. A callback may enqueue but must not wait on its own
 * worker. Commands run FIFO between steps. Stop closes admission. The current step or
 * command may finish, queued commands resolve without running at exit, later requests
 * resolve immediately. A command failure goes only to its future. Finished-handle
 * rejections are decided by the bridge before enqueue.
 *
 * Off-thread stop waits for launch and joins once, even after natural completion.
 * Worker callbacks (including VAD and diarization summaries) finish before it returns.
 * Already posted events, buffer notifications and the separate completion watcher can
 * still reach JS. A stop inside a worker or started callback only requests cancellation,
 * suppresses further direct events and never waits for the joiner. A buffer already
 * dispatching its listener snapshot may finish it. Running stays true through cleanup
 * for replacement.
 *
 * The thread holds a strong reference through input and engine release, settlement and
 * terminal status publication. Only then can derived members be destroyed. A never-run
 * worker gives its cursor back in its input owner's destructor. Append callbacks capture
 * only the wake signal, since a producer may already have copied one before removal.
 */
class SoStreamingWorker : public StreamingPipelineWorker,
                          public std::enable_shared_from_this<SoStreamingWorker> {
 public:
  ~SoStreamingWorker() override;
  void start() final;
  void stop() final;
  void release() final { stop(); }
  std::future<void> flush() final { return enqueue(Command::Flush); }
  std::future<void> reset() final { return enqueue(Command::Reset); }
  StreamingPipelineStatus getStatus() final;

 protected:
  struct Errors {
    const char *outOfMemory;
    const char *failure;
    const char *unknownMessage;
    const char *unknownCode;
  };
  explicit SoStreamingWorker(Errors errors, int idleMs = 10)
      : errors_(errors), idle_(idleMs) {}

  enum class Step { More, Wait, Done };
  virtual void listen(std::function<void()> wake) = 0;
  virtual void started() {}
  virtual void prepare() {}
  virtual Step step() = 0;
  virtual void flushEngine(bool endOfInput) = 0;
  virtual void resetEngine() = 0;
  virtual void completed() {}
  virtual void failed(const StreamingPipelineStatus &) {}
  virtual void outputFinalized() {}
  virtual void releaseInput() {}
  virtual void releaseEngine() = 0;

  int queueDepth() const;
  bool stopRequested() const { return stopping_.load(); }
  bool eventsAllowed() const { return !selfStopped_; }  // only on the emitting thread
  void count(int64_t chunks, int64_t read, int64_t written);

  SoLiveOutputs outputs_;
  mutable std::mutex statusMutex_;
  StreamingPipelineStatus status_;

 private:
  enum class Command { Flush, Reset };
  struct Request {
    Command command;
    std::promise<void> completion;
  };
  std::future<void> enqueue(Command command);
  void run();
  void finish();
  void recordFailure(const std::exception *error);
  void setRunning(bool value);

  const Errors errors_;
  const std::chrono::milliseconds idle_;
  const std::shared_ptr<std::condition_variable> wake_ = std::make_shared<std::condition_variable>();
  mutable std::mutex mutex_;
  std::deque<Request> queue_;
  bool launching_ = false;
  std::atomic<bool> stopping_{false};
  bool selfStopped_ = false;
  std::thread::id owner_;
  std::thread thread_;
  std::once_flag joinOnce_;
};

/** Audio workers share the cursor protocol, including the final drain and the input-gone check. */
class SoAudioStreamingWorker : public SoStreamingWorker {
 protected:
  SoAudioStreamingWorker(Errors errors, std::shared_ptr<PaLiveEntry> input, int chunkSize)
      : SoStreamingWorker(errors), chunkSize_(chunkSize), inputEntry_(std::move(input)) {}
  ~SoAudioStreamingWorker() override;
  virtual void processChunk(const std::vector<float> &chunk) = 0;

  int chunkSize_;
  int cursorId_ = -1;  // the start transfers ownership only once construction succeeds

 private:
  void listen(std::function<void()> wake) final;
  Step step() final;
  void releaseInput() final;
  std::shared_ptr<PaLiveEntry> inputEntry_;
  int appendListenerToken_ = -1;
};
