#include "SpeakerEmbeddingBridgeState.h"
#include "../../livePipeline/SoInstancePipelines.h"

#include <mutex>
#include <unordered_map>
#include <vector>

namespace sherpaonnx {
namespace speaker_embedding {
namespace bridge {

namespace {
std::mutex g_manager_of_instance_mutex;
std::unordered_map<std::string, std::string> g_manager_of_instance;
}  // namespace

SoInstancePipelines &SpeakerIdentificationPipelines() {
  static SoInstancePipelines pipelines;
  return pipelines;
}

void SpeakerIdentificationTrackManager(const std::string &instanceId, const std::string &managerId) {
  std::lock_guard<std::mutex> lock(g_manager_of_instance_mutex);
  g_manager_of_instance[instanceId] = managerId;
}

void SpeakerIdentificationStopForManager(const std::string &managerId) {
  std::vector<std::string> instances;
  {
    std::lock_guard<std::mutex> lock(g_manager_of_instance_mutex);
    for (const auto &entry : g_manager_of_instance) {
      if (entry.second == managerId) instances.push_back(entry.first);
    }
  }
  // No lock while a pipeline stops (it joins the worker).
  for (const std::string &instanceId : instances) {
    SpeakerIdentificationPipelines().stopActive(instanceId);
  }
}

void SpeakerIdentificationForgetInstance(const std::string &instanceId) {
  std::lock_guard<std::mutex> lock(g_manager_of_instance_mutex);
  g_manager_of_instance.erase(instanceId);
}

}  // namespace bridge
}  // namespace speaker_embedding
}  // namespace sherpaonnx
