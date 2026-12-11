#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <future>
#include <exception>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <deque>
#include <unordered_map>
#include <unordered_set>

#include "ort/NativeRunGuard.h"

struct StreamingPipelineStatus {
  bool isRunning = false;
  int64_t chunksProcessed = 0;
  int64_t unitsRead = 0;
  int64_t unitsWritten = 0;
  std::string error;
  /** Module error code of `error` (for example STT_OUT_OF_MEMORY), empty when the failure has none. */
  std::string errorCode;
};

/**
 * Module error code of a worker failure: `outOfMemoryCode` for a std::bad_alloc, a message
 * that starts with that code, or native text the shared detector (sherpaonnx::IsOutOfMemory) reports
 * as a process allocation failure (an accelerator's device-memory error is not one);
 * `<MODULE>_PROVIDER_FAILED` for a run that failed off cpu; otherwise `failureCode` (may be empty).
 */
inline std::string so_streaming_pipeline_error_code(
    const std::exception &e, const char *outOfMemoryCode, const char *failureCode) {
  const std::string what = e.what();
  if (sherpaonnx::IsOutOfMemory(e) || what.rfind(outOfMemoryCode, 0) == 0) {
    return outOfMemoryCode;
  }
  // A run that failed under a provider other than cpu names its code at the start
  // (`<MODULE>_PROVIDER_FAILED: ...`, ort/ProviderError.h RunEngine).
  if (sherpaonnx::IsProviderFailureMessage(what)) {
    return what.substr(0, what.find(':'));
  }
  return failureCode;
}

class StreamingPipelineWorker {
public:
  std::string pipelineId;
  std::atomic<bool> running{false};

  virtual ~StreamingPipelineWorker() = default;
  virtual void start() = 0;
  virtual void stop() = 0;
  virtual std::future<void> flush() = 0;
  virtual std::future<void> reset() = 0;
  virtual StreamingPipelineStatus getStatus() = 0;
  virtual void release() = 0;

  bool isRunning() const { return running.load(); }
};

// Global streaming pipeline registry
extern std::unordered_map<std::string, std::shared_ptr<StreamingPipelineWorker>> g_streaming_pipelines;
extern std::mutex g_streaming_pipeline_mutex;

// Tracks explicit stop requests so terminal completion can distinguish
// normal drain completion from user-requested stop.
// A stop request also records the worker error that existed at request time:
// an error recorded before the stop wins over "stopped" in the completion.
struct StreamingPipelineStopRequest {
  std::string errorBeforeStop;
  std::string errorCodeBeforeStop;
};
extern std::unordered_map<std::string, StreamingPipelineStopRequest> g_streaming_pipeline_stop_requests;
extern std::mutex g_streaming_pipeline_stop_requests_mutex;

// Call BEFORE worker->stop(); snapshots the worker's current error (if any).
void so_mark_streaming_pipeline_stop_requested(
    const std::string &pipelineId,
    const std::shared_ptr<StreamingPipelineWorker> &worker);
// Returns true when a stop was requested; fills the pre-stop error snapshot.
bool so_take_streaming_pipeline_stop_requested(
    const std::string &pipelineId,
    StreamingPipelineStopRequest *request = nullptr);

// Finished-pipeline tombstones. A pipeline that completed (or was stopped) leaves the registry,
// but control calls that arrive afterwards (a stop that raced the completion) must still resolve
// as no-ops. The set is bounded (oldest dropped first); ids that are not in it and not in the
// registry are unknown and keep PIPELINE_NOT_FOUND.
void so_record_finished_streaming_pipeline(
    const std::string &pipelineId,
    const StreamingPipelineStatus &finalStatus);
// Returns true when the id finished; fills the final status (isRunning is false).
bool so_find_finished_streaming_pipeline(
    const std::string &pipelineId,
    StreamingPipelineStatus *finalStatus = nullptr);
