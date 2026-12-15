#pragma once

#ifdef __cplusplus

#import <Foundation/Foundation.h>

#include "sherpa-onnx-kws-engine-wrapper.h"
#include "init/SoEngineRegistry.h"
#include "../../livePipeline/SoInstancePipelines.h"

#include <string>

/**
 * The keyword spotting engines of the bridge, shared by the bridge and the streaming worker:
 * instance id -> engine, with leases (common/init/SoEngineRegistry.h). Every use holds a lease
 * while it touches the engine; a streaming pipeline holds one for its run.
 */
inline sherpaonnx::SoEngineRegistry<sherpaonnx::KwsEngineWrapper> &KwsEngines() {
  static sherpaonnx::SoEngineRegistry<sherpaonnx::KwsEngineWrapper> engines;
  return engines;
}

/** Busy policy: one stream per instance, a second start while one runs is refused. */
inline SoInstancePipelines &KwsPipelines() {
  static SoInstancePipelines pipelines;
  return pipelines;
}

inline std::string KwsInstanceIdOf(NSString *instanceId) {
  return instanceId != nil ? std::string([instanceId UTF8String] ?: "") : std::string();
}

#endif
