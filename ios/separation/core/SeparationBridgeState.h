#pragma once

#ifdef __cplusplus

namespace sherpaonnx {
class SeparationWrapper;
}  // namespace sherpaonnx

#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

namespace sherpaonnx {
namespace separation {
namespace bridge {

struct SeparationInstanceState {
  // Shared: a run takes its own reference, so destroying the instance during a run only
  // drops the map's reference and the engine is freed when the run ends.
  std::shared_ptr<sherpaonnx::SeparationWrapper> wrapper;
  // Held for the whole run on this engine (the wrapper has no lock of its own); the
  // feature-wide g_separation_mutex is held only to look the instance up.
  std::shared_ptr<std::mutex> engineMutex = std::make_shared<std::mutex>();
  std::string activeLivePipelineId;
};

extern std::unordered_map<std::string, std::unique_ptr<SeparationInstanceState>>
    g_separation_instances;
extern std::mutex g_separation_mutex;

}  // namespace bridge
}  // namespace separation
}  // namespace sherpaonnx

#endif
