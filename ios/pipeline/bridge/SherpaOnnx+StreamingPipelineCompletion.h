#pragma once

#import "../../SherpaOnnx.h"
#include "../core/SherpaOnnx+StreamingPipeline.h"

/** `{ bufferId, bufferRole, bufferKind }` of a failure that names a buffer (event and status). */
static inline NSDictionary *so_error_buffer_dictionary(const StreamingPipelineErrorBuffer &buffer) {
  return @{
    @"bufferId" : [NSString stringWithUTF8String:buffer.bufferId.c_str()] ?: @"",
    @"bufferRole" : [NSString stringWithUTF8String:buffer.bufferRole.c_str()] ?: @"",
    @"bufferKind" : [NSString stringWithUTF8String:buffer.bufferKind.c_str()] ?: @"",
  };
}

/**
 * `errorProvider` of a `<MODULE>_PROVIDER_FAILED` failure (event and status), nil for any other
 * failure. Decided by the stored code; the provider name comes from the one shared reader
 * (sherpaonnx::ProviderFailureProvider), JS reads no text.
 */
static inline NSString *so_error_provider_of(const StreamingPipelineStatus &status) {
  if (!sherpaonnx::IsProviderFailedCode(status.errorCode)) return nil;
  // A provider that is not valid UTF-8 is still a provider failure: unknown, as in JS.
  return [NSString stringWithUTF8String:sherpaonnx::ProviderFailureProvider(status.error).c_str()] ?: @"unknown";
}

/**
 * The error a control call on a finished, failed pipeline rejects with, like the rejection of
 * `completed` in JS: `userInfo` `{ provider, phase: 'run' }` for a `<MODULE>_PROVIDER_FAILED`
 * failure, else the buffer the failure names, else nil.
 */
static inline NSError *so_finished_pipeline_failure_error(const StreamingPipelineStatus &status) {
  if (!status.hasError()) return nil;
  NSString *provider = so_error_provider_of(status);
  if (provider != nil) {
    return [NSError errorWithDomain:@"SherpaOnnx"
                               code:0
                           userInfo:@{@"provider" : provider, @"phase" : @"run"}];
  }
  if (status.errorBuffer.empty()) return nil;
  return [NSError errorWithDomain:@"SherpaOnnx"
                             code:0
                         userInfo:so_error_buffer_dictionary(status.errorBuffer)];
}

void so_start_streaming_pipeline_completion_watcher(
    SherpaOnnx *module,
    const std::string &pipelineId,
    std::shared_ptr<StreamingPipelineWorker> worker);

/**
 * Registers `worker` under `pipelineId`, starts it, then watches its completion. A start() that
 * throws leaves no registry entry and no watcher behind (the worker undoes its own setup) and
 * rethrows. A watcher that cannot be created after a good start stops and releases the worker,
 * drops its entry and rethrows. Either way the caller rejects the start and nothing reports the
 * id as running.
 */
void so_register_and_start_streaming_pipeline(
    SherpaOnnx *module,
    const std::string &pipelineId,
    const std::shared_ptr<StreamingPipelineWorker> &worker);
