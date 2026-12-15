#pragma once

#ifdef __cplusplus

#include "init/SoEngineRegistry.h"
#include "sherpa-onnx-enhancement-wrapper.h"

class SoInstancePipelines;

namespace sherpaonnx {
namespace enhancement {
namespace bridge {

/**
 * Instance id -> engine, with leases (common/init/SoEngineRegistry.h), one registry per engine: every
 * use holds a lease while it touches the engine, a live pipeline holds one for its run.
 */
extern SoEngineRegistry<EnhancementWrapper> g_enhancement_engines;
extern SoEngineRegistry<OnlineEnhancementWrapper> g_online_enhancement_engines;

/**
 * The offline live pipeline and the streaming pipeline of each instance (the busy policy of a start;
 * the quiesce step of a re-init or destroy stops them through the same trackers).
 */
SoInstancePipelines &EnhancementOfflinePipelines();
SoInstancePipelines &EnhancementOnlinePipelines();

}  // namespace bridge
}  // namespace enhancement
}  // namespace sherpaonnx

#endif
