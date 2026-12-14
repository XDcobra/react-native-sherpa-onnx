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
#import "SherpaOnnx+StreamingPipelineCompletion.h"
#include "../core/SherpaOnnx+StreamingPipeline.h"
#include <string>

// A reset on a pipeline that already finished rejects like the JS handle: with the stored error
// code when it failed, otherwise PIPELINE_NOT_RUNNING. A flush resolves unless it failed.
static void SherpaOnnxRejectFinishedPipelineControl(
    RCTPromiseRejectBlock reject, NSString *pipelineId, const StreamingPipelineStatus &finished)
{
    std::string code, message;
    so_finished_streaming_pipeline_rejection(std::string([pipelineId UTF8String]), finished, &code, &message);
    reject([NSString stringWithUTF8String:code.c_str()] ?: (finished.error.empty() ? @"PIPELINE_NOT_RUNNING" : @"PIPELINE_FAILED"),
           [NSString stringWithUTF8String:message.c_str()] ?: @"Streaming pipeline already finished",
           finished.error.empty() || finished.errorBuffer.empty()
               ? nil
               : [NSError errorWithDomain:@"SherpaOnnx"
                                     code:0
                                 userInfo:so_error_buffer_dictionary(finished.errorBuffer)]);
}

/** The JS status of a pipeline (getStreamingPipelineStatus); `errorBuffer` only when the error names one. */
static NSDictionary *so_streaming_pipeline_status_dictionary(NSString *pipelineId,
                                                             const StreamingPipelineStatus &status)
{
    NSMutableDictionary *out = [NSMutableDictionary dictionaryWithDictionary:@{
        @"pipelineId": pipelineId,
        @"isRunning": @(status.isRunning),
        @"chunksProcessed": @((double)status.chunksProcessed),
        @"unitsRead": @((double)status.unitsRead),
        @"unitsWritten": @((double)status.unitsWritten),
        @"error": status.error.empty() ? [NSNull null] : ([NSString stringWithUTF8String:status.error.c_str()] ?: [NSNull null]),
        @"errorCode": status.errorCode.empty() ? [NSNull null] : ([NSString stringWithUTF8String:status.errorCode.c_str()] ?: [NSNull null]),
    }];
    if (!status.error.empty()) {
        NSString *providerNs = so_error_provider_of(status);
        if (providerNs != nil) out[@"errorProvider"] = providerNs;
    }
    if (!status.error.empty() && !status.errorBuffer.empty()) {
        out[@"errorBuffer"] = so_error_buffer_dictionary(status.errorBuffer);
    }
    return out;
}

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
    // The completion watcher may have recorded the final state already; that one wins.
    so_record_stopped_streaming_pipeline(pid, worker);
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
            StreamingPipelineStatus finished;
            if (so_find_finished_streaming_pipeline(std::string([pipelineId UTF8String]), &finished)) {
                if (finished.error.empty()) {
                    resolve(nil); // finished well: nothing left to flush
                } else {
                    SherpaOnnxRejectFinishedPipelineControl(reject, pipelineId, finished);
                }
                return;
            }
            reject(@"PIPELINE_NOT_FOUND",
                   [NSString stringWithFormat:@"Streaming pipeline '%@' not found", pipelineId], nil);
            return;
        }
        worker = it->second;
    }

    if (!worker->isRunning()) {
        // Ended but not yet removed: the same answer as after the removal, whatever the event timing.
        const StreamingPipelineStatus ended =
            so_streaming_pipeline_final_status(std::string([pipelineId UTF8String]), worker);
        if (ended.error.empty()) {
            resolve(nil);
        } else {
            SherpaOnnxRejectFinishedPipelineControl(reject, pipelineId, ended);
        }
        return;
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
            StreamingPipelineStatus finished;
            if (so_find_finished_streaming_pipeline(std::string([pipelineId UTF8String]), &finished)) {
                SherpaOnnxRejectFinishedPipelineControl(reject, pipelineId, finished);
                return;
            }
            reject(@"PIPELINE_NOT_FOUND",
                   [NSString stringWithFormat:@"Streaming pipeline '%@' not found", pipelineId], nil);
            return;
        }
        worker = it->second;
    }

    if (!worker->isRunning()) {
        // Ended but not yet removed: the same answer as after the removal, whatever the event timing.
        SherpaOnnxRejectFinishedPipelineControl(
            reject, pipelineId,
            so_streaming_pipeline_final_status(std::string([pipelineId UTF8String]), worker));
        return;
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
                resolve(so_streaming_pipeline_status_dictionary(pipelineId, finished));
                return;
            }
            reject(@"PIPELINE_NOT_FOUND",
                   [NSString stringWithFormat:@"Streaming pipeline '%@' not found", pipelineId], nil);
            return;
        }
        worker = it->second;
    }

    resolve(so_streaming_pipeline_status_dictionary(pipelineId, worker->getStatus()));
}

@end
