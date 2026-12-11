#pragma once

#import "../../SherpaOnnx.h"
#include "../core/SherpaOnnx+StreamingPipeline.h"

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
