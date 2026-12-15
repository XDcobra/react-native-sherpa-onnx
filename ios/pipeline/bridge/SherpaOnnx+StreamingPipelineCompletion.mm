#import "SherpaOnnx+StreamingPipelineCompletion.h"
#include "common/SoReleaseNoThrow.h"
#include "SoShutdown.h"

#include <chrono>
#include <thread>

void so_start_streaming_pipeline_completion_watcher(
    SherpaOnnx *module,
    const std::string &pipelineId,
    std::shared_ptr<StreamingPipelineWorker> worker) {
  if (module == nil || worker == nullptr || pipelineId.empty()) {
    return;
  }

  __weak SherpaOnnx *weakModule = module;

  // A queued start can register after invalidate. It still belongs to the old module.
  const auto epoch = module.pipelineEpoch;
  std::thread([weakModule, pipelineId, worker, epoch]() {
    using namespace std::chrono_literals;

    bool stopping = false;
    while (worker->isRunning()) {
      if (!stopping && sherpaonnx::SoPipelineEpoch::expired(epoch)) {
        stopping = true;
        SoInvalidateStep("mark pipeline stopped", [&] {
          so_mark_streaming_pipeline_stop_requested(pipelineId, worker);
        });
        SoInvalidateStep("stop pipeline", [&] { worker->stop(); });
      }
      std::this_thread::sleep_for(20ms);
    }

    StreamingPipelineStatus status;
    try {
      status = worker->getStatus();
    } catch (const std::exception &e) {
      status.isRunning = false;
      status.error = e.what();
    } catch (...) {
      status.isRunning = false;
      status.error = "Unknown pipeline completion error";
    }

    StreamingPipelineStopRequest stopRequest;
    const bool stopRequested =
        so_peek_streaming_pipeline_stop_requested(pipelineId, &stopRequest);
    std::string reason;
    if (stopRequested && !stopRequest.errorBeforeStop.empty()) {
      // The worker had already failed when the stop arrived: report that
      // failure (with its code), not "stopped".
      reason = "error";
      status.error = stopRequest.errorBeforeStop;
      status.errorCode = stopRequest.errorCodeBeforeStop;
      status.errorBuffer = stopRequest.errorBufferBeforeStop;
    } else if (stopRequested) {
      reason = "stopped";
    } else if (status.hasError()) {
      reason = "error";
    } else if (status.outputFinalized) {
      reason = "outputFinalized";
    } else {
      reason = "completed";
    }

    // Tombstone before the registry entry goes: a control call in between finds one or the other.
    // The stop request is only looked up above; it is removed after the entry (below).
    // Only a run that ended in error keeps its error; the completion event below is unchanged.
    {
      StreamingPipelineStatus finalStatus = status;
      if (reason != "error") {
        finalStatus.error.clear();
        finalStatus.errorCode.clear();
        finalStatus.errorBuffer = StreamingPipelineErrorBuffer{};
      }
      so_record_finished_streaming_pipeline(pipelineId, finalStatus, true);
    }
    {
      std::lock_guard<std::mutex> lock(g_streaming_pipeline_mutex);
      auto it = g_streaming_pipelines.find(pipelineId);
      if (it != g_streaming_pipelines.end() && it->second.get() == worker.get()) {
        g_streaming_pipelines.erase(it);
      }
    }
    // Posted after the tombstone and the registry removal above. The event goes out first, then
    // completionHandled is set (a replacing start waits for it, so the replaced pipeline's
    // completion is sent before the new start goes on, as on Android) and the stop request is
    // removed last (a stop that inserts after this take sees the flag and removes its own).
    // The run drops its engine lease. Holding the worker until the main-queue event
    // is sent does not delay registry cleanup on the module method queue.
    dispatch_async(dispatch_get_main_queue(), ^{
      SherpaOnnx *strongModule = weakModule;
      if (strongModule == nil) {
        worker->completionHandled.store(true);
        so_take_streaming_pipeline_stop_requested(pipelineId);
        return;
      }

      NSString *pipelineIdNs =
          [NSString stringWithUTF8String:pipelineId.c_str()];
      NSString *reasonNs = [NSString stringWithUTF8String:reason.c_str()];
      NSString *errorNs =
          !status.hasError()
              ? nil
              : [NSString stringWithUTF8String:status.error.c_str()];

      NSMutableDictionary *payload = [NSMutableDictionary dictionaryWithDictionary:@{
        @"pipelineId": pipelineIdNs ?: @"",
        @"reason": reasonNs ?: @"completed",
        @"chunksProcessed": @((double)status.chunksProcessed),
        @"unitsRead": @((double)status.unitsRead),
        @"unitsWritten": @((double)status.unitsWritten),
      }];
      payload[@"error"] = errorNs ?: [NSNull null];
      payload[@"errorCode"] = status.errorCode.empty()
          ? [NSNull null]
          : ([NSString stringWithUTF8String:status.errorCode.c_str()] ?: [NSNull null]);
      // The provider of a `<MODULE>_PROVIDER_FAILED` failure: the rejection's userInfo.
      if (reason == "error") {
        NSString *providerNs = so_error_provider_of(status);
        if (providerNs != nil) payload[@"errorProvider"] = providerNs;
      }
      // The buffer the failure names (an output that went away): the rejection's userInfo.
      if (reason == "error" && !status.errorBuffer.empty()) {
        payload[@"errorBuffer"] = so_error_buffer_dictionary(status.errorBuffer);
      }

      [strongModule sendEventWithName:@"streamingPipelineCompleted" body:payload];
      worker->completionHandled.store(true);
      so_take_streaming_pipeline_stop_requested(pipelineId);
    });
    // The stop request is removed in the main-queue block, after the event was sent and
    // completionHandled was set: after the final state is recorded and the entry is gone, so a
    // control call in between still sees the stop.
    sherpaonnx::SoReleaseNoThrow([&] { worker->release(); });
  }).detach();
}

void so_register_and_start_streaming_pipeline(
    SherpaOnnx *module,
    const std::string &pipelineId,
    const std::shared_ptr<StreamingPipelineWorker> &worker) {
  {
    std::lock_guard<std::mutex> lock(g_streaming_pipeline_mutex);
    g_streaming_pipelines[pipelineId] = worker;
  }
  try {
    worker->start();
  } catch (...) {
    so_drop_streaming_pipeline(pipelineId, worker);
    throw;
  }
  try {
    so_start_streaming_pipeline_completion_watcher(module, pipelineId, worker);
  } catch (...) {
    // The worker runs but nothing would watch it: stop it, free what it owns and drop the entry.
    try {
      worker->stop();
      so_record_stopped_streaming_pipeline(pipelineId, worker);
      worker->release();
    } catch (...) {
    }
    so_drop_streaming_pipeline(pipelineId, worker);
    throw;
  }
}
