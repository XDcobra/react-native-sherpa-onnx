#include "EnhancementBridgeState.h"
#include "../../livePipeline/SoInstancePipelines.h"

namespace sherpaonnx {
namespace enhancement {
namespace bridge {

SoEngineRegistry<EnhancementWrapper> g_enhancement_engines;
SoEngineRegistry<OnlineEnhancementWrapper> g_online_enhancement_engines;

SoInstancePipelines &EnhancementOfflinePipelines() {
  static SoInstancePipelines pipelines;
  return pipelines;
}

SoInstancePipelines &EnhancementOnlinePipelines() {
  static SoInstancePipelines pipelines;
  return pipelines;
}

}  // namespace bridge
}  // namespace enhancement
}  // namespace sherpaonnx
