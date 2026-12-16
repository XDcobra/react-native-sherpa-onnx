#include "SoStreamingWorker.h"

#include "LiveInputState.h"
#include "common/SoReleaseNoThrow.h"

#include <stdexcept>

using sherpaonnx::SoReleaseNoThrow;

SoStreamingWorker::~SoStreamingWorker() {
  if (!thread_.joinable()) return;
  // Only the last reference can get here. In particular, self-stop never detaches
  // a live run out from under a concurrent stop or replacement.
  if (thread_.get_id() == std::this_thread::get_id()) thread_.detach();
  else thread_.join();
}

void SoStreamingWorker::start() {
  // A synchronous started callback may release its reference before the thread exists.
  auto self = shared_from_this();
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (stopping_) throw std::runtime_error("Cannot restart a stopped pipeline");
    if (running.load()) throw std::runtime_error("Pipeline already started");
    launching_ = true;
    owner_ = std::this_thread::get_id();
    setRunning(true);
  }
  try {
    listen([signal = wake_] { signal->notify_one(); });
    started();
    std::lock_guard<std::mutex> lock(mutex_);
    thread_ = std::thread([self] { self->run(); });
    owner_ = thread_.get_id();
    launching_ = false;
  } catch (...) {
    SoReleaseNoThrow([this] { releaseInput(); });
    SoReleaseNoThrow([this] { releaseEngine(); });
    finish();
    throw;
  }
  wake_->notify_all();
}

void SoStreamingWorker::stop() {
  {
    std::unique_lock<std::mutex> lock(mutex_);
    if (!stopping_) {
      stopping_ = true;
      wake_->notify_all();
    }
    if (owner_ == std::this_thread::get_id()) {
      selfStopped_ = true;
      return;  // never enter call_once behind someone already joining us
    }
    wake_->wait(lock, [this] { return !launching_; });
  }
  std::call_once(joinOnce_, [this] {
    if (thread_.joinable()) thread_.join();
  });
}

std::future<void> SoStreamingWorker::enqueue(Command command) {
  Request request{command, {}};
  auto future = request.completion.get_future();
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (stopping_ || !running.load()) {
      SoReleaseNoThrow([&] { request.completion.set_value(); });
      return future;
    }
    queue_.push_back(std::move(request));
  }
  wake_->notify_one();
  return future;
}

int SoStreamingWorker::queueDepth() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return static_cast<int>(queue_.size());
}

void SoStreamingWorker::run() {
  try {
    if (!stopRequested()) prepare();
    for (;;) {
      std::unique_lock<std::mutex> lock(mutex_);
      // Bound this batch so producers cannot starve input. Pop before dispatch:
      // even a synchronous event handler can enqueue, read status or stop.
      size_t remaining = queue_.size();
      while (remaining > 0 && !stopping_) {
        --remaining;
        Request request = std::move(queue_.front());
        queue_.pop_front();
        lock.unlock();
        try {
          if (request.command == Command::Flush) flushEngine(false);
          else resetEngine();
          request.completion.set_value();
        } catch (...) {
          request.completion.set_exception(std::current_exception());
        }
        lock.lock();
      }
      if (stopping_) break;
      lock.unlock();
      const Step result = step();
      if (result == Step::Done) break;
      if (result == Step::Wait) {
        lock.lock();
        if (!stopping_ && queue_.empty()) wake_->wait_for(lock, idle_);
      }
    }
    if (eventsAllowed()) completed();
  } catch (const std::exception &e) {
    SoReleaseNoThrow([&] { recordFailure(&e); });
  } catch (...) {
    SoReleaseNoThrow([this] { recordFailure(nullptr); });
  }
  SoReleaseNoThrow([this] { releaseInput(); });
  SoReleaseNoThrow([this] { releaseEngine(); });
  finish();
}

void SoStreamingWorker::finish() {
  std::lock_guard<std::mutex> lock(mutex_);
  stopping_ = true;
  launching_ = false;
  owner_ = {};
  while (!queue_.empty()) {
    // One bad promise must never prevent settlement of the other waiters.
    SoReleaseNoThrow([this] { queue_.front().completion.set_value(); });
    queue_.pop_front();
  }
  setRunning(false);
  wake_->notify_all();
}

void SoStreamingWorker::setRunning(bool value) {
  std::lock_guard<std::mutex> lock(statusMutex_);
  running.store(value);
}

StreamingPipelineStatus SoStreamingWorker::getStatus() {
  std::lock_guard<std::mutex> lock(statusMutex_);
  auto result = status_;
  result.isRunning = running.load();
  return result;
}

void SoStreamingWorker::count(int64_t chunks, int64_t read, int64_t written) {
  std::lock_guard<std::mutex> lock(statusMutex_);
  status_.chunksProcessed += chunks;
  status_.unitsRead += read;
  status_.unitsWritten += written;
}

void SoStreamingWorker::recordFailure(const std::exception *error) {
  SoError gone;
  const auto refusal = error ? so_output_refusal(*error, outputs_, &gone) : SoOutputRefusal::None;
  {
    std::lock_guard<std::mutex> lock(statusMutex_);
    if (refusal == SoOutputRefusal::Finalized) {
      status_.outputFinalized = true;
    } else if (refusal == SoOutputRefusal::Gone) {
      so_set_output_gone_failure(gone, &status_.error, &status_.errorCode, &status_.errorBuffer);
    } else if (error) {
      status_.error = error->what();
      status_.errorCode = so_streaming_pipeline_error_code(*error, errors_.outOfMemory, errors_.failure);
      status_.errorBuffer = so_error_buffer_of(*error);
    } else {
      status_.error = errors_.unknownMessage;
      status_.errorCode = errors_.unknownCode;
    }
  }
  if (!eventsAllowed()) return;
  if (refusal == SoOutputRefusal::Finalized) outputFinalized();
  else failed(getStatus());
}

SoAudioStreamingWorker::~SoAudioStreamingWorker() {
  SoReleaseNoThrow([this] { releaseInput(); });
}

void SoAudioStreamingWorker::listen(std::function<void()> wake) {
  appendListenerToken_ = inputEntry_->addAppendListener(std::move(wake));
}

SoStreamingWorker::Step SoAudioStreamingWorker::step() {
  auto chunk = inputEntry_->drainCursor(cursorId_, chunkSize_);
  if (!chunk.empty()) {
    processChunk(chunk);
    return Step::More;
  }
  if (!so_live_audio_cursor_done(inputEntry_, cursorId_)) return Step::Wait;
  flushEngine(true);
  return Step::Done;
}

void SoAudioStreamingWorker::releaseInput() {
  if (cursorId_ >= 0 && inputEntry_) {
    inputEntry_->releaseCursor(cursorId_);
    cursorId_ = -1;
  }
  if (appendListenerToken_ >= 0 && inputEntry_) {
    inputEntry_->removeAppendListener(appendListenerToken_);
    appendListenerToken_ = -1;
  }
  inputEntry_.reset();
}
