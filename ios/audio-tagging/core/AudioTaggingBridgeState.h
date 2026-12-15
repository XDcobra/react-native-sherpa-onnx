#pragma once

#ifdef __cplusplus

#import <Foundation/Foundation.h>

#include "sherpa-onnx-audio-tagging-wrapper.h"
#include "init/SoEngineRegistry.h"
#include "../../livePipeline/SoInstancePipelines.h"

#include <string>

/**
 * The audio tagging engines of the bridge, shared by the offline bridge, the live start and the
 * live worker: instance id -> engine, with leases (common/init/SoEngineRegistry.h). Every use holds
 * a lease while it touches the engine; a live pipeline holds one for its run.
 */
inline sherpaonnx::SoEngineRegistry<sherpaonnx::AudioTaggingWrapper> &AudioTaggingEngines() {
  static sherpaonnx::SoEngineRegistry<sherpaonnx::AudioTaggingWrapper> engines;
  return engines;
}

/** Busy policy: a new start stops the running pipeline of the instance (after its buffer check). */
inline SoInstancePipelines &AudioTaggingLivePipelines() {
  static SoInstancePipelines pipelines;
  return pipelines;
}

inline std::string AudioTaggingInstanceIdOf(NSString *instanceId) {
  return instanceId != nil ? std::string([instanceId UTF8String] ?: "") : std::string();
}

#endif
