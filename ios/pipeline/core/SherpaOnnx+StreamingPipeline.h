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

#include "ort/NativeRunGuard.h"
#include "SoError.h"

/**
 * The buffer a pipeline failure names (a live output that went away, LiveOutputState.h); the
 * completion hands it to JS as the rejection's `userInfo` (bufferId, bufferRole, bufferKind).
 * Empty (no role) when the failure names none.
 */
struct StreamingPipelineErrorBuffer {
  std::string bufferId;
  std::string bufferRole;
  std::string bufferKind;
  bool empty() const { return bufferRole.empty(); }
};

/** The buffer a caught worker failure names (a SoCodedError made from a buffer check), else empty. */
inline StreamingPipelineErrorBuffer so_error_buffer_of(const std::exception &e) {
  StreamingPipelineErrorBuffer out;
  if (const auto *coded = dynamic_cast<const SoCodedError *>(&e)) {
    if (coded->bufferRole() != nullptr) {
      out.bufferId = coded->bufferId();
      out.bufferRole = coded->bufferRole();
      out.bufferKind = coded->bufferKind() != nullptr ? coded->bufferKind() : "";
    }
  }
  return out;
}

struct StreamingPipelineStatus {
  bool isRunning = false;
  int64_t chunksProcessed = 0;
  int64_t unitsRead = 0;
  int64_t unitsWritten = 0;
  std::string error;
  /** Module error code of `error` (for example STT_OUT_OF_MEMORY), empty when the failure has none. */
  std::string errorCode;
  /**
   * The pipeline ended because its output buffer was finalized while it ran: a normal end
   * (completion reason `outputFinalized`), not a failure.
   */
  bool outputFinalized = false;
  /** The buffer `error` names (an output that went away), empty when none. */
  StreamingPipelineErrorBuffer errorBuffer;
  /** True when `error` has text beyond whitespace (the one rule with Android: blank is no error). */
  bool hasError() const {
    return error.find_first_not_of(" \t\r\n\f\v") != std::string::npos;
  }
};

/**
 * The provider of a `<MODULE>_PROVIDER_FAILED` failure (`errorProvider` of every status, completion
 * and VAD error event), empty for any other failure. Decided by the code; the name comes from the
 * one shared reader.
 */
inline std::string so_error_provider_name(const std::string &errorCode, const std::string &error) {
  if (!sherpaonnx::IsProviderFailedCode(errorCode)) return std::string();
  return sherpaonnx::ProviderFailureProvider(error);
}

/**
 * Module error code of a worker failure: the code of a SoCodedError (for example the input that
 * went away while the worker ran, LiveInputState.h, or a module out-of-memory code);
 * `outOfMemoryCode` for a std::bad_alloc or native text the shared detector (sherpaonnx::IsOutOfMemory)
 * reports as a process allocation failure (an accelerator's device-memory error is not one);
 * `<MODULE>_PROVIDER_FAILED` for a run that failed off cpu; otherwise `failureCode` (may be empty).
 */
inline std::string so_streaming_pipeline_error_code(
    const std::exception &e, const char *outOfMemoryCode, const char *failureCode) {
  if (const auto *coded = dynamic_cast<const SoCodedError *>(&e)) return coded->code();
  const std::string what = e.what();
  if (sherpaonnx::IsOutOfMemory(e)) {
    return outOfMemoryCode;
  }
  // A run that failed under a provider other than cpu names its code at the start
  // (`<MODULE>_PROVIDER_FAILED: ...`, ort/ProviderError.h RunEngine).
  const std::string providerCode = sherpaonnx::ProviderFailureCode(what);
  if (!providerCode.empty()) return providerCode;
  return failureCode;
}

class StreamingPipelineWorker {
public:
  std::string pipelineId;
  std::atomic<bool> running{false};
  /** Set by the completion watcher once its cleanup is done (see so_mark_streaming_pipeline_stop_requested). */
  std::atomic<bool> completionHandled{false};

  virtual ~StreamingPipelineWorker() = default;
  virtual void start() = 0;
  // After start returns, the completion watcher, control queue and lifecycle
  // queue may stop concurrently. Implementations must coalesce stop requests
  // and serialize joins. A joining stop must run off the worker's own thread.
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
  StreamingPipelineErrorBuffer errorBufferBeforeStop;
};
extern std::unordered_map<std::string, StreamingPipelineStopRequest> g_streaming_pipeline_stop_requests;
extern std::mutex g_streaming_pipeline_stop_requests_mutex;

// Call BEFORE worker->stop(); snapshots the worker's current error (if any). The request is dropped
// again only when the completion watcher of that worker already finished its cleanup.
void so_mark_streaming_pipeline_stop_requested(
    const std::string &pipelineId,
    const std::shared_ptr<StreamingPipelineWorker> &worker);
// Returns true when a stop was requested; fills the pre-stop error snapshot.
bool so_take_streaming_pipeline_stop_requested(
    const std::string &pipelineId,
    StreamingPipelineStopRequest *request = nullptr);

// Like take, but leaves the request in place (the completion path removes it last, after it
// recorded the final state, so a control call in between still sees the stop).
bool so_peek_streaming_pipeline_stop_requested(
    const std::string &pipelineId,
    StreamingPipelineStopRequest *request = nullptr);
// Removes the registry entry when it still holds [worker]. Stop and record the final state first,
// so a control call never sees an id that is neither live nor finished.
void so_drop_streaming_pipeline(
    const std::string &pipelineId,
    const std::shared_ptr<StreamingPipelineWorker> &worker);

// Finished-pipeline tombstones. A pipeline that completed (or was stopped) leaves the registry,
// but control calls that arrive afterwards (a stop that raced the completion) must still answer
// the same way: stop and status resolve, flush resolves unless the pipeline failed, and reset
// rejects (PIPELINE_NOT_RUNNING, or the stored error code of a failed pipeline). The set is
// bounded; ids that are not in it and not in the registry are unknown and keep PIPELINE_NOT_FOUND.
// With onlyIfAbsent an existing record is kept (the completion path owns the final state).
void so_record_finished_streaming_pipeline(
    const std::string &pipelineId,
    const StreamingPipelineStatus &finalStatus,
    bool onlyIfAbsent = false);
// Returns true when the id finished; fills the final status (isRunning is false).
bool so_find_finished_streaming_pipeline(
    const std::string &pipelineId,
    StreamingPipelineStatus *finalStatus = nullptr);
// Final status of a worker that is stopped or finished: like the completion event, only an
// error that existed before a stop request counts, an error caused by the stop itself does not.
StreamingPipelineStatus so_streaming_pipeline_final_status(
    const std::string &pipelineId,
    const std::shared_ptr<StreamingPipelineWorker> &worker);
// Records the final status of a worker that is stopped and dropped from the registry outside the
// control path (destroy or replace). Call after the worker was stopped; keeps an existing record.
void so_record_stopped_streaming_pipeline(
    const std::string &pipelineId,
    const std::shared_ptr<StreamingPipelineWorker> &worker);
// Module code of a stored failure: its errorCode, else PIPELINE_FAILED.
std::string so_streaming_pipeline_failure_code(const StreamingPipelineStatus &status);
// Module code and message of a flush or reset that reaches a finished pipeline: the stored
// error code (PIPELINE_FAILED when it has none) of a failed pipeline, otherwise PIPELINE_NOT_RUNNING.
void so_finished_streaming_pipeline_rejection(
    const std::string &pipelineId,
    const StreamingPipelineStatus &finished,
    std::string *code,
    std::string *message);
