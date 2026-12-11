/**
 * SherpaOnnx+StreamingPipelineControl.mm
 *
 * Generic streaming pipeline control methods (stop, flush, reset, getStatus).
 * These work with any StreamingPipelineWorker registered in the global registry,
 * regardless of the specific pipeline type (enhancement, STT, TTS, etc.).
 */

#import "../../SherpaOnnx.h"
#import "../../lifecycle/SherpaOnnxPipelineControlQueue.h"
#import <React/RCTLog.h>
#include "../core/SherpaOnnx+StreamingPipeline.h"
#include <string>

@implementation SherpaOnnx (StreamingPipelineControl)

- (void)stopStreamingPipeline:(NSString *)pipelineId
                      resolve:(RCTPromiseResolveBlock)resolve
                       reject:(RCTPromiseRejectBlock)reject
{
  SherpaOnnxRunPipelineControl(pipelineId, @"PIPELINE_STOP_FAILED", reject, ^{
    std::string pid = [pipelineId UTF8String];
    std::shared_ptr<StreamingPipelineWorker> worker;
    {
        std::lock_guard<std::mutex> lock(g_streaming_pipeline_mutex);
        auto it = g_streaming_pipelines.find(pid);
        if (it == g_streaming_pipelines.end()) {
            if (so_find_finished_streaming_pipeline(pid)) {
                resolve(nil); // already finished: stop is an idempotent no-op
                return;
            }
            reject(@"PIPELINE_NOT_FOUND",
                   [NSString stringWithFormat:@"Streaming pipeline '%@' not found", pipelineId], nil);
            return;
        }
        worker = it->second;
    }
    so_mark_streaming_pipeline_stop_requested(pid, worker);
    // Stop (join) first, then drop the registry entry: a destroy that runs meanwhile still
    // finds the worker and waits for its stop instead of unloading the engine under it.
    worker->stop();
    StreamingPipelineStatus finalStatus;
    try {
        finalStatus = worker->getStatus();
    } catch (...) {
    }
    so_record_finished_streaming_pipeline(pid, finalStatus);
    {
        std::lock_guard<std::mutex> lock(g_streaming_pipeline_mutex);
        auto it = g_streaming_pipelines.find(pid);
        if (it != g_streaming_pipelines.end() && it->second == worker) {
            g_streaming_pipelines.erase(it);
        }
    }
    resolve(nil);
  });
}

- (void)flushStreamingPipeline:(NSString *)pipelineId
                       resolve:(RCTPromiseResolveBlock)resolve
                        reject:(RCTPromiseRejectBlock)reject
{
  SherpaOnnxRunPipelineControl(pipelineId, @"PIPELINE_FLUSH_FAILED", reject, ^{
    std::shared_ptr<StreamingPipelineWorker> worker;
    {
        std::lock_guard<std::mutex> lock(g_streaming_pipeline_mutex);
        auto it = g_streaming_pipelines.find(std::string([pipelineId UTF8String]));
        if (it == g_streaming_pipelines.end()) {
            if (so_find_finished_streaming_pipeline(std::string([pipelineId UTF8String]))) {
                resolve(nil); // already finished: nothing left to flush or reset
                return;
            }
            reject(@"PIPELINE_NOT_FOUND",
                   [NSString stringWithFormat:@"Streaming pipeline '%@' not found", pipelineId], nil);
            return;
        }
        worker = it->second;
    }

    try {
        auto future = worker->flush();
        future.get(); // Block until flush completes
        resolve(nil);
    } catch (const std::exception &e) {
        reject(@"PIPELINE_FLUSH_FAILED",
               [NSString stringWithUTF8String:e.what()], nil);
    }
  });
}

- (void)resetStreamingPipeline:(NSString *)pipelineId
                       resolve:(RCTPromiseResolveBlock)resolve
                        reject:(RCTPromiseRejectBlock)reject
{
  SherpaOnnxRunPipelineControl(pipelineId, @"PIPELINE_RESET_FAILED", reject, ^{
    std::shared_ptr<StreamingPipelineWorker> worker;
    {
        std::lock_guard<std::mutex> lock(g_streaming_pipeline_mutex);
        auto it = g_streaming_pipelines.find(std::string([pipelineId UTF8String]));
        if (it == g_streaming_pipelines.end()) {
            if (so_find_finished_streaming_pipeline(std::string([pipelineId UTF8String]))) {
                resolve(nil); // already finished: nothing left to flush or reset
                return;
            }
            reject(@"PIPELINE_NOT_FOUND",
                   [NSString stringWithFormat:@"Streaming pipeline '%@' not found", pipelineId], nil);
            return;
        }
        worker = it->second;
    }

    try {
        auto future = worker->reset();
        future.get(); // Block until reset completes
        resolve(nil);
    } catch (const std::exception &e) {
        reject(@"PIPELINE_RESET_FAILED",
               [NSString stringWithUTF8String:e.what()], nil);
    }
  });
}

- (void)getStreamingPipelineStatus:(NSString *)pipelineId
                           resolve:(RCTPromiseResolveBlock)resolve
                            reject:(RCTPromiseRejectBlock)reject
{
    std::shared_ptr<StreamingPipelineWorker> worker;
    {
        std::lock_guard<std::mutex> lock(g_streaming_pipeline_mutex);
        auto it = g_streaming_pipelines.find(std::string([pipelineId UTF8String]));
        if (it == g_streaming_pipelines.end()) {
            StreamingPipelineStatus finished;
            if (so_find_finished_streaming_pipeline(std::string([pipelineId UTF8String]), &finished)) {
                resolve(@{
                    @"pipelineId": pipelineId,
                    @"isRunning": @NO,
                    @"chunksProcessed": @((double)finished.chunksProcessed),
                    @"unitsRead": @((double)finished.unitsRead),
                    @"unitsWritten": @((double)finished.unitsWritten),
                    @"error": finished.error.empty() ? [NSNull null] : [NSString stringWithUTF8String:finished.error.c_str()],
                    @"errorCode": finished.errorCode.empty() ? [NSNull null] : [NSString stringWithUTF8String:finished.errorCode.c_str()],
                });
                return;
            }
            reject(@"PIPELINE_NOT_FOUND",
                   [NSString stringWithFormat:@"Streaming pipeline '%@' not found", pipelineId], nil);
            return;
        }
        worker = it->second;
    }

    auto status = worker->getStatus();
    resolve(@{
        @"pipelineId": pipelineId,
        @"isRunning": @(status.isRunning),
        @"chunksProcessed": @((double)status.chunksProcessed),
        @"unitsRead": @((double)status.unitsRead),
        @"unitsWritten": @((double)status.unitsWritten),
        @"error": status.error.empty() ? [NSNull null] : [NSString stringWithUTF8String:status.error.c_str()],
        @"errorCode": status.errorCode.empty() ? [NSNull null] : [NSString stringWithUTF8String:status.errorCode.c_str()],
    });
}

@end
