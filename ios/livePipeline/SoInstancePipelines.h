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
 * Holds no lock while it stops a worker or a caller rejects.
 */

#pragma once

#include "../pipeline/core/SherpaOnnx+StreamingPipeline.h"

#include <chrono>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>

class SoInstancePipelines {
 public:
  /** Remembers `pipelineId` as the live pipeline of `instanceId` (after it started). */
  void track(const std::string &instanceId, const std::string &pipelineId) {
    std::lock_guard<std::mutex> lock(mutex_);
    active_[instanceId] = pipelineId;
  }

  /** True while the pipeline of `instanceId` is registered and running. */
  bool isRunning(const std::string &instanceId) {
    const std::string pipelineId = activeId(instanceId);
    if (pipelineId.empty()) return false;
    std::lock_guard<std::mutex> lock(g_streaming_pipeline_mutex);
    auto it = g_streaming_pipelines.find(pipelineId);
    return it != g_streaming_pipelines.end() && it->second && it->second->isRunning();
  }

  /**
   * Stops the pipeline of `instanceId` (if one is registered), records its final state and drops
   * it from the registry: the same stop -> record -> drop as a replaced pipeline elsewhere.
   */
  void stopActive(const std::string &instanceId) {
    std::string pipelineId;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      auto it = active_.find(instanceId);
      if (it == active_.end()) return;
      pipelineId = it->second;
      active_.erase(it);
    }
    std::shared_ptr<StreamingPipelineWorker> worker;
    {
      std::lock_guard<std::mutex> lock(g_streaming_pipeline_mutex);
      auto it = g_streaming_pipelines.find(pipelineId);
      if (it != g_streaming_pipelines.end()) worker = it->second;
    }
    if (!worker) return;  // finished and dropped already
    so_mark_streaming_pipeline_stop_requested(pipelineId, worker);
    worker->stop();
    using namespace std::chrono_literals;
    const auto deadline = std::chrono::steady_clock::now() + 120s;
    while (worker->isRunning() && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(20ms);
    }
    so_record_stopped_streaming_pipeline(pipelineId, worker);
    so_drop_streaming_pipeline(pipelineId, worker);
    worker->release();
  }

 private:
  std::string activeId(const std::string &instanceId) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = active_.find(instanceId);
    return it == active_.end() ? std::string() : it->second;
  }

  std::mutex mutex_;
  std::unordered_map<std::string, std::string> active_;
};
