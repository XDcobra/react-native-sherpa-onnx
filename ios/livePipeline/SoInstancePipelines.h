/**
 * SoInstancePipelines.h
 *
 * The live pipeline of each engine instance, for the busy policy of a start (decided after the
 * buffer check, the same as Android's InstancePipelines):
 * - a module that runs one stream per instance (STT, KWS, TTS) refuses a second start while
 *   isRunning (`<MODULE>_PIPELINE_ALREADY_RUNNING`);
 * - every other module stops the old pipeline first (stopActive: stop, record, drop through the
 *   streaming pipeline registry), so a start replaces the running one.
 *
 * A migrated start also reserves the instance before it leases anything and commits once its
 * worker is registered (common/SoStartReservations.h): a quiesce (stopActive, the destroy / re-init
 * step) revokes the reservations first, so a start that was on its way stops its own worker.
 *
 * Holds no lock while it stops a worker or a caller rejects.
 */

#pragma once

#include "../pipeline/core/SherpaOnnx+StreamingPipeline.h"
#include "SoStartReservations.h"

#include <algorithm>
#include <chrono>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>

/**
 * Stops `worker`, waits up to `timeout` and, once it stopped, records its final state, drops it
 * from the registry and releases it. False when it still runs (nothing recorded or dropped).
 *
 * Same order as Android (ActivePipelineStop / InstancePipelines wait until the registry entry is
 * gone, which happens after the completion was posted): once the worker stopped, this also waits
 * for its completion watcher to have sent `streamingPipelineCompleted` (reason `stopped`), so the
 * replaced pipeline's completion is posted before the replacing start goes on. That second wait
 * is short (the watcher polls every 20 ms) and bounded; a stopped worker is never refused for it.
 */
inline bool so_stop_pipeline_for_replace(const std::string &pipelineId,
                                         const std::shared_ptr<StreamingPipelineWorker> &worker,
                                         std::chrono::milliseconds timeout = std::chrono::seconds(120)) {
  so_mark_streaming_pipeline_stop_requested(pipelineId, worker);
  worker->stop();
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (worker->isRunning() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  if (worker->isRunning()) return false;
  const auto completionDeadline =
      std::min(deadline, std::chrono::steady_clock::now() + std::chrono::seconds(2));
  while (!worker->completionHandled.load() &&
         std::chrono::steady_clock::now() < completionDeadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  so_record_stopped_streaming_pipeline(pipelineId, worker);
  so_drop_streaming_pipeline(pipelineId, worker);
  worker->release();
  return true;
}

class SoInstancePipelines {
 public:
  using Reservation = sherpaonnx::SoPipelineTracker::Reservation;

  /** A start announces itself (first step of a migrated start, before any lease). */
  Reservation reserve(const std::string &instanceId) { return tracker_.reserve(instanceId); }

  /**
   * Remembers `pipelineId` as the live pipeline of `instanceId`. Not for a start: a start records
   * its pipeline through `reservation.commit(pipelineId)`, which tracks it only when no quiesce
   * ran since the reservation (a bare track after the worker started is invisible to a concurrent
   * destroy / re-init).
   */
  void track(const std::string &instanceId, const std::string &pipelineId) {
    tracker_.track(instanceId, pipelineId);
  }

  /** The id of the pipeline tracked for `instanceId` (a stale id of an ended one is possible), or "". */
  std::string activeId(const std::string &instanceId) { return tracker_.activeId(instanceId); }

  /** True while the pipeline of `instanceId` is registered and running. */
  bool isRunning(const std::string &instanceId) {
    const std::string pipelineId = tracker_.activeId(instanceId);
    if (pipelineId.empty()) return false;
    std::lock_guard<std::mutex> lock(g_streaming_pipeline_mutex);
    auto it = g_streaming_pipelines.find(pipelineId);
    return it != g_streaming_pipelines.end() && it->second && it->second->isRunning();
  }

  /**
   * The quiesce step of a destroy or re-init: revokes the starts that are on their way, then stops
   * the pipeline of `instanceId` like replaceActive does.
   */
  bool stopActive(const std::string &instanceId,
                  std::chrono::milliseconds timeout = std::chrono::seconds(120)) {
    return stopTracked(tracker_.quiesceTarget(instanceId), instanceId, timeout);
  }

  /**
   * Stops the pipeline of `instanceId` (if one is registered), records its final state and drops
   * it from the registry: the same stop -> record -> drop as a replaced pipeline elsewhere.
   * False when it still runs after `timeout` (it stays tracked and registered): the start that
   * replaces it is rejected with `<MODULE>_PIPELINE_ALREADY_RUNNING`, never run next to it. A
   * start that replaces the old pipeline calls this one (it must not revoke its own reservation).
   */
  bool replaceActive(const std::string &instanceId,
                     std::chrono::milliseconds timeout = std::chrono::seconds(120)) {
    return stopTracked(tracker_.activeId(instanceId), instanceId, timeout);
  }

 private:
  bool stopTracked(const std::string &pipelineId, const std::string &instanceId,
                   std::chrono::milliseconds timeout) {
    if (pipelineId.empty()) return true;
    std::shared_ptr<StreamingPipelineWorker> worker;
    {
      std::lock_guard<std::mutex> lock(g_streaming_pipeline_mutex);
      auto it = g_streaming_pipelines.find(pipelineId);
      if (it != g_streaming_pipelines.end()) worker = it->second;
    }
    if (worker && !so_stop_pipeline_for_replace(pipelineId, worker, timeout)) {
      return false;  // still running: stays tracked
    }
    tracker_.untrack(instanceId, pipelineId);
    return true;
  }

  sherpaonnx::SoPipelineTracker tracker_;
};
