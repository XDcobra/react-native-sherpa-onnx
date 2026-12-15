#pragma once

#ifdef __cplusplus

#import <Foundation/Foundation.h>

#include "sherpa-onnx-slid-wrapper.h"
#include "init/SoEngineRegistry.h"
#include "../../livePipeline/SoInstancePipelines.h"

#include <string>

/**
 * The language identification engines of the bridge, shared by the offline bridge, the live start
 * and the live worker: instance id -> engine, with leases (common/init/SoEngineRegistry.h). Every
 * use holds a lease while it touches the engine; a live pipeline holds one for its run.
 */
inline sherpaonnx::SoEngineRegistry<sherpaonnx::SpokenLanguageIdWrapper> &SlidEngines() {
  static sherpaonnx::SoEngineRegistry<sherpaonnx::SpokenLanguageIdWrapper> engines;
  return engines;
}

/** Busy policy: a new start stops the running pipeline of the instance (after its buffer check). */
inline SoInstancePipelines &SlidLivePipelines() {
  static SoInstancePipelines pipelines;
  return pipelines;
}

inline std::string SlidInstanceIdOf(NSString *instanceId) {
  return instanceId != nil ? std::string([instanceId UTF8String] ?: "") : std::string();
}

#endif
