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
#include <unordered_map>
#include <unordered_set>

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
 * that starts with that code, or native text that names a bad_alloc, otherwise `failureCode` (may be empty).
 */
inline std::string so_streaming_pipeline_error_code(
    const std::exception &e, const char *outOfMemoryCode, const char *failureCode) {
  const std::string what = e.what();
  if (dynamic_cast<const std::bad_alloc *>(&e) != nullptr ||
      what.rfind(outOfMemoryCode, 0) == 0 ||
      what.find("bad_alloc") != std::string::npos) {
    return outOfMemoryCode;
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
extern std::unordered_set<std::string> g_streaming_pipeline_stop_requests;
extern std::mutex g_streaming_pipeline_stop_requests_mutex;

void so_mark_streaming_pipeline_stop_requested(const std::string &pipelineId);
bool so_take_streaming_pipeline_stop_requested(const std::string &pipelineId);
