#pragma once

#ifdef __cplusplus

namespace sherpaonnx {
class EnhancementWrapper;
class OnlineEnhancementWrapper;
}  // namespace sherpaonnx

#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

namespace sherpaonnx {
namespace enhancement {
namespace bridge {

struct EnhancementInstanceState {
  // Shared: a run takes its own reference, so destroying the instance during a run only
  // drops the map's reference and the engine is freed when the run ends.
  std::shared_ptr<sherpaonnx::EnhancementWrapper> wrapper;
  // Held for the whole run on this engine (the wrapper has no lock of its own); the
  // feature-wide g_enhancement_mutex is held only to look the instance up.
  std::shared_ptr<std::mutex> engineMutex = std::make_shared<std::mutex>();
  std::string activeLivePipelineId;
};

struct OnlineEnhancementInstanceState {
  std::shared_ptr<sherpaonnx::OnlineEnhancementWrapper> wrapper;
};

extern std::unordered_map<std::string, std::unique_ptr<EnhancementInstanceState>> g_enhancement_instances;
extern std::unordered_map<std::string, std::unique_ptr<OnlineEnhancementInstanceState>> g_online_enhancement_instances;
extern std::mutex g_enhancement_mutex;

}  // namespace bridge
}  // namespace enhancement
}  // namespace sherpaonnx

#endif