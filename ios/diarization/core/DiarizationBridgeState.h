#pragma once

#ifdef __cplusplus

#import <Foundation/Foundation.h>

#include "sherpa-onnx-diarization-wrapper.h"
#include "sherpa-onnx-streaming-diarization-wrapper.h"
#include "init/SoEngineRegistry.h"
#include "../../livePipeline/SoInstancePipelines.h"

#include <string>

/**
 * The diarization engines of the bridge: instance id -> engine, with leases
 * (common/init/SoEngineRegistry.h), one registry per engine kind. Every use holds a lease while it
 * touches the engine; a streaming pipeline holds one for its run. A diarization engine takes its
 * embedding model from the process-wide embedding model cache, not from the speaker embedding
 * registries.
 */
inline sherpaonnx::SoEngineRegistry<sherpaonnx::DiarizationWrapper> &DiarizationOfflineEngines() {
  static sherpaonnx::SoEngineRegistry<sherpaonnx::DiarizationWrapper> engines;
  return engines;
}

inline sherpaonnx::SoEngineRegistry<sherpaonnx::StreamingDiarizationWrapper> &DiarizationStreamingEngines() {
  static sherpaonnx::SoEngineRegistry<sherpaonnx::StreamingDiarizationWrapper> engines;
  return engines;
}

/** Busy policy: a new start stops the running pipeline of the instance (after its buffer check). */
inline SoInstancePipelines &DiarizationLivePipelines() {
  static SoInstancePipelines pipelines;
  return pipelines;
}

inline std::string DiarizationInstanceIdOf(NSString *instanceId) {
  return instanceId != nil ? std::string([instanceId UTF8String] ?: "") : std::string();
}

#endif
